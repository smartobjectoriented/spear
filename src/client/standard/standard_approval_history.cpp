/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Every human decision about a bitfield candidate, kept for good.
 *
 * Decisions are appended to a log and never rewritten; the approvals file
 * keeps only the pointer to the one that governs now. Superseding a decision
 * appends another that names it, so the chain reads in either direction:
 * what governs today, and everything it replaced.
 */

#include <fcntl.h>
#include <math.h>
#include <time.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/standard/standard_approval_history.h>
#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_semantic.h>
#include <client/standard/standard_structure_store.h>

SP_EXC_DEFINE(StandardApprovalHistoryError, RuntimeError);

static const char *const EVENT_ID = "^evt-[0-9a-f]{16}$";

static const char *const EVENT_TYPE_NAMES[] = {
	"INITIAL_APPROVAL", /* APPROVAL_EVENT_TYPE_INITIAL_APPROVAL */
	"REAPPROVAL", /* APPROVAL_EVENT_TYPE_REAPPROVAL */
	"MIGRATED_INITIAL_APPROVAL", /* APPROVAL_EVENT_TYPE_MIGRATED_INITIAL_APPROVAL */
};
static_assert(APPROVAL_EVENT_TYPE_INITIAL_APPROVAL == 0 &&
	      APPROVAL_EVENT_TYPE_REAPPROVAL == 1 &&
	      APPROVAL_EVENT_TYPE_MIGRATED_INITIAL_APPROVAL == 2,
	      "the table follows the order of its enum");

static const char *const EVIDENCE_STATUS_NAMES[] = {
	"BOUND", /* EVIDENCE_STATUS_BOUND */
	"PREDATES_EVIDENCE_BINDING", /* EVIDENCE_STATUS_PREDATES_EVIDENCE_BINDING */
};
static_assert(EVIDENCE_STATUS_BOUND == 0 && EVIDENCE_STATUS_PREDATES_EVIDENCE_BINDING == 1, "the table follows the order of its enum");

/**
 * @brief The stored name of an event type.
 *
 * @param type  The event type.
 * @return "INITIAL_APPROVAL", "REAPPROVAL" or "MIGRATED_INITIAL_APPROVAL".
 */

const char *approval_event_type_str(enum approval_event_type type)
{
	return EVENT_TYPE_NAMES[type];
}

/**
 * @brief Reads an event type from its stored name.
 *
 * @param text  The stored name.
 * @param type  Receives the event type.
 * @return false when text names no event type.
 */

bool approval_event_type_parse(const char *text, enum approval_event_type *type)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(EVENT_TYPE_NAMES); i++) {
		if (sp_streq(text, EVENT_TYPE_NAMES[i])) {
			*type = (enum approval_event_type)i;
			return true;
		}
	}

	return false;
}

/**
 * @brief The stored name of an evidence status.
 *
 * @param status  The evidence status.
 * @return "BOUND" or "PREDATES_EVIDENCE_BINDING".
 */

const char *evidence_status_str(enum evidence_status status)
{
	return EVIDENCE_STATUS_NAMES[status];
}

/**
 * @brief Reads an evidence status from its stored name.
 *
 * @param text    The stored name.
 * @param status  Receives the evidence status.
 * @return false when text names no evidence status.
 */

bool evidence_status_parse(const char *text, enum evidence_status *status)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(EVIDENCE_STATUS_NAMES); i++) {
		if (sp_streq(text, EVIDENCE_STATUS_NAMES[i])) {
			*status = (enum evidence_status)i;
			return true;
		}
	}

	return false;
}

/**
 * @brief The current UTC time to the second, as "YYYY-MM-DDTHH:MM:SS+00:00".
 *
 * @return The timestamp.
 */

static char *now(void)
{
	char text[64];
	time_t clock = time(NULL);
	struct tm tm;

	gmtime_r(&clock, &tm);
	strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S+00:00", &tm);

	return sp_strdup(text);
}

/**
 * @brief An event with nothing decided yet.
 *
 * @return An event with empty span_roles and reviewed_links, no supersedes,
 *         and "" as recorded_at and event_id; the other fields are zero or NULL.
 */

struct standard_approval_event *standard_approval_event_new(void)
{
	struct standard_approval_event *self = SP_NEW(struct standard_approval_event);

	self->span_roles = sp_strv_new();
	self->reviewed_links = spv_list();
	self->recorded_at = "";
	self->event_id = "";

	return self;
}

/**
 * @brief Whether the decision was bound to a review-evidence fingerprint.
 *
 * @param self  The event.
 * @return EVIDENCE_STATUS_BOUND when the event carries a fingerprint.
 */

enum evidence_status standard_approval_event_evidence_status(
	const struct standard_approval_event *self)
{
	return !sp_empty(self->review_evidence_fingerprint) ? EVIDENCE_STATUS_BOUND
		: EVIDENCE_STATUS_PREDATES_EVIDENCE_BINDING;
}

/**
 * @brief An optional text field as a value: None when it is NULL.
 *
 * @param text  The field.
 * @return The value.
 */

static sp_val *opt_str(const char *text)
{
	return text ? spv_str(text) : NULL;
}

/**
 * @brief A copy of the reviewed links, one fresh dict per link.
 *
 * @param links  List of dicts.
 * @return The copy.
 */

static sp_val *links_copy(const sp_val *links)
{
	sp_val *copy = spv_list();
	sp_val *item;

	SPV_LIST_FOREACH(links, item)
		spv_append(copy, spv_deepcopy(item));

	return copy;
}

/**
 * @brief Everything that makes this decision the decision that it is.
 *
 * recorded_at is outside it, so carrying an existing approval into the log
 * twice produces the same event and the second carry adds nothing.
 *
 * @param self  The event.
 * @return A dict of the identifying fields; the event id is derived from it.
 */

sp_val *standard_approval_event_identity(const struct standard_approval_event *self)
{
	return spv_dict_of(
		"candidate_id", opt_str(self->candidate_id),
		"standard_id", opt_str(self->standard_id),
		"revision", opt_str(self->revision),
		"verdict", opt_str(self->verdict),
		"span_roles", spv_from_strv(self->span_roles),
		"reviewer", opt_str(self->reviewer),
		"approved_at", opt_str(self->approved_at),
		"structure_fingerprint", opt_str(self->structure_fingerprint),
		"review_evidence_fingerprint", opt_str(self->review_evidence_fingerprint),
		"reviewed_links", links_copy(self->reviewed_links),
		"packet_identity", opt_str(self->packet_identity),
		"notes", opt_str(self->notes),
		"approval_schema_version", spv_int(self->approval_schema_version),
		"event_type", spv_str(approval_event_type_str(self->event_type)),
		"supersedes", opt_str(self->supersedes),
		NULL);
}

/**
 * @brief The same decision, with its identity computed and stamped.
 *
 * @param self         The event.
 * @param recorded_at  Time to stamp; NULL for the current UTC time, to the second.
 * @return A copy carrying recorded_at and its event id.
 */

struct standard_approval_event *standard_approval_event_sealed(
	const struct standard_approval_event *self, const char *recorded_at)
{
	struct standard_approval_event *copy = SP_NEW(struct standard_approval_event);
	char *digest = standard_schema_sha256_json(standard_approval_event_identity(self));

	*copy = *self;
	copy->recorded_at = !sp_empty(recorded_at) ? recorded_at : now();
	copy->event_id = sp_cat("evt-", sp_slice(digest, 0, 16), NULL);

	return copy;
}

/**
 * @brief The event as one line of the log holds it.
 *
 * @param self  The event.
 * @return A dict of every field, plus "evidence_status".
 */

sp_val *standard_approval_event_to_val(const struct standard_approval_event *self)
{
	sp_val *value = standard_approval_event_identity(self);

	spv_set(value, "recorded_at", opt_str(self->recorded_at));
	spv_set(value, "event_id", opt_str(self->event_id));
	spv_set_str(value, "evidence_status",
		    evidence_status_str(standard_approval_event_evidence_status(self)));

	return value;
}

/**
 * @brief The type name of a value, as error messages give it.
 *
 * @param value  The value.
 * @return "list", "dict", "str", "int", "float", "bool" or "NoneType".
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	case SPV_STR:
		return "str";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_BOOL:
		return "bool";
	default:
		return "NoneType";
	}
}

static void *malformed(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief Raises the refusal of a malformed event, carrying the underlying reason.
 *
 * @param fmt  printf format of the reason.
 * @param ...  Arguments of the format.
 * @return Always NULL.
 */

static void *malformed(const char *fmt, ...)
{
	va_list ap;
	char *reason;

	va_start(ap, fmt);
	reason = sp_vfmt(fmt, ap);
	va_end(ap);

	return sp_raise(&StandardApprovalHistoryError, "malformed approval event: %s", reason);
}

/**
 * @brief A required field as text: its string, or the text form of any other value.
 *
 * @param raw   The event dict.
 * @param key   The field.
 * @param out   Receives the text.
 * @return false with a pending error when the field is missing.
 */

static bool required_text(const sp_val *raw, const char *key, const char **out)
{
	sp_val *value;

	if (!spv_has(raw, key)) {
		malformed("'%s'", key);
		return false;
	}

	value = spv_get(raw, key);
	*out = spv_is_none(value) ? "None" : spv_to_str(value);

	return true;
}

/**
 * @brief An optional field as text: NULL unless its value is truthy.
 *
 * @param raw  The event dict.
 * @param key  The field.
 * @return The text, or NULL.
 */

static const char *optional_text(const sp_val *raw, const char *key)
{
	sp_val *value = spv_get(raw, key);

	return spv_truthy(value) ? spv_to_str(value) : NULL;
}

/**
 * @brief Reads the span roles, each as text.
 *
 * @param raw  The event dict.
 * @return The roles; NULL with a pending error when they cannot be iterated.
 */

static struct sp_strv *read_span_roles(const sp_val *raw)
{
	struct sp_strv *roles = sp_strv_new();
	sp_val *value = spv_get(raw, "span_roles"), *item;
	const char *p;

	if (!spv_has(raw, "span_roles"))
		return roles;

	switch (spv_kind(value)) {
	case SPV_LIST:
		SPV_LIST_FOREACH(value, item)
			sp_strv_push(roles, spv_is_none(item) ? "None" : spv_to_str(item));
		break;
	case SPV_DICT:
		roles = spv_keys(value);
		break;
	case SPV_STR:
		p = spv_as_str(value);
		while (*p) {
			const char *start = p;

			sp_utf8_next(&p);
			sp_strv_push(roles, sp_strndup(start, (size_t)(p - start)));
		}
		break;
	default:
		return static_cast<struct sp_strv*>(malformed("'%s' object is not iterable", type_name(value)));
	}

	return roles;
}

/**
 * @brief Reads the reviewed links, one dict copy each.
 *
 * @param raw  The event dict.
 * @return A list of dicts; NULL with a pending error when an item is not a dict.
 */

static sp_val *read_reviewed_links(const sp_val *raw)
{
	sp_val *links = spv_list();
	sp_val *value = spv_get(raw, "reviewed_links"), *item;

	if (!spv_has(raw, "reviewed_links") || (spv_is_list(value) && spv_len(value) == 0))
		return links;

	if (!spv_is_list(value))
		return static_cast<sp_val*>(malformed("'%s' object is not iterable", type_name(value)));

	SPV_LIST_FOREACH(value, item) {
		if (!spv_is_dict(item))
			return static_cast<sp_val*>(malformed("'%s' object is not iterable", type_name(item)));

		spv_append(links, spv_deepcopy(item));
	}

	return links;
}

/**
 * @brief Reads the schema version as an integer the way int() converts a value.
 *
 * @param value  The stored value.
 * @param out    Receives the integer.
 * @return false with a pending error when it is not convertible.
 */

static bool read_int(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_INT:
	case SPV_BOOL:
		*out = spv_as_int(value, 0);
		return true;
	case SPV_FLOAT:
		if (!isfinite(spv_as_float(value, 0))) {
			malformed(isnan(spv_as_float(value, 0)) ?
				  "cannot convert float NaN to integer" :
				  "cannot convert float infinity to integer");
			return false;
		}

		*out = spv_as_int(value, 0);
		return true;
	case SPV_STR:
		if (sp_parse_int(spv_as_str(value), out))
			return true;

		malformed("invalid literal for int() with base 10: %s",
			  sp_repr(spv_as_str(value)));
		return false;
	default:
		malformed("int() argument must be a string, a bytes-like object or a real "
			  "number, not '%s'", type_name(value));
		return false;
	}
}

/**
 * @brief Reads an event from a line of the log.
 *
 * @param raw  A dict as standard_approval_event_to_val() writes it.
 * @return The event; NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when a required field is missing
 *            or has a value that cannot be read.
 */

struct standard_approval_event *standard_approval_event_from_val(const sp_val *raw)
{
	struct standard_approval_event *self = standard_approval_event_new();
	const char *event_type, *event_id;

	if (!spv_is_dict(raw)) {
		switch (spv_kind(raw)) {
		case SPV_LIST:
			return static_cast<struct standard_approval_event*>(malformed("list indices must be integers or slices, not str"));
		case SPV_STR:
			return static_cast<struct standard_approval_event*>(malformed("string indices must be integers, not 'str'"));
		default:
			return static_cast<struct standard_approval_event*>(malformed("'%s' object is not subscriptable", type_name(raw)));
		}
	}

	if (!required_text(raw, "candidate_id", &self->candidate_id) ||
	    !required_text(raw, "standard_id", &self->standard_id) ||
	    !required_text(raw, "revision", &self->revision) ||
	    !required_text(raw, "verdict", &self->verdict))
		return NULL;

	self->span_roles = read_span_roles(raw);
	if (!self->span_roles)
		return NULL;

	if (!required_text(raw, "reviewer", &self->reviewer) ||
	    !required_text(raw, "approved_at", &self->approved_at) ||
	    !required_text(raw, "structure_fingerprint", &self->structure_fingerprint))
		return NULL;

	self->review_evidence_fingerprint = optional_text(raw, "review_evidence_fingerprint");

	self->reviewed_links = read_reviewed_links(raw);
	if (!self->reviewed_links)
		return NULL;

	self->packet_identity = optional_text(raw, "packet_identity");
	self->notes = optional_text(raw, "notes");

	if (!spv_has(raw, "approval_schema_version"))
		return static_cast<struct standard_approval_event*>(malformed("'approval_schema_version'"));

	if (!read_int(spv_get(raw, "approval_schema_version"), &self->approval_schema_version))
		return NULL;

	if (!required_text(raw, "event_type", &event_type))
		return NULL;

	if (!approval_event_type_parse(event_type, &self->event_type))
		return static_cast<struct standard_approval_event*>(malformed("%s is not a valid ApprovalEventType", sp_repr(event_type)));

	self->supersedes = optional_text(raw, "supersedes");

	if (spv_has(raw, "recorded_at")) {
		sp_val *value = spv_get(raw, "recorded_at");

		self->recorded_at = spv_is_none(value) ? "None" : spv_to_str(value);
	}

	if (!required_text(raw, "event_id", &event_id))
		return NULL;

	self->event_id = event_id;

	return self;
}

/**
 * @brief The event that records one approval, taken from the approval itself.
 *
 * Nothing is recomputed: the reviewer, the time and the evidence are
 * whatever the decision already says they are, which is what makes carrying
 * an existing approval into the log a faithful copy rather than a new claim.
 *
 * @param approval     The approval to record.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param event_type   How the decision came to be recorded.
 * @param supersedes   Event id the decision replaces; NULL for none.
 * @return The sealed event.
 */

struct standard_approval_event *standard_approval_history_event_for(
	const struct standard_bitfield_approval *approval, const char *standard_id,
	const char *revision, enum approval_event_type event_type, const char *supersedes)
{
	struct standard_approval_event *event = standard_approval_event_new();
	size_t i;

	event->candidate_id = approval->candidate_id;
	event->standard_id = standard_id;
	event->revision = revision;
	event->verdict = approval->verdict;
	event->span_roles = sp_strv_copy(approval->span_roles);
	event->reviewer = approval->reviewer;
	event->approved_at = approval->reviewed_at;
	event->structure_fingerprint = approval->structure_fingerprint;
	event->review_evidence_fingerprint = approval->review_evidence_fingerprint;

	for (i = 0; approval->reviewed_links && i < approval->reviewed_links->len; i++)
		spv_append(event->reviewed_links, standard_reviewed_link_to_val(
			SP_VEC_AT(struct standard_reviewed_link, approval->reviewed_links, i)));

	event->packet_identity = approval->packet_identity;
	event->notes = approval->notes;
	event->approval_schema_version = approval->schema_version;
	event->event_type = event_type;
	event->supersedes = supersedes;

	return standard_approval_event_sealed(event, NULL);
}

/**
 * @brief The approval history over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The history.
 */

struct standard_approval_history *standard_approval_history_new(struct standard_store *store)
{
	struct standard_approval_history *self = SP_NEW(struct standard_approval_history);

	self->store = store;
	self->structures = standard_structure_store_new(store);

	return self;
}

/**
 * @brief Path of a revision's log.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures directory is unsafe.
 * @exception StandardStoreError when the revision's path is invalid.
 */

char *standard_approval_history_path(struct standard_approval_history *self,
				     const char *standard_id, const char *revision)
{
	char *directory = standard_structure_store_directory(self->structures, standard_id,
							     revision, false);

	if (!directory)
		return NULL;

	return sp_path_join(directory, STANDARD_APPROVAL_HISTORY_HISTORY_FILE, NULL);
}

/**
 * @brief Refuses a history that cannot be read as one chain per candidate.
 *
 * @param events  Elements: struct standard_approval_event *, in log order.
 * @return 0, or -1 with a pending error.
 * @exception StandardApprovalHistoryError when an id is malformed or
 *            repeated, or a supersedes link is dangling, crosses candidates,
 *            is shared or points forward.
 */

static int check(const struct sp_vec *events)
{
	struct sp_map *by_id = sp_map_new();	/* struct standard_approval_event * */
	struct sp_set *superseded = sp_set_new();
	struct sp_set *seen = sp_set_new();
	size_t i;

	for (i = 0; i < events->len; i++) {
		const struct standard_approval_event *event = static_cast<const struct standard_approval_event*>(events->items[i]);

		if (!sp_re_fullmatch_p(EVENT_ID, 0, event->event_id))
			return SP_RAISE_INT(&StandardApprovalHistoryError,
					    "malformed approval event id %s",
					    sp_repr(event->event_id));

		if (sp_map_has(by_id, event->event_id))
			return SP_RAISE_INT(&StandardApprovalHistoryError,
					    "approval event %s is recorded twice", event->event_id);

		sp_map_set(by_id, event->event_id, (void *)event);
	}

	for (i = 0; i < events->len; i++) {
		const struct standard_approval_event *event = static_cast<const struct standard_approval_event*>(events->items[i]);
		const struct standard_approval_event *previous;

		if (!event->supersedes)
			continue;

		previous = static_cast<const struct standard_approval_event*>(sp_map_get(by_id, event->supersedes));

		if (!previous)
			return SP_RAISE_INT(&StandardApprovalHistoryError,
					    "approval event %s supersedes %s, which is not recorded",
					    event->event_id, event->supersedes);

		if (!sp_streq(previous->candidate_id, event->candidate_id))
			return SP_RAISE_INT(&StandardApprovalHistoryError,
					    "approval event %s supersedes a decision about "
					    "another candidate", event->event_id);

		if (sp_set_has(superseded, event->supersedes))
			return SP_RAISE_INT(&StandardApprovalHistoryError,
					    "approval event %s is superseded twice",
					    event->supersedes);

		sp_set_add(superseded, event->supersedes);
	}

	/*
	 * A chain is written in order and never rewritten, so a predecessor
	 * always precedes. That also makes a cycle impossible to express.
	 */

	for (i = 0; i < events->len; i++) {
		const struct standard_approval_event *event = static_cast<const struct standard_approval_event*>(events->items[i]);

		if (event->supersedes && !sp_set_has(seen, event->supersedes))
			return SP_RAISE_INT(&StandardApprovalHistoryError,
					    "approval event %s supersedes %s, which it does not "
					    "follow", event->event_id, event->supersedes);

		sp_set_add(seen, event->event_id);
	}

	return 0;
}

/**
 * @brief Every recorded decision, oldest first, in the order it was written.
 *
 * A line that cannot be read is not skipped: a log that has been truncated
 * or corrupted is refused whole, because a decision quietly missing from it
 * is exactly what the log exists to prevent.
 *
 * @param self          The history.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Keep only this candidate's decisions; NULL for all.
 * @return Elements: struct standard_approval_event *; empty when there is no
 *         log; NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when the log is a symlink, holds
 *            an unreadable line or an event of another revision, or cannot
 *            be read as one chain per candidate.
 */

struct sp_vec *standard_approval_history_events(struct standard_approval_history *self,
						const char *standard_id, const char *revision,
						const char *candidate_id)
{
	struct sp_vec *found = sp_vec_new(), *kept;
	struct sp_strv *lines;
	char *target, *text;
	size_t i;

	target = standard_approval_history_path(self, standard_id, revision);
	if (!target)
		return NULL;

	if (sp_fs_is_link(target))
		return static_cast<struct sp_vec*>(sp_raise(&StandardApprovalHistoryError, "approval history uses a symlink"));

	if (!sp_fs_is_file(target))
		return found;

	text = sp_fs_read_text(target);
	if (!text)
		return NULL;

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		struct standard_approval_event *event;
		sp_val *raw;

		if (sp_empty(sp_strip(line)))
			continue;

		raw = sp_json_loads(line);
		if (!raw && sp_err()) {
			if (sp_err_is(&ValueError)) {
				char *reason = sp_strdup(sp_err_msg());

				sp_err_clear();
				return static_cast<struct sp_vec*>(sp_raise(&StandardApprovalHistoryError,
						"approval history line %zu is unreadable "
						"(truncated or corrupt): %s", i + 1, reason));
			}

			return NULL;
		}

		event = standard_approval_event_from_val(raw);
		if (!event)
			return NULL;

		if (!sp_streq(event->standard_id, standard_id) ||
		    !sp_streq(event->revision, revision))
			return static_cast<struct sp_vec*>(sp_raise(&StandardApprovalHistoryError,
					"approval history line %zu belongs to %s %s", i + 1,
					event->standard_id, event->revision));

		sp_vec_push(found, event);
	}

	if (check(found) < 0)
		return NULL;

	if (!candidate_id)
		return found;

	kept = sp_vec_new();

	for (i = 0; i < found->len; i++) {
		struct standard_approval_event *event = static_cast<struct standard_approval_event*>(found->items[i]);

		if (sp_streq(event->candidate_id, candidate_id))
			sp_vec_push(kept, event);
	}

	return kept;
}

/**
 * @brief The one decision for a candidate that nothing has replaced.
 *
 * NULL is a valid answer: test sp_err() after the call.
 *
 * @param self          The history.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate whose chain is read.
 * @return The event, or NULL when the candidate has no recorded decision.
 * @exception StandardApprovalHistoryError when the log cannot be trusted, or
 *            the candidate has more than one unsuperseded decision.
 */

struct standard_approval_event *standard_approval_history_tip(
	struct standard_approval_history *self, const char *standard_id, const char *revision,
	const char *candidate_id)
{
	struct sp_vec *events, *tips = sp_vec_new();
	struct sp_set *superseded = sp_set_new();
	size_t i;

	events = standard_approval_history_events(self, standard_id, revision, candidate_id);
	if (!events)
		return NULL;

	for (i = 0; i < events->len; i++) {
		const struct standard_approval_event *event = static_cast<const struct standard_approval_event*>(events->items[i]);

		if (!sp_empty(event->supersedes))
			sp_set_add(superseded, event->supersedes);
	}

	for (i = 0; i < events->len; i++) {
		struct standard_approval_event *event = static_cast<struct standard_approval_event*>(events->items[i]);

		if (!sp_set_has(superseded, event->event_id))
			sp_vec_push(tips, event);
	}

	if (tips->len == 0)
		return NULL;

	if (tips->len > 1)
		return static_cast<struct standard_approval_event*>(sp_raise(&StandardApprovalHistoryError,
				"candidate %s has %zu unsuperseded decisions; the chain is "
				"ambiguous", candidate_id, tips->len));

	return static_cast<struct standard_approval_event*>(tips->items[0]);
}

/**
 * @brief A candidate's decisions, oldest first, ending at the tip.
 *
 * @param self          The history.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate whose chain is read.
 * @return Elements: struct standard_approval_event *; NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when the log cannot be trusted.
 */

struct sp_vec *standard_approval_history_chain(struct standard_approval_history *self,
					       const char *standard_id, const char *revision,
					       const char *candidate_id)
{
	return standard_approval_history_events(self, standard_id, revision, candidate_id);
}

/**
 * @brief Adds decisions to the end of the log. Nothing already there moves.
 *
 * Written and synced before the active approval is swapped, so a crash can
 * only leave a decision recorded that never took effect.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param events       Elements: struct standard_approval_event *, sealed. An
 *                     empty vector writes nothing.
 * @return 0, or -1 with a pending error.
 * @exception StandardApprovalHistoryError when the log is a symlink or
 *            cannot be trusted, or an event is already recorded.
 * @exception OSError when the log cannot be written.
 */

int standard_approval_history_append(struct standard_approval_history *self,
				     const char *standard_id, const char *revision,
				     const struct sp_vec *events)
{
	struct sp_set *existing = sp_set_new();
	struct sp_buf *payload = sp_buf_new();
	struct sp_err_state *pending;
	struct sp_vec *recorded;
	char *target;
	size_t i;
	int handle, rc;

	if (!events || events->len == 0)
		return 0;

	target = standard_approval_history_path(self, standard_id, revision);
	if (!target)
		return -1;

	if (sp_fs_mkdir(sp_path_parent(target), 0700, true, true) < 0)
		return -1;

	if (sp_fs_exists(target) && sp_fs_is_link(target))
		return SP_RAISE_INT(&StandardApprovalHistoryError,
				    "refusing to append through a symlink");

	recorded = standard_approval_history_events(self, standard_id, revision, NULL);
	if (!recorded)
		return -1;

	for (i = 0; i < recorded->len; i++)
		sp_set_add(existing, SP_VEC_AT(struct standard_approval_event, recorded, i)->event_id);

	for (i = 0; i < events->len; i++) {
		const struct standard_approval_event *event = static_cast<const struct standard_approval_event*>(events->items[i]);
		struct sp_bytes line;

		if (sp_set_has(existing, event->event_id))
			return SP_RAISE_INT(&StandardApprovalHistoryError,
					    "approval event %s is already recorded",
					    event->event_id);

		sp_set_add(existing, event->event_id);
		line = standard_schema_canonical_json(standard_approval_event_to_val(event));
		SP_PROPAGATE(-1);
		sp_buf_addn(payload, (const char *)line.data, line.len);
		sp_buf_addc(payload, '\n');
	}

	handle = sp_fd_open(target, O_WRONLY | O_CREAT | O_APPEND, 0600);
	if (handle < 0)
		return -1;

	rc = sp_fd_write_all(handle, payload->data, payload->len);
	if (rc == 0)
		rc = sp_fd_fsync(handle);

	pending = sp_err_fetch();

	if (sp_fd_close(handle) < 0)
		return -1;

	sp_err_restore(pending);

	if (rc < 0)
		return -1;

	return sp_fs_fsync_dir(sp_path_parent(target));
}

/**
 * @brief Appends one disagreement to the list verify() returns.
 *
 * @param problems      The list.
 * @param candidate_id  Candidate the disagreement is about.
 * @param reason        Machine-readable reason.
 * @param detail        Sentence for a reader.
 */

static void add_problem(sp_val *problems, const char *candidate_id, const char *reason,
			char *detail)
{
	spv_append(problems, spv_dict_of("candidate_id", spv_str(candidate_id),
					 "reason", spv_str(reason),
					 "detail", spv_str(detail), NULL));
}

/**
 * @brief Every way the active approvals and the log fail to agree.
 *
 * An active approval naming an event the log does not hold is the serious
 * case. One naming no event at all is not a fault: it is what every approval
 * taken before the log existed looks like.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param approvals    Active approvals by candidate id; values:
 *                     struct standard_bitfield_approval *.
 * @return A list of dicts with "candidate_id", "reason" and "detail", in
 *         candidate order, empty when they agree; NULL with a pending error
 *         on failure.
 * @exception StandardApprovalHistoryError when the log cannot be trusted.
 */

sp_val *standard_approval_history_verify(struct standard_approval_history *self,
					 const char *standard_id, const char *revision,
					 const struct sp_map *approvals)
{
	struct sp_map *events = sp_map_new();	/* struct standard_approval_event * */
	sp_val *problems = spv_list();
	struct sp_strv *candidates;
	struct sp_vec *recorded;
	size_t i;

	recorded = standard_approval_history_events(self, standard_id, revision, NULL);
	if (!recorded)
		return NULL;

	for (i = 0; i < recorded->len; i++) {
		struct standard_approval_event *event = static_cast<struct standard_approval_event*>(recorded->items[i]);

		sp_map_set(events, event->event_id, event);
	}

	candidates = sp_map_keys(approvals);
	sp_strv_sort(candidates);

	for (i = 0; i < candidates->len; i++) {
		const char *candidate_id = candidates->items[i];
		const struct standard_bitfield_approval *approval =
			static_cast<const struct standard_bitfield_approval*>(sp_map_get(approvals, candidate_id));
		const char *event_id = approval->event_id;
		struct standard_approval_event *event, *expected, *tip;

		if (!event_id)
			continue;

		event = static_cast<struct standard_approval_event*>(sp_map_get(events, event_id));

		if (!event) {
			add_problem(problems, candidate_id, "ACTIVE_EVENT_MISSING",
				    sp_fmt("active approval names %s, which the history does "
					   "not hold", event_id));
			continue;
		}

		if (!sp_streq(event->candidate_id, candidate_id)) {
			add_problem(problems, candidate_id, "ACTIVE_EVENT_MISMATCH",
				    sp_fmt("%s records a decision about another candidate",
					   event_id));
			continue;
		}

		expected = standard_approval_history_event_for(approval, standard_id, revision,
							       event->event_type,
							       event->supersedes);

		if (!spv_eq(standard_approval_event_identity(event),
			    standard_approval_event_identity(expected))) {
			add_problem(problems, candidate_id, "ACTIVE_EVENT_DIVERGED",
				    sp_fmt("%s does not describe the active approval", event_id));
			continue;
		}

		tip = standard_approval_history_tip(self, standard_id, revision, candidate_id);
		SP_PROPAGATE(NULL);

		if (tip && !sp_streq(tip->event_id, event_id))
			add_problem(problems, candidate_id, "ACTIVE_NOT_TIP",
				    sp_fmt("active approval is %s but the chain ends at %s",
					   event_id, tip->event_id));
	}

	return problems;
}

/**
 * @brief The events that would carry today's approvals into the log.
 *
 * One per approval that has none, each a faithful copy. An approval already
 * in the log produces nothing, so planning twice is the same as planning once.
 *
 * @param self         The history.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param approvals    Active approvals by candidate id; values:
 *                     struct standard_bitfield_approval *.
 * @return Elements: struct standard_approval_event *, in candidate order;
 *         NULL with a pending error on failure.
 * @exception StandardApprovalHistoryError when the log cannot be trusted.
 */

struct sp_vec *standard_approval_history_migration_plan(struct standard_approval_history *self,
							const char *standard_id,
							const char *revision,
							const struct sp_map *approvals)
{
	struct sp_set *recorded = sp_set_new();
	struct sp_vec *planned = sp_vec_new(), *events;
	struct sp_strv *candidates;
	size_t i;

	events = standard_approval_history_events(self, standard_id, revision, NULL);
	if (!events)
		return NULL;

	for (i = 0; i < events->len; i++)
		sp_set_add(recorded, SP_VEC_AT(struct standard_approval_event, events, i)->event_id);

	candidates = sp_map_keys(approvals);
	sp_strv_sort(candidates);

	for (i = 0; i < candidates->len; i++) {
		const struct standard_bitfield_approval *approval =
			static_cast<const struct standard_bitfield_approval*>(sp_map_get(approvals, candidates->items[i]));
		struct standard_approval_event *event;

		if (approval->event_id && sp_set_has(recorded, approval->event_id))
			continue;

		event = standard_approval_history_event_for(
			approval, standard_id, revision,
			APPROVAL_EVENT_TYPE_MIGRATED_INITIAL_APPROVAL, NULL);

		if (sp_set_has(recorded, event->event_id))
			continue;

		sp_set_add(recorded, event->event_id);
		sp_vec_push(planned, event);
	}

	return planned;
}
