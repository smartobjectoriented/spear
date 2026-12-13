/* SPDX-License-Identifier: Apache-2.0 */
/* Event identity, serialization and the refusal of malformed log lines. */

#include <common/sp.h>
#include <common/sp_test.h>

#include <client/standard/standard_approval_history.h>

/**
 * @brief The event used by every check, before sealing.
 *
 * @return The event.
 */

static struct standard_approval_event *sample(void)
{
	struct standard_approval_event *event = standard_approval_event_new();

	event->candidate_id = "bit-0123456789abcdef";
	event->standard_id = "std";
	event->revision = "r1";
	event->verdict = "APPROVED";
	event->span_roles = sp_strv_of("FIELD", "RESERVED", NULL);
	event->reviewer = "alice";
	event->approved_at = "2026-01-01T00:00:00+00:00";
	event->structure_fingerprint = sp_repeat("a", 64);
	spv_append(event->reviewed_links, spv_dict_of("x", spv_int(1), NULL));
	event->notes = "n";
	event->approval_schema_version = 2;
	event->event_type = APPROVAL_EVENT_TYPE_INITIAL_APPROVAL;

	return event;
}

/**
 * @brief The sealed id and the evidence status match the reference values.
 */

static void test_sealed(void)
{
	struct standard_approval_event *sealed =
		standard_approval_event_sealed(sample(), "2026-02-02T00:00:00+00:00");

	SP_EXPECT_STR(sealed->event_id, "evt-3a116b66fc40f5a0");
	SP_EXPECT_STR(sealed->recorded_at, "2026-02-02T00:00:00+00:00");
	SP_EXPECT_STR(evidence_status_str(standard_approval_event_evidence_status(sealed)),
		      "PREDATES_EVIDENCE_BINDING");
	SP_EXPECT_STR(spv_get_str(standard_approval_event_to_val(sealed), "evidence_status"),
		      "PREDATES_EVIDENCE_BINDING");
}

/**
 * @brief Reads a modified copy of the sample's serialization and returns the error.
 *
 * @param key    Field to change; NULL changes nothing.
 * @param value  New value; NULL with remove set deletes the field.
 * @param remove Delete the field instead of setting it.
 * @return The message of the pending error, cleared; "" when none.
 */

static const char *refusal(const char *key, sp_val *value, bool remove)
{
	sp_val *raw = standard_approval_event_to_val(
		standard_approval_event_sealed(sample(), "2026-02-02T00:00:00+00:00"));
	const char *message = "";

	if (remove)
		spv_del(raw, key);
	else if (key)
		spv_set(raw, key, value);

	if (!standard_approval_event_from_val(raw)) {
		SP_EXPECT(sp_err_is(&StandardApprovalHistoryError));
		message = sp_strdup(sp_err_msg());
		sp_err_clear();
	}

	return message;
}

/**
 * @brief Malformed events are refused with the reference messages.
 */

static void test_from_val(void)
{
	struct standard_approval_event *event;
	sp_val *raw;

	SP_EXPECT_STR(refusal("event_type", spv_str("NOPE"), false),
		      "malformed approval event: 'NOPE' is not a valid ApprovalEventType");
	SP_EXPECT_STR(refusal("reviewer", NULL, true), "malformed approval event: 'reviewer'");
	SP_EXPECT_STR(refusal("approval_schema_version", spv_str("x"), false),
		      "malformed approval event: invalid literal for int() with base 10: 'x'");
	SP_EXPECT_STR(refusal("approval_schema_version", NULL, false),
		      "malformed approval event: int() argument must be a string, a bytes-like "
		      "object or a real number, not 'NoneType'");

	SP_EXPECT(!standard_approval_event_from_val(spv_list()));
	SP_EXPECT_STR(sp_err_msg(), "malformed approval event: list indices must be integers "
		      "or slices, not str");
	sp_err_clear();

	SP_EXPECT(!standard_approval_event_from_val(NULL));
	SP_EXPECT_STR(sp_err_msg(), "malformed approval event: 'NoneType' object is not "
		      "subscriptable");
	sp_err_clear();

	raw = standard_approval_event_to_val(
		standard_approval_event_sealed(sample(), "2026-02-02T00:00:00+00:00"));
	spv_set_str(raw, "notes", "");
	spv_set_str(raw, "approval_schema_version", "7");
	event = standard_approval_event_from_val(raw);
	SP_EXPECT(event != NULL);
	SP_EXPECT(event && event->notes == NULL);
	SP_EXPECT_INT(event ? event->approval_schema_version : 0, 7);
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_sealed);
	SP_RUN(test_from_val);

	return sp_test_report();
}
