/* SPDX-License-Identifier: Apache-2.0 */
/* Derived names, the retrieval modes, and an ingestion round trip. */

#include <common/sp.h>
#include <common/sp_test.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>

#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>

/* Two units and their manifest, as the reference implementation serializes them. */

static const char FIXTURE[] =
	"{\"units\": [{\"source_id\": \"std-19d2e6f2b84917cdf073a834eb33ceb4\", \"standar"
	"d_id\": \"std\", \"revision\": \"r1\", \"section\": \"4.0\", \"page\": 1, \"head"
	"ing_path\": [\"4 Reset\"], \"content_type\": \"REQUIREMENT\", \"modality\": \"SH"
	"ALL\", \"text\": \"The device shall reset.\", \"source_pdf_sha256\": \"932d2676c"
	"1e461ba50d559bba416fbc6af8da1f74309ae81370c615223d0e349\", \"source_content_sha2"
	"56\": \"4cc8f4a6a2dab9f1934aafe394bd6fac6e2ff45d2152aff3eac18e3a24a836e7\", \"ex"
	"tractor_version\": \"x1\", \"parent_source_id\": null, \"cross_references\": [],"
	" \"warnings\": [], \"needs_review\": false, \"needs_structured_review\": false, "
	"\"schema_version\": 3, \"layout_kind\": \"PROSE\", \"retrievable\": true, \"is_f"
	"ront_matter\": false, \"is_toc_entry\": false, \"possible_table_continuation\": "
	"false, \"unit_position\": 0, \"table_structure\": null}, {\"source_id\": \"std-8"
	"bb46a15fd66fcfe8f4ee0183a87c3d3\", \"standard_id\": \"std\", \"revision\": \"r1\""
	", \"section\": \"4.1\", \"page\": 2, \"heading_path\": [\"4 Reset\"], \"content_"
	"type\": \"REQUIREMENT\", \"modality\": \"SHALL\", \"text\": \"Bits 7:0 hold the "
	"count.\", \"source_pdf_sha256\": \"932d2676c1e461ba50d559bba416fbc6af8da1f74309a"
	"e81370c615223d0e349\", \"source_content_sha256\": \"20307e3bffa244a28447db54dd4a"
	"bc9b40a5e062c2357e41200891bf40bf2fe9\", \"extractor_version\": \"x1\", \"parent_"
	"source_id\": null, \"cross_references\": [], \"warnings\": [], \"needs_review\":"
	" false, \"needs_structured_review\": false, \"schema_version\": 3, \"layout_kind"
	"\": \"PROSE\", \"retrievable\": true, \"is_front_matter\": false, \"is_toc_entry"
	"\": false, \"possible_table_continuation\": false, \"unit_position\": 1, \"table"
	"_structure\": null}], \"manifest\": {\"standard_id\": \"std\", \"revision\": \"r"
	"1\", \"source_pdf_sha256\": \"932d2676c1e461ba50d559bba416fbc6af8da1f74309ae8137"
	"0c615223d0e349\", \"logical_source_filename\": \"std.pdf\", \"ingestion_timestam"
	"p\": \"2026-01-01T00:00:00+00:00\", \"extractor_version\": \"x1\", \"page_count\""
	": 2, \"canonical_unit_count\": 2, \"section_count\": 2, \"requirement_count\": 1"
	", \"recommendation_count\": 0, \"definition_count\": 0, \"table_figure_marker_co"
	"unt\": 0, \"warnings\": [], \"extraction_errors\": [], \"human_validation_status"
	"\": \"NOT_REVIEWED\", \"corpus_manifest_sha256\": \"637a6a509ee62d740356a5d05981"
	"d56aabd41e767f3db373be9da942a1cdb5dc\", \"source_origin\": \"LICENSED_STANDARD\""
	", \"raw_pdf_retained\": false, \"corpus_schema_version\": 1, \"schema_version\":"
	" 1}}";

/**
 * @brief Candidate and generation names keep 16 characters of the fingerprint.
 */

static void test_names(void)
{
	const struct sp_strv *modes = standard_store_retrieval_modes();

	SP_EXPECT_STR(standard_store_candidate_id_for("0123456789abcdef0123"),
		      "cand-0123456789abcdef");
	SP_EXPECT_STR(standard_store_generation_id_for("fedcba9876543210ff"),
		      "gen-fedcba9876543210");
	SP_EXPECT_STR(sp_join(", ", modes), "lexical, vector, hybrid");
}

/**
 * @brief The hash of a file below a revision directory.
 *
 * @param revision  The revision directory.
 * @param name      Path of the file inside it.
 * @return The hex digest; NULL when the file cannot be read.
 */

static char *file_hash(const char *revision, const char *name)
{
	struct sp_bytes *data = sp_fs_read_bytes(sp_path_join(revision, name, NULL));

	return data ? sp_sha256_hex_bytes(data->data, data->len) : NULL;
}

/**
 * @brief An ingestion writes the same bytes as the reference, and reads back.
 */

static void test_round_trip(void)
{
	static const char content[] = "%PDF-1.4 fake";
	struct sp_bytes pdf = { (const uint8_t *)content, sizeof(content) - 1 };
	sp_val *fixture = sp_json_loads(FIXTURE), *item, *settings, *results;
	struct sp_vec *units = sp_vec_new(), *listed;
	struct standard_ingestion_manifest *manifest;
	struct standard_store *store;
	char *root = sp_fs_mkdtemp("standard-store-", NULL, NULL), *revision;

	store = standard_store_new(root);
	SP_EXPECT(store != NULL);

	SPV_LIST_FOREACH(spv_get(fixture, "units"), item)
		sp_vec_insert(units, 0, standard_document_unit_from_val(item));

	manifest = standard_ingestion_manifest_from_val(spv_get(fixture, "manifest"));
	SP_EXPECT(manifest != NULL);
	SP_EXPECT_STR(standard_store_corpus_fingerprint(units), "637a6a509ee62d740356a5d05981d56aabd41e767f3db373be9da942a1cdb5dc");

	SP_EXPECT(standard_store_save_ingestion(store, manifest, units, &pdf, NULL, NULL) != NULL);
	SP_EXPECT(standard_store_verify_corpus(store, "std", "r1", true) != NULL);
	SP_EXPECT(!sp_err());
	sp_err_clear();

	revision = sp_path_join(root, "std", "r1", NULL);
	SP_EXPECT_STR(file_hash(revision, "manifest.json"), "434f394008c576f47279b13665ff85c2d75b7241f38022cf2a804858c3c5e409");
	SP_EXPECT_STR(file_hash(revision, "source/metadata.json"), "e580868d76dd8642feca417892f44fe87320730a0b5ebc13c4b5aeb05521fa49");
	SP_EXPECT_STR(file_hash(revision, "corpus/std-19d2e6f2b84917cdf073a834eb33ceb4.json"), "4d9b7c0d992244bafa0ffcfe5c1211ebf80eebf47946043ccf305c654ba85954");

	listed = standard_store_list_standards(store);
	SP_EXPECT_INT(listed ? listed->len : 0, 1);
	SP_EXPECT_STR(standard_store_index_state(store, "std", "r1"), "REBUILD_REQUIRED");

	SP_EXPECT_INT(standard_store_save_retrieval_settings(store, "std", "r1", "hybrid", 2), 0);
	settings = standard_store_load_retrieval_settings(store, "std", "r1");
	SP_EXPECT_STR(sp_json_dumps(settings), "{\"mode\": \"hybrid\", \"evidence_completion\": 2}");

	SP_EXPECT(!standard_store_revision_dir(store, "std", "../x", false));
	SP_EXPECT_STR(sp_err_msg(), "invalid revision");
	sp_err_clear();

	SP_EXPECT_INT(standard_store_save_retrieval_settings(store, "std", "r1", "fuzzy", 2), -1);
	SP_EXPECT_STR(sp_err_msg(), "retrieval mode must be one of lexical, vector, hybrid");
	sp_err_clear();

	SP_EXPECT(!standard_store_resolve_source(store, "std", "r1",
						 "std-00000000000000000000000000000000"));
	SP_EXPECT(sp_err_is(&KeyError));
	SP_EXPECT_STR(sp_err_msg(), "'std-00000000000000000000000000000000'");
	sp_err_clear();

	results = standard_store_verify_everything(store, "std", "r1");
	SP_EXPECT_STR(sp_json_dumps(results), "{\"corpus\": \"ok\", \"lexical\": \"absent\", "
		      "\"vector\": \"absent\", \"crossrefs\": \"absent\"}");
	sp_err_clear();

	sp_fs_rmtree(root, true);
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_names);
	SP_RUN(test_round_trip);

	return sp_test_report();
}
