/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of semantic bitfield promotion: ruler order, approvals, field positions. */

#include <common/sp_test.h>
#include <client/standard/standard_semantic.h>

/**
 * @brief Gives a list of integers counting down.
 *
 * @param high  First integer.
 * @param low   Last integer.
 * @return [high, high - 1, ..., low].
 */

static sp_val *down(int64_t high, int64_t low)
{
	sp_val *list = spv_list();
	int64_t i;

	for (i = high; i >= low; i--)
		spv_append(list, spv_int(i));

	return list;
}

/**
 * @brief Checks that the bit order is read off the ruler.
 */

static void test_bit_order(void)
{
	SP_EXPECT_INT(standard_semantic_bit_order_of(down(31, 29)), BIT_ORDER_MSB_TO_LSB);
	SP_EXPECT_INT(standard_semantic_bit_order_of(sp_json_loads("[0, 1, 2]")),
		      BIT_ORDER_LSB_TO_MSB);
	SP_EXPECT_INT(standard_semantic_bit_order_of(sp_json_loads("[3, 1]")), BIT_ORDER_UNKNOWN);
	SP_EXPECT_INT(standard_semantic_bit_order_of(sp_json_loads("[5]")), BIT_ORDER_UNKNOWN);
}

/**
 * @brief Reads an approval record and gives its JSON or its error.
 *
 * @param extra  JSON members added to a valid record, or "".
 * @return The serialized approval, or "<error type>: <message>".
 */

static const char *approval(const char *extra)
{
	sp_val *raw = sp_json_loads(sp_fmt(
		"{\"candidate_id\": \"bit-0123456789abcdef\", \"verdict\": \"PASS\", "
		"\"reviewer\": \"dan\", \"reviewed_at\": \"t\", \"structure_fingerprint\": "
		"\"%s\"%s}",
		sp_repeat("a", 64), extra));
	StandardBitfieldApproval *a = StandardBitfieldApproval::from_val(raw);
	const char *out;

	if (!a) {
		out = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();

		return out;
	}

	return sp_json_dumps(a->to_val());
}

/**
 * @brief Checks approval records, valid and refused.
 */

static void test_approval(void)
{
	SP_EXPECT_STR(approval(""),
		      sp_fmt("{\"candidate_id\": \"bit-0123456789abcdef\", \"verdict\": \"PASS\", "
			     "\"reviewer\": \"dan\", \"reviewed_at\": \"t\", "
			     "\"structure_fingerprint\": \"%s\", \"span_roles\": [], "
			     "\"packet_identity\": null, \"notes\": null, \"schema_version\": 1, "
			     "\"reviewed_links\": [], \"review_evidence_fingerprint\": null, "
			     "\"event_id\": null, \"supersedes\": null}",
			     sp_repeat("a", 64)));
	SP_EXPECT_STR(approval(", \"reviewer\": \"Claude-bot\""),
		      "StandardSemanticError: an assistant identity cannot approve a semantic "
		      "promotion");
	SP_EXPECT_STR(approval(", \"verdict\": \"MAYBE\""),
		      "StandardSemanticError: unknown verdict 'MAYBE'");
	SP_EXPECT_STR(approval(", \"span_roles\": [\"FIELD\", \"X\"]"),
		      "StandardSemanticError: unknown span role 'X'");
	SP_EXPECT_STR(approval(", \"schema_version\": 3"),
		      "StandardSemanticError: approval schema v3 is newer than this build");
	SP_EXPECT_STR(approval(", \"candidate_id\": \"bit-1\""),
		      "StandardSemanticError: malformed bitfield candidate id");
	SP_EXPECT(!StandardBitfieldApproval::from_val(sp_json_loads("{\"verdict\": \"PASS\"}")));
	SP_EXPECT_STR(sp_err_msg(), "malformed approval: 'candidate_id'");
	sp_err_clear();
}

/**
 * @brief Resolves one position and writes what came out.
 *
 * @param text     Cell text.
 * @param covered  JSON list of the labels the span covers.
 * @param ruler    The ruler labels.
 * @return "msb lsb source gmsb glsb warnings" or "why|blocking".
 */

static const char *position(const char *text, const char *covered, sp_val *ruler)
{
	const char *why;
	bool blocking;
	StandardSemanticPosition *p = standard_semantic_resolve_position(
		text, "c1", Strv::of("std-x", NULL), "DIRECT_TEXT_MATCH",
		sp_json_loads(covered), ruler, NULL, &why, &blocking);

	if (!p)
		return sp_fmt("%s|%d", why, blocking);

	return sp_fmt("%lld %lld %s %s %s %s", (long long)p->msb, (long long)p->lsb,
		      position_source_str(p->source), spv_repr(p->geometry_msb),
		      spv_repr(p->geometry_lsb), sp_join(",", p->warnings));
}

/**
 * @brief Checks which authority positions a field, strongest first.
 */

static void test_resolve_position(void)
{
	sp_val *ruler = down(31, 0);

	SP_EXPECT_STR(position("Ack[3:0]", "[3, 2, 1, 0]", ruler), "3 0 STATED_RANGE 3 0 ");
	SP_EXPECT_STR(position("Ack[3:0]", "[7, 6]", ruler),
		      "3 0 STATED_RANGE 7 6 GEOMETRY_RANGE_CONFLICT");
	SP_EXPECT_STR(position("Two [3:0] [7:4]", "[3]", ruler),
		      "the label states more than one bit range|0");
	SP_EXPECT_STR(position("Big[63:32]", "[]", ruler),
		      "stated range refused (RANGE_EXCEEDS_WORD_WIDTH, RANGE_OUTSIDE_RULER)|0");
	SP_EXPECT_STR(position("Len (15-8)", "[]", ruler), "15 8 STATED_RANGE None None ");
	SP_EXPECT_STR(position("Flag", "[7, 6, 5]", ruler), "7 5 GEOMETRIC_RULER 7 5 ");
	SP_EXPECT_STR(position("Flag", "[7, 5]", ruler), "the span covers a broken label range|1");
	SP_EXPECT_STR(position("Flag", "[40]", ruler),
		      "the span covers labels the ruler does not have|1");
}

/**
 * @brief Checks why an unpositioned label has no position.
 */

static void test_unresolved_label(void)
{
	StandardUnresolvedLabel *label = standard_semantic_unresolved_label_of(
		sp_json_loads("{\"text\": \" Big[63:32] \", \"cell_id\": \"c9\"}"), down(31, 0), 0);

	SP_EXPECT_STR(sp_json_dumps(label->to_val()),
		      "{\"label\": \"Big[63:32]\", \"cell_id\": \"c9\", \"cause\": "
		      "\"VALUE_LOCAL_DEFERRED\", \"declared_msb\": 63, \"declared_lsb\": 32}");
	label = standard_semantic_unresolved_label_of(
		sp_json_loads("{\"text\": \"Name\", \"cell_id\": \"c9\"}"), down(31, 0), 0);
	SP_EXPECT_INT(label->cause, UNRESOLVED_CAUSE_NO_DETERMINISTIC_RANGE);
	SP_EXPECT(!standard_semantic_unresolved_label_of(sp_json_loads("{\"text\": \"x\"}"),
							 down(31, 0), 0));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_bit_order);
	SP_RUN(test_approval);
	SP_RUN(test_resolve_position);
	SP_RUN(test_unresolved_label);

	return sp_test_report();
}
