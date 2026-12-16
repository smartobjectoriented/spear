/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Retrieval text, offload labels, the matrix encoding and the similarity. */

#include <common/sp.h>
#include <common/sp_hash.h>
#include <common/sp_test.h>

#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_vector_index.h>

/**
 * @brief The text a table row is embedded from carries its caption and headers.
 */

static void test_retrieval_text(void)
{
	StandardDocumentUnit *unit = StandardDocumentUnit::create();
	StandardTableStructure *table = StandardTableStructure::create();

	table->caption = "Table 3";
	table->columns = Strv::of("Bit#", "", "Name", NULL);
	unit->section = "4.2";
	unit->heading_path = Strv::of("A", "B", NULL);
	unit->text = "row text";

	SP_EXPECT_STR(standard_vector_index_retrieval_text(unit), "Section 4.2\nA > B\nrow text");

	unit->table_structure = table;
	SP_EXPECT_STR(standard_vector_index_retrieval_text(unit),
		      "Section 4.2\nA > B\nTable 3 Bit# Name\nrow text");
	SP_EXPECT_INT(standard_vector_index_structural_context(NULL)->len, 0);
}

/**
 * @brief Labels, matrix bytes and similarity match the reference values.
 */

static void test_values(void)
{
	static const float rows[] = { 0.6f, 0.8f, 1.0f, 0.0f, 0.0f, -1.0f };
	const double left[] = { 0.6, 0.8 }, right[] = { 0.8, 0.6 };
	struct sp_bytes encoded;

	SP_EXPECT_STR(standard_vector_index_offload_label("user@gpu-host"),
		      "offload:host-bfd92f858f62");

	encoded = standard_vector_index_encode_vectors(rows, 3, 2);
	SP_EXPECT_INT(encoded.len, 152);
	SP_EXPECT_STR(sp_sha256_hex_bytes(encoded.data, encoded.len),
		      "8b21b96362a223c8bb41ddaa4e4bbdf128344577886b6de4c533a79934dcb1a1");

	SP_EXPECT(standard_vector_index_cosine_similarity(left, 2, right, 2) == 0.96);
	SP_EXPECT(!sp_err());

	standard_vector_index_cosine_similarity(left, 1, right, 2);
	SP_EXPECT(sp_err_is(&StandardStoreError));
	SP_EXPECT_STR(sp_err_msg(), "vector dimension mismatch");
	sp_err_clear();
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_retrieval_text);
	SP_RUN(test_values);

	return sp_test_report();
}
