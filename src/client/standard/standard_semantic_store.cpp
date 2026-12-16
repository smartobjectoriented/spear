/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Private stores for human approvals and the semantic definitions they permit.
 *
 * Approvals live beside the geometry they judge; definitions live in their
 * own derived store. Both pin every upstream fingerprint, so an approval
 * recorded against other geometry, or a definition built on a corpus that
 * has since moved, fails closed rather than being read as current.
 */

#include <fcntl.h>
#include <time.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/standard/standard_approval_history.h>
#include <client/standard/standard_commands.h>
#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_semantic.h>
#include <client/standard/standard_semantic_store.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_structure.h>
#include <client/standard/standard_structure_store.h>
#include <client/standard/standard_value_pair.h>
#include <client/standard/standard_word_association.h>

static const char *const SHA256 = "^[0-9a-f]{64}$";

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

/**
 * @brief Who is approving, taken from the local session, never from a file.
 *
 * The first non-blank of: the explicit name, SPEAR_OPERATOR, USER, the
 * login name of the process.
 *
 * @param explicit_name  Name given on the command line; may be NULL.
 * @return The identity, stripped; NULL with a pending error on failure.
 * @exception StandardSemanticError when no identity is configured, or the
 *            identity is an assistant's.
 */

char *StandardSemanticStore::operator_identity(const char *explicit_name)
{
	const char *values[3];
	char *candidate = NULL;
	size_t i;

	values[0] = explicit_name;
	values[1] = sp_env_get("SPEAR_OPERATOR", NULL);
	values[2] = sp_env_get("USER", NULL);

	for (i = 0; i < SP_ARRAY_LEN(values); i++) {
		if (!sp_empty(values[i]) && !sp_empty(sp_strip(values[i]))) {
			candidate = sp_strip(values[i]);
			break;
		}
	}

	if (!candidate) {
		candidate = sp_os_username();

		if (!candidate) {
			sp_err_clear();
			candidate = (char*)"";
		}
	}

	if (sp_empty(candidate))
		return static_cast<char*>(sp_raise(&StandardSemanticError, "no operator identity is configured"));

	if (standard_semantic_assistant_identity()->match(candidate))
		return static_cast<char*>(sp_raise(&StandardSemanticError,
				"an assistant identity cannot approve a semantic promotion"));

	return candidate;
}

/**
 * @brief Writes a file of the semantic stores atomically, private to its owner.
 *
 * @param path     File to write.
 * @param content  Bytes to write.
 * @param len      Length of content.
 * @return 0, or -1 with a pending error.
 * @exception StandardSemanticError when the target is a symlink.
 * @exception OSError when the file cannot be written.
 */

static int atomic_write(const char *path, const uint8_t *content, size_t len)
{
	char *parent = sp_path_parent(path);
	char *temporary = NULL;
	struct sp_err_state *pending;
	int handle, directory, rc = -1;

	if (sp_fs_mkdir(parent, 0700, true, true) < 0)
		return -1;

	if (sp_fs_exists(path) && sp_fs_is_link(path))
		return SP_RAISE_INT(&StandardSemanticError, "refusing to replace a symlink");

	handle = sp_fs_mkstemp(".semantic-", NULL, parent, &temporary);
	if (handle < 0)
		return -1;

	if (sp_fd_write_all(handle, content, len) < 0 || sp_fd_fsync(handle) < 0) {
		pending = sp_err_fetch();
		sp_fd_close(handle);
		sp_err_restore(pending);
		goto out;
	}

	if (sp_fd_close(handle) < 0)
		goto out;

	if (sp_fs_chmod(temporary, 0600) < 0 || sp_fs_replace(temporary, path) < 0)
		goto out;

	directory = sp_fd_open(parent, O_RDONLY, 0);
	if (directory < 0)
		goto out;

	if (sp_fd_fsync(directory) < 0) {
		pending = sp_err_fetch();
		sp_fd_close(directory);
		sp_err_restore(pending);
		goto out;
	}

	if (sp_fd_close(directory) < 0)
		goto out;

	rc = 0;
out:
	pending = sp_err_fetch();

	/* A failure to clean up replaces the error the write raised. */

	if (sp_fs_unlink(temporary, true) < 0)
		return -1;

	sp_err_restore(pending);

	return rc;
}

/**
 * @brief Writes a value, in canonical JSON, through atomic_write().
 *
 * @param path   File to write.
 * @param value  Value to write.
 * @return 0, or -1 with a pending error.
 */

static int write_canonical(const char *path, const sp_val *value)
{
	struct sp_bytes content = standard_schema_canonical_json(value);

	SP_PROPAGATE(-1);

	return atomic_write(path, content.data, content.len);
}

/**
 * @brief The normative packed-slot placement, as promotion will compute it.
 *
 * Approval counting, promotion and serving must agree about what a reviewer
 * was shown, and this is the one place each of them asks. A corpus that
 * cannot be loaded places nothing.
 *
 * @param store        The standard store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param bitfield     The bitfield candidate, as the structure file holds it.
 * @param table        The table the candidate was read from, in the same form.
 * @return Placements by cell id; values: StandardPackedSlot *.
 *         Empty when there are none; NULL with a pending error on failure.
 */

Map *StandardSemanticStore::packed_slots(StandardStore *store,
						   const char *standard_id, const char *revision,
						   const sp_val *bitfield, const sp_val *table)
{
	Vec *units = store->load_units(standard_id, revision);

	if (!units) {
		if (sp_err_is(&StandardStoreError) || sp_err_is(&StandardSemanticError) ||
		    sp_err_is(&FileNotFoundError)) {
			sp_err_clear();
			return Map::create();
		}

		return NULL;
	}

	return standard_semantic_packed_slots_for(bitfield, table, units,
						  STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH);
}

/**
 * @brief An optional text as a value: None when it is NULL.
 *
 * @param text  The text.
 * @return The value.
 */

static sp_val *opt_str(const char *text)
{
	return text ? spv_str(text) : NULL;
}

/**
 * @brief What an approval says, without when it was said, in canonical JSON.
 *
 * @param approval  The approval.
 * @return The bytes.
 */

static struct sp_bytes decision_content(const StandardBitfieldApproval *approval)
{
	sp_val *links = spv_list();
	size_t i;

	for (i = 0; approval->reviewed_links && i < approval->reviewed_links->len; i++)
		spv_append(links, (static_cast<const StandardReviewedLink*>(approval->reviewed_links->items[i]))->to_val());

	return standard_schema_canonical_json(spv_dict_of(
		"verdict", opt_str(approval->verdict),
		"span_roles", spv_from_strv(approval->span_roles ? approval->span_roles
								 : Strv::create()),
		"reviewer", opt_str(approval->reviewer),
		"structure_fingerprint", opt_str(approval->structure_fingerprint),
		"review_evidence_fingerprint", opt_str(approval->review_evidence_fingerprint),
		"reviewed_links", links,
		"packet_identity", opt_str(approval->packet_identity),
		"notes", opt_str(approval->notes),
		NULL));
}

/**
 * @brief Whether two approvals say exactly the same thing about a candidate.
 *
 * The time of the decision is left out: two runs of one command differ only
 * by when they ran, and that alone is not a second review.
 *
 * @param previous  The active approval.
 * @param current   The new one.
 * @return true when they say the same thing.
 */

static bool same_decision(const StandardBitfieldApproval *previous,
			  const StandardBitfieldApproval *current)
{
	struct sp_bytes left = decision_content(previous);
	struct sp_bytes right = decision_content(current);

	return left.len == right.len && memcmp(left.data, right.data, left.len) == 0;
}

/**
 * @brief The approval store over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The approval store.
 */

StandardApprovalStore *StandardApprovalStore::create(StandardStore *store)
{
	StandardApprovalStore *self = SP_NEW(StandardApprovalStore);

	self->store = store;
	self->structures = StandardStructureStore::create(store);
	self->history = StandardApprovalHistory::create(store);

	return self;
}

/**
 * @brief Path of a revision's approvals file.
 *
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures directory is unsafe.
 * @exception StandardStoreError when the revision's path is invalid.
 */

char *StandardApprovalStore::path(const char *standard_id, const char *revision)
{
	char *directory = this->structures->directory(standard_id,
							     revision, false);

	if (!directory)
		return NULL;

	return sp_path_join(directory, STANDARD_SEMANTIC_STORE_APPROVALS_FILE, NULL);
}

/**
 * @brief The items of an optional list field of the structure payload.
 *
 * @param payload  The structure payload.
 * @param key      The field.
 * @return The list; an empty one when the field is absent.
 */

static sp_val *payload_list(const sp_val *payload, const char *key)
{
	sp_val *items = spv_get(payload, key);

	return spv_has(payload, key) ? items : spv_list();
}

/**
 * @brief A required key of a payload dict, raising KeyError when absent.
 *
 * NULL is a valid value (a null): test sp_err() after the call.
 *
 * @param item  The dict.
 * @param key   The key.
 * @return The value.
 * @exception KeyError when the key is absent.
 */

static sp_val *required(const sp_val *item, const char *key)
{
	if (!spv_is_dict(item) || !spv_has(item, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_get(item, key);
}

/**
 * @brief The usable approvals of a revision, and the ones refused.
 *
 * An approval is refused when it is malformed, names no known candidate, or
 * was recorded against other geometry.
 *
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param accepted     Receives the usable approvals by candidate id; values:
 *                     StandardBitfieldApproval *. May be NULL.
 * @param refused      Receives a list of dicts with "candidate_id", "reason"
 *                     and "detail". May be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardSemanticError when the approvals file is unreadable or malformed.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

int StandardApprovalStore::load(const char *standard_id, const char *revision,
				Map **accepted_out, sp_val **refused_out)
{
	StandardStructureManifest *manifest;
	Map *accepted = Map::create();
	Set *known = Set::create();
	sp_val *payload, *raw, *row, *item, *refused = spv_list();
	char *target, *text;

	if (this->structures->load(standard_id, revision, &manifest,
					  &payload) < 0)
		return -1;

	SPV_LIST_FOREACH(payload_list(payload, "bitfields"), item) {
		sp_val *id = required(item, "bitfield_id");

		SP_PROPAGATE(-1);
		Set::add(known, spv_is_str(id) ? spv_as_str(id) : spv_to_str(id));
	}

	target = this->path(standard_id, revision);
	if (!target)
		return -1;

	if (!sp_fs_is_file(target) || sp_fs_is_link(target))
		goto done;

	text = sp_fs_read_text(target);
	raw = text ? sp_json_loads(text) : NULL;

	if (sp_err()) {
		if (sp_err_is(&ValueError)) {
			char *reason = sp_strdup(sp_err_msg());

			sp_err_clear();
			return SP_RAISE_INT(&StandardSemanticError, "approvals are unreadable: %s",
					    reason);
		}

		return -1;
	}

	if (!spv_is_dict(raw) || !spv_is_list(spv_get(raw, "rows")))
		return SP_RAISE_INT(&StandardSemanticError, "approval file is malformed");

	SPV_LIST_FOREACH(spv_get(raw, "rows"), row) {
		StandardBitfieldApproval *approval =
			StandardBitfieldApproval::from_val(row);

		if (!approval) {
			if (!sp_err_is(&StandardSemanticError))
				return -1;

			if (!spv_is_dict(row)) {
				sp_err_clear();
				return SP_RAISE_INT(&AttributeError,
						    "'%s' object has no attribute 'get'",
						    type_name(row));
			}

			spv_append(refused, spv_dict_of(
				"candidate_id", spv_get(row, "candidate_id"),
				"reason", spv_str("MALFORMED"),
				"detail", spv_str(sp_err_msg()),
				NULL));
			sp_err_clear();
			continue;
		}

		if (!Set::has(known, approval->candidate_id)) {
			spv_append(refused, spv_dict_of(
				"candidate_id", spv_str(approval->candidate_id),
				"reason", spv_str("UNKNOWN_CANDIDATE"),
				"detail", spv_str("no such bitfield candidate"),
				NULL));
			continue;
		}

		if (!sp_streq(approval->structure_fingerprint, manifest->structure_fingerprint)) {
			spv_append(refused, spv_dict_of(
				"candidate_id", spv_str(approval->candidate_id),
				"reason", spv_str("STALE_APPROVAL"),
				"detail", spv_str("recorded against other geometry"),
				NULL));
			continue;
		}

		accepted->set(approval->candidate_id, approval);
	}
done:
	if (accepted_out)
		*accepted_out = accepted;

	if (refused_out)
		*refused_out = refused;

	return 0;
}

/**
 * @brief The links a candidate offers right now, read from the live data.
 *
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Bitfield candidate.
 * @return Links by target cell id; values: StandardNormativeRangeLink *.
 *         Empty when the candidate is unknown or offers none; NULL with a
 *         pending error on failure.
 * @exception StandardSemanticError when the stored geometry does not reproduce.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

Map *StandardApprovalStore::normative_links(const char *standard_id, const char *revision,
						      const char *candidate_id)
{
	struct standard_commands_load_structure_set_result *loaded;
	const StandardBitfieldCandidate *candidate = NULL;
	const StandardTableCandidate *table = NULL;
	Vec *units;
	size_t i;

	loaded = standard_commands_load_structure_set(this->store, standard_id, revision);
	if (!loaded)
		return NULL;

	for (i = 0; i < loaded->structures->bitfields->len; i++) {
		const StandardBitfieldCandidate *item =
			static_cast<const StandardBitfieldCandidate*>(loaded->structures->bitfields->items[i]);

		if (sp_streq(item->bitfield_id, candidate_id)) {
			candidate = item;
			break;
		}
	}

	if (!candidate)
		return Map::create();

	for (i = 0; i < loaded->structures->tables->len; i++) {
		const StandardTableCandidate *item = static_cast<const StandardTableCandidate*>(loaded->structures->tables->items[i]);

		if (sp_streq(item->table_id, candidate->table_id)) {
			table = item;
			break;
		}
	}

	if (!table)
		return static_cast<Map*>(sp_raise(&StopIteration, "%s", ""));

	units = this->store->load_units(standard_id, revision);
	if (!units)
		return NULL;

	return standard_semantic_normative_links_for(candidate, table, units, loaded->layout,
						     STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH);
}

/**
 * @brief Orders reviewed links by their link fingerprint.
 *
 * @param a    First reviewed link.
 * @param b    Second reviewed link.
 * @param ctx  Unused.
 * @return Negative, zero or positive as strcmp.
 */

static int by_link_fingerprint(const void *a, const void *b, void *ctx)
{
	const StandardReviewedLink *left = static_cast<const StandardReviewedLink*>(a), *right = static_cast<const StandardReviewedLink*>(b);

	return strcmp(left->link_fingerprint, right->link_fingerprint);
}

/**
 * @brief The approvals file holding the given active approvals.
 *
 * @param standard_id            Standard identifier.
 * @param revision               Revision label.
 * @param structure_fingerprint  Fingerprint of the live geometry.
 * @param active                 Approvals by candidate id; values:
 *                               StandardBitfieldApproval *.
 * @return The file's content, as a value.
 */

static sp_val *approvals_document(const char *standard_id, const char *revision,
				  const char *structure_fingerprint, const Map *active)
{
	Strv *keys = Map::keys(active);
	sp_val *rows = spv_list();
	size_t i;

	keys->sort();

	for (i = 0; i < keys->len; i++)
		spv_append(rows, (static_cast<const StandardBitfieldApproval*>(active->get(
									       keys->items[i])))->to_val());

	return spv_dict_of(
		"schema_version", spv_int(STANDARD_APPROVAL_HISTORY_APPROVAL_FILE_SCHEMA_VERSION),
		"standard_id", spv_str(standard_id),
		"revision", spv_str(revision),
		"structure_fingerprint", opt_str(structure_fingerprint),
		"updated_at", spv_str(now()),
		"rows", rows,
		NULL);
}

/**
 * @brief Records one human decision, stamped with the live fingerprint.
 *
 * The decision is appended to the history before it becomes the active
 * approval: a decision logged but not yet active loses nothing, while an
 * active approval no decision records is the hole the log exists to close.
 * Repeating the active decision unchanged is refused.
 *
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Bitfield candidate being judged.
 * @param verdict       The reviewer's verdict.
 * @param span_roles    One role per field candidate the diagram shows.
 * @param opts          Optional arguments; NULL for none.
 * @return The approval now active, carrying its event id; NULL with a
 *         pending error on failure.
 * @exception StandardSemanticError when the candidate or its table is
 *            unknown, the roles do not match the field candidates, a link
 *            is unknown, undecided or decided both ways, the operator
 *            identity is unusable, or the decision is already recorded.
 * @exception StandardApprovalHistoryError when the history cannot be trusted.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

StandardBitfieldApproval *StandardApprovalStore::approve(const char *standard_id,
								  const char *revision,
								  const char *candidate_id,
								  const char *verdict,
								  const Strv *span_roles,
								  const struct standard_approval_store_approve_opts *opts)
{
	static const struct standard_approval_store_approve_opts defaults = {};
	StandardStructureManifest *manifest;
	StandardBitfieldApproval *approval, *previous, *active;
	StandardApprovalEvent *event;
	Map *candidates = Map::create(), *segments = Map::create();
	Map *packed, *available, *by_fingerprint = Map::create(), *existing;
	Map *decisions = Map::create(), *associations;
	Set *value_local = Set::create(), *recorded = Set::create();
	Strv *decided, *unknown = Strv::create(), *pending_links = Strv::create();
	Vec *pairs, *originals, *reviewed, *events, *pending = Vec::create();
	const char *supersedes = NULL, *reviewer, *reviewed_at;
	sp_val *payload, *bitfield, *table = NULL, *item;
	size_t i;

	if (!opts)
		opts = &defaults;

	if (this->structures->load(standard_id, revision, &manifest,
					  &payload) < 0)
		return NULL;

	SPV_LIST_FOREACH(payload_list(payload, "bitfields"), item) {
		sp_val *id = required(item, "bitfield_id");

		SP_PROPAGATE(NULL);
		candidates->set(spv_is_str(id) ? spv_as_str(id) : spv_to_str(id), item);
	}

	if (!candidates->has(candidate_id))
		return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError, "unknown bitfield candidate %s",
				candidate_id));

	bitfield = static_cast<sp_val*>(candidates->get(candidate_id));

	{
		sp_val *tables = required(payload, "tables"), *wanted;

		SP_PROPAGATE(NULL);

		wanted = required(bitfield, "table_id");
		SP_PROPAGATE(NULL);

		SPV_LIST_FOREACH(tables, item) {
			sp_val *id = required(item, "table_id");

			SP_PROPAGATE(NULL);

			if (spv_eq(id, wanted)) {
				table = item;
				break;
			}
		}
	}

	if (!table)
		return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError,
				"candidate %s names a table that is not present", candidate_id));

	/*
	 * One role per field the diagram shows, including a half of a wider
	 * value, which is the diagram's own label. A field positioned by a rule
	 * from outside the diagram is reviewed as a link, not as a role. The
	 * pairing is computed exactly as promotion and serving compute it.
	 */

	pairs = StandardValuePair::value_local_pairs(bitfield, table,
						      STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH, NULL);
	if (!pairs)
		return NULL;

	for (i = 0; i < pairs->len; i++) {
		Map *by_cell = (static_cast<const StandardValuePair*>(pairs->items[i]))->by_cell();
		const char *cell_id;
		void *segment;

		SP_MAP_FOREACH(by_cell, cell_id, segment) {
			segments->set(cell_id, segment);
			Set::add(value_local, cell_id);
		}
	}

	originals = StandardWordAssociation::field_candidates(bitfield, table, NULL, NULL,
								value_local);
	if (!originals)
		return NULL;

	/*
	 * A packed pair changes no candidate, only where its members sit, so
	 * this is read purely to reproduce the evidence a reviewer will bind.
	 */

	packed = StandardSemanticStore::packed_slots(this->store, standard_id, revision,
						      bitfield, table);
	if (!packed)
		return NULL;

	if (span_roles->len != originals->len)
		return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError,
				"candidate has %zu diagram field candidates; %zu were classified",
				originals->len, span_roles->len));

	available = this->normative_links(standard_id, revision,
							    candidate_id);
	if (!available)
		return NULL;

	{
		Vec *links = Map::values(available);

		for (i = 0; i < links->len; i++) {
			const StandardNormativeRangeLink *range = static_cast<const StandardNormativeRangeLink*>(links->items[i]);

			by_fingerprint->set(range->link_fingerprint, links->items[i]);
		}
	}

	for (i = 0; opts->accept_links && i < opts->accept_links->len; i++)
		decisions->set(opts->accept_links->items[i], (void *)1);

	for (i = 0; opts->decline_links && i < opts->decline_links->len; i++) {
		const char *value = opts->decline_links->items[i];

		if (decisions->has(value))
			return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError,
					"link %s is both accepted and declined", value));

		decisions->set(value, (void *)2);
	}

	decided = Map::keys(decisions);

	for (i = 0; i < decided->len; i++) {
		if (!by_fingerprint->has(decided->items[i]))
			unknown->push(decided->items[i]);
	}

	if (unknown->len) {
		unknown->sort();
		return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError,
				"this candidate offers no normative link %s", unknown->items[0]));
	}

	{
		Strv *offered = Map::keys(by_fingerprint);

		for (i = 0; i < offered->len; i++) {
			if (!decisions->has(offered->items[i]))
				pending_links->push(offered->items[i]);
		}
	}

	if (pending_links->len) {
		const StandardNormativeRangeLink *missing;

		pending_links->sort();
		missing = static_cast<const StandardNormativeRangeLink*>(by_fingerprint->get(pending_links->items[0]));

		return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError,
				"normative link %s positions %s and must be accepted or declined "
				"before this candidate can be approved", pending_links->items[0],
				sp_repr(missing->target_label)));
	}

	/*
	 * The facts are read from the live link, never from the command line:
	 * the reviewer names a link, the store records what that link says.
	 */

	reviewed = Vec::create();

	for (i = 0; i < decided->len; i++) {
		const char *key = decided->items[i];
		const char *role = static_cast<const char*>(opts->link_roles ? opts->link_roles->get(key) : NULL);
		StandardReviewedLink *link;

		if (!opts->link_roles || !opts->link_roles->has(key))
			role = "FIELD";

		link = StandardReviewedLink::of(static_cast<const StandardNormativeRangeLink*>(by_fingerprint->get(key)),
						 (uintptr_t)decisions->get(key) == 1, role);
		if (!link)
			return NULL;

		reviewed->push(link);
	}

	reviewed->sort(by_link_fingerprint, NULL);

	associations = StandardWordAssociation::associate_words(table);
	if (!associations)
		return NULL;

	reviewer = StandardSemanticStore::operator_identity(opts->reviewer);
	if (!reviewer)
		return NULL;

	reviewed_at = now();

	approval = StandardBitfieldApproval::create();
	approval->candidate_id = candidate_id;
	approval->verdict = verdict;
	approval->reviewer = reviewer;
	approval->reviewed_at = reviewed_at;

	/* Taken from the live store, never from anything supplied. */

	approval->structure_fingerprint = manifest->structure_fingerprint;
	approval->span_roles = span_roles->copy();
	approval->packet_identity = opts->packet_identity;
	approval->notes = opts->notes;
	approval->schema_version = STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION;
	approval->reviewed_links = reviewed;
	approval->review_evidence_fingerprint = standard_semantic_review_evidence_fingerprint(
		candidate_id, manifest->structure_fingerprint, table, originals, span_roles,
		associations, reviewed, segments, packed);
	if (!approval->review_evidence_fingerprint)
		return NULL;

	if (approval->validate() < 0)
		return NULL;

	if (this->load(standard_id, revision, &existing, NULL) < 0)
		return NULL;

	previous = static_cast<StandardBitfieldApproval*>(existing->get(candidate_id));

	/*
	 * A decision is recorded before it takes effect. Two files cannot be
	 * swapped as one, so the order is chosen for which half-done state is
	 * survivable: a decision logged but not yet active loses nothing, while
	 * an active approval no decision records is the hole the log closes.
	 */

	events = this->history->events(standard_id, revision, NULL);
	if (!events)
		return NULL;

	for (i = 0; i < events->len; i++)
		Set::add(recorded, SP_VEC_AT(StandardApprovalEvent, events, i)->event_id);

	if (previous) {
		const char *carried;

		if (same_decision(previous, approval)) {
			/*
			 * Nothing about what governs would change, so there is
			 * nothing to record: this keeps a repeated command out of
			 * the log without refusing a decision that differs.
			 */

			return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError,
					"this decision is already the active one for %s%s; change "
					"the verdict, roles, links or notes to record a new review",
					candidate_id,
					previous->event_id ? sp_fmt(" (%s)", previous->event_id) : ""));
		}

		/*
		 * An approval taken before the log existed is carried in first, so
		 * what it replaced is on the record before anything replaces it.
		 * The copy is faithful: its reviewer, time and evidence are its own.
		 */

		if (previous->event_id) {
			carried = previous->event_id;
		} else {
			StandardApprovalEvent *copy = StandardApprovalHistory::event_for(
				previous, standard_id, revision,
				APPROVAL_EVENT_TYPE_MIGRATED_INITIAL_APPROVAL, NULL);

			carried = copy->event_id;

			/*
			 * A migration may already have carried it in: the same
			 * decision always yields the same event, and carrying it
			 * twice must add nothing.
			 */

			if (!Set::has(recorded, carried))
				pending->push(copy);
		}

		supersedes = carried;
	}

	event = StandardApprovalHistory::event_for(
		approval, standard_id, revision,
		previous ? APPROVAL_EVENT_TYPE_REAPPROVAL : APPROVAL_EVENT_TYPE_INITIAL_APPROVAL,
		supersedes);

	/*
	 * Same candidate, verdict, roles, evidence, links and second: one
	 * command run twice, not a person reviewing twice.
	 */

	if (Set::has(recorded, event->event_id))
		return static_cast<StandardBitfieldApproval*>(sp_raise(&StandardSemanticError,
				"this exact decision is already recorded as %s", event->event_id));

	pending->push(event);

	if (this->history->append(standard_id, revision, pending) < 0)
		return NULL;

	active = SP_NEW(StandardBitfieldApproval);
	*active = *approval;
	active->event_id = event->event_id;
	active->supersedes = supersedes;
	existing->set(candidate_id, active);

	{
		char *path = this->path(standard_id, revision);

		if (!path)
			return NULL;

		if (write_canonical(path, approvals_document(standard_id, revision,
							     manifest->structure_fingerprint,
							     existing)) < 0)
			return NULL;
	}

	return active;
}

/**
 * @brief Carries approvals taken before the history log into it, unchanged.
 *
 * Each becomes one initial event holding the decision exactly as it was
 * recorded. The active row then names its event, so the pointer from what
 * governs to what was decided is written down rather than inferred.
 *
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param dry_run      Only report what would be done; nothing is written.
 * @return A list with one dict per event carried: "candidate_id",
 *         "event_id", "event_type", "verdict", "roles", "reviewer",
 *         "approved_at", "review_evidence_fingerprint" and
 *         "evidence_status". NULL with a pending error on failure.
 * @exception StandardSemanticError when the history is inconsistent with
 *            the active approvals, or the approvals cannot be read.
 * @exception StandardApprovalHistoryError when the history cannot be trusted.
 * @exception StandardStructureError when the structures cannot be loaded.
 */

sp_val *StandardApprovalStore::migrate_history(const char *standard_id, const char *revision,
					       bool dry_run)
{
	StandardStructureManifest *manifest;
	Map *active;
	Vec *planned;
	sp_val *problems, *report = spv_list();
	char *path;
	size_t i;

	if (this->structures->load(standard_id, revision, &manifest,
					  NULL) < 0)
		return NULL;

	if (this->load(standard_id, revision, &active, NULL) < 0)
		return NULL;

	/*
	 * Reading the log validates it whole, so a corrupt or forked history
	 * stops here. An active approval naming an event that does not describe
	 * it is the other unsafe case, and carrying more decisions in on top of
	 * that would only bury it.
	 */

	problems = this->history->verify(standard_id, revision, active);
	if (!problems)
		return NULL;

	if (spv_len(problems)) {
		Strv *parts = Strv::create();
		sp_val *problem;

		SPV_LIST_FOREACH(problems, problem)
			parts->push(sp_fmt("%s: %s",
						   spv_to_str(spv_get(problem, "candidate_id")),
						   spv_to_str(spv_get(problem, "reason"))));

		return static_cast<sp_val*>(sp_raise(&StandardSemanticError,
				"approval history is inconsistent with the active approvals: %s",
				sp_join("; ", parts)));
	}

	planned = this->history->migration_plan(standard_id, revision,
							   active);
	if (!planned)
		return NULL;

	for (i = 0; i < planned->len; i++) {
		const StandardApprovalEvent *item = static_cast<const StandardApprovalEvent*>(planned->items[i]);

		spv_append(report, spv_dict_of(
			"candidate_id", spv_str(item->candidate_id),
			"event_id", spv_str(item->event_id),
			"event_type", spv_str(approval_event_type_str(item->event_type)),
			"verdict", opt_str(item->verdict),
			"roles", spv_int((int64_t)item->span_roles->len),
			"reviewer", opt_str(item->reviewer),
			"approved_at", opt_str(item->approved_at),
			"review_evidence_fingerprint", opt_str(item->review_evidence_fingerprint),
			"evidence_status", spv_str(evidence_status_str(
				item->evidence_status())),
			NULL));
	}

	if (dry_run || planned->len == 0)
		return report;

	if (this->history->append(standard_id, revision, planned) < 0)
		return NULL;

	for (i = 0; i < planned->len; i++) {
		const StandardApprovalEvent *item = static_cast<const StandardApprovalEvent*>(planned->items[i]);
		StandardBitfieldApproval *carried = SP_NEW(StandardBitfieldApproval);

		*carried = *(StandardBitfieldApproval *)active->get(
									    item->candidate_id);
		carried->event_id = item->event_id;
		active->set(item->candidate_id, carried);
	}

	path = this->path(standard_id, revision);
	if (!path)
		return NULL;

	if (write_canonical(path, approvals_document(standard_id, revision,
						     manifest->structure_fingerprint, active)) < 0)
		return NULL;

	return report;
}

/**
 * @brief An empty manifest.
 *
 * @return A manifest with every field zero or NULL.
 */

StandardSemanticManifest *StandardSemanticManifest::create()
{
	return SP_NEW(StandardSemanticManifest);
}

/**
 * @brief The manifest as it is stored.
 *
 * @return A dict with one entry per field, in declaration order.
 */

sp_val *StandardSemanticManifest::to_val() const
{
	return spv_dict_of(
		"schema_version", spv_int(this->schema_version),
		"standard_id", opt_str(this->standard_id),
		"revision", opt_str(this->revision),
		"corpus_fingerprint", opt_str(this->corpus_fingerprint),
		"layout_fingerprint", opt_str(this->layout_fingerprint),
		"structure_fingerprint", opt_str(this->structure_fingerprint),
		"semantic_model_version", opt_str(this->semantic_model_version),
		"approved_candidate_count", spv_int(this->approved_candidate_count),
		"bitfield_definition_count", spv_int(this->bitfield_definition_count),
		"field_definition_count", spv_int(this->field_definition_count),
		"packet_definition_count", spv_int(this->packet_definition_count),
		"blocked_count", spv_int(this->blocked_count),
		"semantic_fingerprint", opt_str(this->semantic_fingerprint),
		"created_at", opt_str(this->created_at),
		NULL);
}

/**
 * @brief Optional text of a stored field: NULL for null, the text form otherwise.
 *
 * @param value  The stored value.
 * @return The text, or NULL.
 */

static const char *text_of(const sp_val *value)
{
	return spv_is_none(value) ? NULL : spv_to_str(value);
}

/**
 * @brief Reads a stored manifest.
 *
 * @param raw  A dict with one entry per field.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSemanticError when raw is not a dict or lacks a field.
 */

StandardSemanticManifest *StandardSemanticManifest::from_val(const sp_val *raw)
{
	static const char *const fields[] = {
		"schema_version", "standard_id", "revision", "corpus_fingerprint",
		"layout_fingerprint", "structure_fingerprint", "semantic_model_version",
		"approved_candidate_count", "bitfield_definition_count",
		"field_definition_count", "packet_definition_count", "blocked_count",
		"semantic_fingerprint", "created_at",
	};
	StandardSemanticManifest *self;
	size_t i;

	switch (spv_kind(raw)) {
	case SPV_DICT:
		break;
	case SPV_LIST:
		return static_cast<StandardSemanticManifest*>(sp_raise(&StandardSemanticError, "malformed semantic manifest: list indices "
				"must be integers or slices, not str"));
	case SPV_STR:
		return static_cast<StandardSemanticManifest*>(sp_raise(&StandardSemanticError, "malformed semantic manifest: string "
				"indices must be integers, not 'str'"));
	default:
		return static_cast<StandardSemanticManifest*>(sp_raise(&StandardSemanticError, "malformed semantic manifest: '%s' object "
				"is not subscriptable",
				spv_is_bool(raw) ? "bool" : spv_is_int(raw) ? "int" :
				spv_is_float(raw) ? "float" : "NoneType"));
	}

	for (i = 0; i < SP_ARRAY_LEN(fields); i++) {
		if (!spv_has(raw, fields[i]))
			return static_cast<StandardSemanticManifest*>(sp_raise(&StandardSemanticError, "malformed semantic manifest: '%s'",
					fields[i]));
	}

	self = StandardSemanticManifest::create();
	self->schema_version = spv_as_int(spv_get(raw, "schema_version"), 0);
	self->standard_id = text_of(spv_get(raw, "standard_id"));
	self->revision = text_of(spv_get(raw, "revision"));
	self->corpus_fingerprint = text_of(spv_get(raw, "corpus_fingerprint"));
	self->layout_fingerprint = text_of(spv_get(raw, "layout_fingerprint"));
	self->structure_fingerprint = text_of(spv_get(raw, "structure_fingerprint"));
	self->semantic_model_version = text_of(spv_get(raw, "semantic_model_version"));
	self->approved_candidate_count = spv_as_int(spv_get(raw, "approved_candidate_count"), 0);
	self->bitfield_definition_count =
		spv_as_int(spv_get(raw, "bitfield_definition_count"), 0);
	self->field_definition_count = spv_as_int(spv_get(raw, "field_definition_count"), 0);
	self->packet_definition_count = spv_as_int(spv_get(raw, "packet_definition_count"), 0);
	self->blocked_count = spv_as_int(spv_get(raw, "blocked_count"), 0);
	self->semantic_fingerprint = text_of(spv_get(raw, "semantic_fingerprint"));
	self->created_at = text_of(spv_get(raw, "created_at"));

	return self;
}

/**
 * @brief Summarises a set of definitions, pinning what it was built from.
 *
 * @param semantics              The definitions.
 * @param standard_id            Standard identifier.
 * @param revision               Revision label.
 * @param corpus_fingerprint     Fingerprint of the corpus they were built on.
 * @param layout_fingerprint     Fingerprint of the layout.
 * @param structure_fingerprint  Fingerprint of the geometry.
 * @param approved               Number of approved candidates.
 * @param created_at             Creation time; NULL for the current UTC time, to the second.
 * @return The manifest.
 */

StandardSemanticManifest *StandardSemanticStore::build_semantic_manifest(const StandardSemanticSet *semantics,
										  const char *standard_id,
										  const char *revision,
										  const char *corpus_fingerprint,
										  const char *layout_fingerprint,
										  const char *structure_fingerprint,
										  int64_t approved,
										  const char *created_at)
{
	StandardSemanticManifest *manifest = StandardSemanticManifest::create();
	size_t i;

	manifest->schema_version = STANDARD_SEMANTIC_SEMANTIC_SCHEMA_VERSION;
	manifest->standard_id = standard_id;
	manifest->revision = revision;
	manifest->corpus_fingerprint = corpus_fingerprint;
	manifest->layout_fingerprint = layout_fingerprint;
	manifest->structure_fingerprint = structure_fingerprint;
	manifest->semantic_model_version = STANDARD_SEMANTIC_SEMANTIC_MODEL_VERSION;
	manifest->approved_candidate_count = approved;
	manifest->bitfield_definition_count = (int64_t)semantics->bitfields->len;

	for (i = 0; i < semantics->bitfields->len; i++) {
		const StandardBitfieldDefinition *item = static_cast<const StandardBitfieldDefinition*>(semantics->bitfields->items[i]);

		manifest->field_definition_count += (int64_t)item->fields->len;
	}

	manifest->packet_definition_count = (int64_t)semantics->packets->len;
	manifest->blocked_count = (int64_t)spv_len(semantics->blocked);
	manifest->semantic_fingerprint = standard_semantic_semantic_fingerprint(semantics);
	manifest->created_at = !sp_empty(created_at) ? created_at : now();

	return manifest;
}

/**
 * @brief The semantic store over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The semantic store.
 */

StandardSemanticStore *StandardSemanticStore::create(StandardStore *store)
{
	StandardSemanticStore *self = SP_NEW(StandardSemanticStore);

	self->store = store;
	self->structures = StandardStructureStore::create(store);

	return self;
}

/**
 * @brief The definitions directory of one revision.
 *
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param create       Create the directory, private to its owner, when absent.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardSemanticError when the path is a symlink or leaves its revision.
 * @exception StandardStoreError when the revision's path is invalid.
 */

char *StandardSemanticStore::directory(const char *standard_id, const char *revision, bool create)
{
	char *base, *path, *resolved, *base_resolved;

	base = StandardStoreRevision::dir(this->store, standard_id, revision, create);
	if (!base)
		return NULL;

	path = sp_path_join(base, STANDARD_SEMANTIC_STORE_SEMANTIC_DIRECTORY, NULL);

	if (sp_fs_exists(path) && sp_fs_is_link(path))
		return static_cast<char*>(sp_raise(&StandardSemanticError, "semantic path uses a symlink"));

	if (create) {
		if (sp_fs_mkdir(path, 0700, true, true) < 0 || sp_fs_chmod(path, 0700) < 0)
			return NULL;
	}

	if (sp_fs_exists(path)) {
		resolved = sp_path_resolve(path, false);
		if (!resolved)
			return NULL;

		base_resolved = sp_path_resolve(base, false);
		if (!base_resolved)
			return NULL;

		if (!sp_streq(sp_path_parent(resolved), base_resolved))
			return static_cast<char*>(sp_raise(&StandardSemanticError,
					"semantic path escapes its revision"));
	}

	return path;
}

/**
 * @brief Writes a set of definitions, but only if its manifest is true of it.
 *
 * @param manifest   Manifest of the definitions.
 * @param semantics  The definitions.
 * @return The directory written to; NULL with a pending error on failure.
 * @exception StandardSemanticError when a fingerprint is not a lowercase
 *            SHA-256, the manifest does not describe the definitions, or
 *            they were built against other geometry.
 * @exception StandardStructureError when the structures cannot be loaded.
 */

char *StandardSemanticStore::save(const StandardSemanticManifest *manifest,
				  const StandardSemanticSet *semantics)
{
	const char *values[] = {
		manifest->corpus_fingerprint, manifest->layout_fingerprint,
		manifest->structure_fingerprint, manifest->semantic_fingerprint,
	};
	static const char *const names[] = { "corpus", "layout", "structure", "semantic" };
	StandardStructureManifest *structures;
	char *fingerprint, *directory;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(values); i++) {
		if (!values[i] || !Re::fullmatch_p(SHA256, 0, values[i]))
			return static_cast<char*>(sp_raise(&StandardSemanticError,
					"%s fingerprint must be a lowercase SHA-256", names[i]));
	}

	fingerprint = standard_semantic_semantic_fingerprint(semantics);
	if (!fingerprint)
		return NULL;

	if (!sp_streq(fingerprint, manifest->semantic_fingerprint))
		return static_cast<char*>(sp_raise(&StandardSemanticError,
				"manifest does not describe these definitions"));

	if (this->structures->load(manifest->standard_id,
					  manifest->revision, &structures, NULL) < 0)
		return NULL;

	if (!sp_streq(structures->structure_fingerprint, manifest->structure_fingerprint))
		return static_cast<char*>(sp_raise(&StandardSemanticError,
				"definitions were built against other geometry"));

	directory = this->directory(manifest->standard_id,
						      manifest->revision, true);
	if (!directory)
		return NULL;

	if (write_canonical(sp_path_join(directory, STANDARD_SEMANTIC_STORE_SEMANTIC_FILE, NULL),
			    semantics->to_val()) < 0)
		return NULL;

	/* The manifest is the commit marker and is always written last. */

	if (write_canonical(sp_path_join(directory, STANDARD_SEMANTIC_STORE_MANIFEST_FILE, NULL),
			    manifest->to_val()) < 0)
		return NULL;

	return directory;
}

/**
 * @brief Reads one JSON file of the definitions directory.
 *
 * NULL is a valid result (a file holding null): test sp_err() after the call.
 *
 * @param path  The file.
 * @return The parsed content.
 * @exception StandardSemanticError when the file is missing or not valid JSON.
 */

static sp_val *read_semantic_file(const char *path)
{
	char *text = sp_fs_read_text(path);
	sp_val *value = NULL;

	if (text)
		value = sp_json_loads(text);

	if (!sp_err())
		return value;

	if (sp_err_is(&FileNotFoundError)) {
		sp_err_clear();
		return static_cast<sp_val*>(sp_raise(&StandardSemanticError, "no semantic definitions for this revision"));
	}

	if (sp_err_is(&ValueError)) {
		char *reason = sp_strdup(sp_err_msg());

		sp_err_clear();
		return static_cast<sp_val*>(sp_raise(&StandardSemanticError, "semantic store is unreadable: %s", reason));
	}

	return NULL;
}

/**
 * @brief Loads definitions, refusing any whose inputs have moved.
 *
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param manifest     Receives the manifest; may be NULL.
 * @param payload      Receives the stored definitions, a dict; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardSemanticError when the revision has no definitions
 *            ("no semantic definitions for this revision"), or they are
 *            unreadable or stale against the corpus, layout or geometry.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

int StandardSemanticStore::load(const char *standard_id, const char *revision,
				StandardSemanticManifest **manifest_out,
				sp_val **payload_out)
{
	static const char *const names[] = {
		STANDARD_SEMANTIC_STORE_MANIFEST_FILE, STANDARD_SEMANTIC_STORE_SEMANTIC_FILE,
	};
	StandardSemanticManifest *manifest;
	StandardStructureManifest *structures;
	StandardIngestionManifest *corpus;
	char *directory, *base, *layout;
	sp_val *raw, *payload;
	size_t i;

	directory = this->directory(standard_id, revision, false);
	if (!directory)
		return -1;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		if (sp_fs_is_link(sp_path_join(directory, names[i], NULL)))
			return SP_RAISE_INT(&StandardSemanticError, "semantic file uses a symlink");
	}

	raw = read_semantic_file(sp_path_join(directory, STANDARD_SEMANTIC_STORE_MANIFEST_FILE,
					      NULL));
	SP_PROPAGATE(-1);

	manifest = StandardSemanticManifest::from_val(raw);
	if (!manifest)
		return -1;

	payload = read_semantic_file(sp_path_join(directory, STANDARD_SEMANTIC_STORE_SEMANTIC_FILE,
						  NULL));
	SP_PROPAGATE(-1);

	corpus = this->store->verify_corpus(standard_id, revision, false);
	if (!corpus)
		return -1;

	if (!sp_streq(manifest->corpus_fingerprint, corpus->corpus_manifest_sha256))
		return SP_RAISE_INT(&StandardSemanticError,
				    "semantic definitions are stale: the canonical corpus has "
				    "changed");

	base = StandardStoreRevision::dir(this->store, standard_id, revision, false);
	if (!base)
		return -1;

	layout = sp_path_join(base, "layout.json", NULL);

	if (sp_fs_is_file(layout) && !sp_fs_is_link(layout)) {
		char *text = sp_fs_read_text(layout);
		sp_val *parsed, *current;
		bool same;

		if (!text)
			return -1;

		parsed = sp_json_loads(text);
		SP_PROPAGATE(-1);

		if (!spv_is_dict(parsed))
			return SP_RAISE_INT(&AttributeError, "'%s' object has no attribute 'get'",
					    type_name(parsed));

		current = spv_get(parsed, "layout_fingerprint");
		same = spv_is_none(current) ? manifest->layout_fingerprint == NULL
			: spv_is_str(current) && manifest->layout_fingerprint &&
			  sp_streq(spv_as_str(current), manifest->layout_fingerprint);

		if (!same)
			return SP_RAISE_INT(&StandardSemanticError,
					    "semantic definitions are stale: the layout has changed");
	}

	if (this->structures->load(standard_id, revision, &structures,
					  NULL) < 0)
		return -1;

	if (!sp_streq(structures->structure_fingerprint, manifest->structure_fingerprint))
		return SP_RAISE_INT(&StandardSemanticError,
				    "semantic definitions are stale: the geometry has changed");

	if (manifest_out)
		*manifest_out = manifest;

	if (payload_out)
		*payload_out = payload;

	return 0;
}

/**
 * @brief Whether the definitions of a revision can be used.
 *
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return "READY", or "UNAVAILABLE (" the reason ")"; NULL with a pending
 *         error when the load fails in a way that is not a refusal.
 */

char *StandardSemanticStore::state(const char *standard_id, const char *revision)
{
	if (this->load(standard_id, revision, NULL, NULL) < 0) {
		if (sp_err_is(&StandardSemanticError) || sp_err_is(&StandardStoreError) ||
		    sp_err_is(&FileNotFoundError)) {
			char *reason = sp_fmt("UNAVAILABLE (%s)", sp_err_msg());

			sp_err_clear();
			return reason;
		}

		return NULL;
	}

	return sp_strdup("READY");
}
