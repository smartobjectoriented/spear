/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the bounded walk from primary hits to the companions they need. */

#include <math.h>

#include <common/sp_test.h>
#include <client/standard/standard_evidence_completion.h>

/**
 * @brief Gives a small corpus with a citation, shared names and a table row.
 *
 * @return A list of unit dicts.
 */

static sp_val *units(void)
{
	return sp_json_loads(
		"["
		"{\"source_id\": \"std-a\", \"section\": \"5.2\", \"text\": \"Rule 5.2-1 The AckV "
		"flag shall be set when ReqX is received.\", \"unit_position\": 1, "
		"\"content_type\": \"REQUIREMENT\", \"page\": 3},"
		"{\"source_id\": \"std-b\", \"section\": \"5.2\", \"text\": \"Rule 5.2-2 The sender "
		"shall wait. See Rule 5.2-1 and Table 4.\", \"unit_position\": 2, "
		"\"content_type\": \"REQUIREMENT\", \"page\": 3},"
		"{\"source_id\": \"std-c\", \"section\": \"5.2\", \"text\": \"Rule 5.2-3 The ReqX "
		"field may be ignored.\", \"unit_position\": 3, \"content_type\": \"REQUIREMENT\", "
		"\"page\": 3},"
		"{\"source_id\": \"std-d\", \"section\": \"6\", \"text\": \"Permission 6-1 The AckV "
		"bit may stay low.\", \"unit_position\": 4, \"content_type\": \"REQUIREMENT\", "
		"\"page\": 4, \"retrievable\": false},"
		"{\"source_id\": \"std-e\", \"section\": \"7\", \"text\": \"caption only row\", "
		"\"unit_position\": 5, \"content_type\": \"TABLE\", \"page\": 4, "
		"\"table_structure\": {\"caption\": \"Control packet ackv\", "
		"\"columns\": [\"Bit#\", \"Name\"]}}"
		"]");
}

/**
 * @brief Writes the neighbours of a unit as "relation:target" pairs.
 *
 * @param c          Completion.
 * @param source_id  Unit.
 * @return The pairs joined by ",".
 */

static char *neighbours(const struct completion *c, const char *source_id)
{
	struct sp_vec *edges = relation_graph_neighbours(c->graph, source_id);
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	for (i = 0; i < edges->len; i++) {
		const struct relation_graph_neighbour *edge = static_cast<const struct relation_graph_neighbour*>(edges->items[i]);

		sp_strv_push(parts, sp_fmt("%s:%s", edge->relation, edge->target));
	}

	return sp_join(",", parts);
}

/**
 * @brief Checks BM25 against values the reference implementation gives.
 */

static void test_bm25(void)
{
	struct bm25 *b = bm25_new(sp_strv_of("the cat sat", "the dog", "cat cat", NULL));

	SP_EXPECT(fabs(bm25_score(b, sp_strv_of("cat", "the", NULL), 0) - 0.8329178239797846) <
		  1e-15);
	SP_EXPECT(fabs(bm25_score(b, sp_strv_of("cat", NULL), 2) - 0.7037487496727591) < 1e-15);
	SP_EXPECT(fabs(b->average - 2.3333333333333335) < 1e-15);
	bm25_score(b, sp_strv_of("cat", NULL), 7);
	SP_EXPECT(sp_err_is(&IndexError));
	sp_err_clear();
}

/**
 * @brief Checks the relations of the graph and the companions offered.
 */

static void test_completion(void)
{
	struct completion *c = completion_new(units());
	sp_val *found;

	SP_EXPECT(c != NULL);
	SP_EXPECT_STR(neighbours(c, "std-a"), "SHARED_EXACT_TECHNICAL_IDENTIFIER:std-c,"
					      "SHARED_EXACT_TECHNICAL_IDENTIFIER:std-d");
	SP_EXPECT_STR(neighbours(c, "std-b"), "EXPLICIT_REFERENCE:std-a");
	SP_EXPECT_STR(neighbours(c, "std-x"), "");

	found = completion_candidates(c, "AckV flag sender", sp_strv_of("std-b", NULL));
	SP_EXPECT_INT(spv_len(found), 1);
	SP_EXPECT_STR(spv_get_str(spv_at(found, 0), "relation"), "EXPLICIT_REFERENCE");
	SP_EXPECT_STR(spv_get_str(spv_at(found, 0), "reached_from"), "std-b");
	SP_EXPECT(fabs(spv_get_float(spv_at(found, 0), "score", 0) - 1.74047705035402) < 1e-12);

	found = completion_complete(c, "AckV flag", sp_strv_of("std-a", NULL), 2);
	SP_EXPECT_STR(sp_json_dumps(found),
		      "[{\"source_id\": \"std-a\", \"role\": \"PRIMARY\", \"relation\": null}, "
		      "{\"source_id\": \"std-c\", \"role\": \"COMPANION\", \"relation\": "
		      "\"SHARED_EXACT_TECHNICAL_IDENTIFIER\", \"reached_from\": \"std-a\"}, "
		      "{\"source_id\": \"std-d\", \"role\": \"COMPANION\", \"relation\": "
		      "\"SHARED_EXACT_TECHNICAL_IDENTIFIER\", \"reached_from\": \"std-a\"}]");
}

/**
 * @brief Checks that a table row is ranked by the caption and headers it sits under.
 *
 * The original read the grid as an attribute of the unit dict and so never
 * found it; the port reads the dict's "table_structure".
 */

static void test_structural_context(void)
{
	struct completion *c = completion_new(units());

	SP_EXPECT(fabs(completion_score(c, sp_strv_of("ackv", NULL), "std-e") -
		       0.7617001984175223) < 1e-12);
	SP_EXPECT(completion_score(c, sp_strv_of("ackv", NULL), "std-d") == 0.0);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_bm25);
	SP_RUN(test_completion);
	SP_RUN(test_structural_context);

	return sp_test_report();
}
