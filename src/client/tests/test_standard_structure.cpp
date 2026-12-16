/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the geometry pass over a layout artifact: table regions, columns,
 * provenance and bit-label runs. The expected values are the reference output
 * for the same artifact and units.
 */

#include <common/sp_test.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_structure.h>

/** A page holding a captioned table and a bit-ruler diagram. */

static const char artifact_json[] =
	"{\"artifact_version\": 1, \"layout_extractor_version\": \"poppler-tsv"
	"-v1\", \"pages\": [{\"page\": 3, \"size\": [0.0, 0.0, 600.0, 800.0], "
	"\"blocks\": [{\"block\": 0, \"bbox\": [50.0, 100.0, 80.0, 110.0], \"l"
	"ines\": [{\"line\": 0, \"bbox\": [50.0, 100.0, 80.0, 110.0], \"words\""
	": [{\"text\": \"Field\", \"bbox\": [50.0, 100.0, 80.0, 110.0]}]}]}, {"
	"\"block\": 1, \"bbox\": [200.0, 100.0, 224.0, 110.0], \"lines\": [{\""
	"line\": 0, \"bbox\": [200.0, 100.0, 224.0, 110.0], \"words\": [{\"tex"
	"t\": \"Bits\", \"bbox\": [200.0, 100.0, 224.0, 110.0]}]}]}, {\"block\""
	": 2, \"bbox\": [320.0, 100.0, 362.0, 110.0], \"lines\": [{\"line\": 0"
	", \"bbox\": [320.0, 100.0, 362.0, 110.0], \"words\": [{\"text\": \"Me"
	"aning\", \"bbox\": [320.0, 100.0, 362.0, 110.0]}]}]}, {\"block\": 3, "
	"\"bbox\": [50.0, 114.5, 80.0, 124.5], \"lines\": [{\"line\": 0, \"bbo"
	"x\": [50.0, 114.5, 80.0, 124.5], \"words\": [{\"text\": \"Speed\", \""
	"bbox\": [50.0, 114.5, 80.0, 124.5]}]}]}, {\"block\": 4, \"bbox\": [20"
	"0.0, 114.5, 212.0, 124.5], \"lines\": [{\"line\": 0, \"bbox\": [200.0"
	", 114.5, 212.0, 124.5], \"words\": [{\"text\": \"10\", \"bbox\": [200"
	".0, 114.5, 212.0, 124.5]}]}]}, {\"block\": 5, \"bbox\": [320.0, 114.5"
	", 416.0, 124.5], \"lines\": [{\"line\": 0, \"bbox\": [320.0, 114.5, 4"
	"16.0, 124.5], \"words\": [{\"text\": \"How fast it goes\", \"bbox\": "
	"[320.0, 114.5, 416.0, 124.5]}]}]}, {\"block\": 6, \"bbox\": [50.0, 12"
	"9.0, 74.0, 139.0], \"lines\": [{\"line\": 0, \"bbox\": [50.0, 129.0, "
	"74.0, 139.0], \"words\": [{\"text\": \"Mass\", \"bbox\": [50.0, 129.0"
	", 74.0, 139.0]}]}]}, {\"block\": 7, \"bbox\": [200.0, 129.0, 212.0, 1"
	"39.0], \"lines\": [{\"line\": 0, \"bbox\": [200.0, 129.0, 212.0, 139."
	"0], \"words\": [{\"text\": \"20\", \"bbox\": [200.0, 129.0, 212.0, 13"
	"9.0]}]}]}, {\"block\": 8, \"bbox\": [320.0, 129.0, 374.0, 139.0], \"l"
	"ines\": [{\"line\": 0, \"bbox\": [320.0, 129.0, 374.0, 139.0], \"word"
	"s\": [{\"text\": \"How heavy\", \"bbox\": [320.0, 129.0, 374.0, 139.0"
	"]}]}]}, {\"block\": 9, \"bbox\": [50.0, 143.5, 86.0, 153.5], \"lines\""
	": [{\"line\": 0, \"bbox\": [50.0, 143.5, 86.0, 153.5], \"words\": [{\""
	"text\": \"Colour\", \"bbox\": [50.0, 143.5, 86.0, 153.5]}]}]}, {\"blo"
	"ck\": 10, \"bbox\": [200.0, 143.5, 212.0, 153.5], \"lines\": [{\"line"
	"\": 0, \"bbox\": [200.0, 143.5, 212.0, 153.5], \"words\": [{\"text\":"
	" \"30\", \"bbox\": [200.0, 143.5, 212.0, 153.5]}]}]}, {\"block\": 11,"
	" \"bbox\": [320.0, 143.5, 350.0, 153.5], \"lines\": [{\"line\": 0, \""
	"bbox\": [320.0, 143.5, 350.0, 153.5], \"words\": [{\"text\": \"Paint\""
	", \"bbox\": [320.0, 143.5, 350.0, 153.5]}]}]}, {\"block\": 12, \"bbox"
	"\": [50.0, 400.0, 58.0, 410.0], \"lines\": [{\"line\": 0, \"bbox\": ["
	"50.0, 400.0, 58.0, 410.0], \"words\": [{\"text\": \"Bit\", \"bbox\": "
	"[50.0, 400.0, 58.0, 410.0]}]}]}, {\"block\": 13, \"bbox\": [150.0, 40"
	"0.0, 158.0, 410.0], \"lines\": [{\"line\": 0, \"bbox\": [150.0, 400.0"
	", 158.0, 410.0], \"words\": [{\"text\": \"7\", \"bbox\": [150.0, 400."
	"0, 158.0, 410.0]}]}]}, {\"block\": 14, \"bbox\": [180.0, 400.0, 188.0"
	", 410.0], \"lines\": [{\"line\": 0, \"bbox\": [180.0, 400.0, 188.0, 4"
	"10.0], \"words\": [{\"text\": \"6\", \"bbox\": [180.0, 400.0, 188.0, "
	"410.0]}]}]}, {\"block\": 15, \"bbox\": [210.0, 400.0, 218.0, 410.0], "
	"\"lines\": [{\"line\": 0, \"bbox\": [210.0, 400.0, 218.0, 410.0], \"w"
	"ords\": [{\"text\": \"5\", \"bbox\": [210.0, 400.0, 218.0, 410.0]}]}]"
	"}, {\"block\": 16, \"bbox\": [240.0, 400.0, 248.0, 410.0], \"lines\":"
	" [{\"line\": 0, \"bbox\": [240.0, 400.0, 248.0, 410.0], \"words\": [{"
	"\"text\": \"4\", \"bbox\": [240.0, 400.0, 248.0, 410.0]}]}]}, {\"bloc"
	"k\": 17, \"bbox\": [270.0, 400.0, 278.0, 410.0], \"lines\": [{\"line\""
	": 0, \"bbox\": [270.0, 400.0, 278.0, 410.0], \"words\": [{\"text\": \""
	"3\", \"bbox\": [270.0, 400.0, 278.0, 410.0]}]}]}, {\"block\": 18, \"b"
	"box\": [50.0, 414.0, 80.0, 424.0], \"lines\": [{\"line\": 0, \"bbox\""
	": [50.0, 414.0, 80.0, 424.0], \"words\": [{\"text\": \"Name\", \"bbox"
	"\": [50.0, 414.0, 80.0, 424.0]}]}]}, {\"block\": 19, \"bbox\": [150.0"
	", 414.0, 215.0, 424.0], \"lines\": [{\"line\": 0, \"bbox\": [150.0, 4"
	"14.0, 215.0, 424.0], \"words\": [{\"text\": \"Flags field\", \"bbox\""
	": [150.0, 414.0, 215.0, 424.0]}]}]}, {\"block\": 20, \"bbox\": [240.0"
	", 414.0, 278.0, 424.0], \"lines\": [{\"line\": 0, \"bbox\": [240.0, 4"
	"14.0, 278.0, 424.0], \"words\": [{\"text\": \"Rest\", \"bbox\": [240."
	"0, 414.0, 278.0, 424.0]}]}]}, {\"block\": 21, \"bbox\": [50.0, 428.0,"
	" 80.0, 438.0], \"lines\": [{\"line\": 0, \"bbox\": [50.0, 428.0, 80.0"
	", 438.0], \"words\": [{\"text\": \"Value\", \"bbox\": [50.0, 428.0, 8"
	"0.0, 438.0]}]}]}, {\"block\": 22, \"bbox\": [150.0, 428.0, 158.0, 438"
	".0], \"lines\": [{\"line\": 0, \"bbox\": [150.0, 428.0, 158.0, 438.0]"
	", \"words\": [{\"text\": \"A\", \"bbox\": [150.0, 428.0, 158.0, 438.0"
	"]}]}]}, {\"block\": 23, \"bbox\": [240.0, 428.0, 248.0, 438.0], \"lin"
	"es\": [{\"line\": 0, \"bbox\": [240.0, 428.0, 248.0, 438.0], \"words\""
	": [{\"text\": \"B\", \"bbox\": [240.0, 428.0, 248.0, 438.0]}]}]}]}], "
	"\"layout_fingerprint\": \"fffffffffffffffffffffffffffffffffffffffffff"
	"fffffffffffffffffffff\"}";

/** The canonical units of that page. */

static const char units_json[] =
	"[{\"source_id\": \"std-3b30335d3e4ae8fe0c432d0d9ea8be29\", \"standard"
	"_id\": \"s\", \"revision\": \"r\", \"section\": null, \"page\": 3, \""
	"heading_path\": [], \"content_type\": \"TABLE\", \"modality\": \"NONE"
	"\", \"text\": \"Table 7 Fields\", \"source_pdf_sha256\": \"aaaaaaaaaa"
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\", \"source_co"
	"ntent_sha256\": \"4fc1ae882232227ab1c2d69cf9f9532c52fc5f622bdfe605285"
	"1dbf18cff72c0\", \"extractor_version\": \"x\", \"parent_source_id\": "
	"null, \"cross_references\": [], \"warnings\": [], \"needs_review\": f"
	"alse, \"needs_structured_review\": false, \"schema_version\": 3, \"la"
	"yout_kind\": \"PROSE\", \"retrievable\": true, \"is_front_matter\": f"
	"alse, \"is_toc_entry\": false, \"possible_table_continuation\": false"
	", \"unit_position\": 1, \"table_structure\": null}, {\"source_id\": \""
	"std-33abce44936f5db12e28e3df58645795\", \"standard_id\": \"s\", \"rev"
	"ision\": \"r\", \"section\": null, \"page\": 3, \"heading_path\": [],"
	" \"content_type\": \"UNKNOWN\", \"modality\": \"NONE\", \"text\": \"F"
	"ield Bits Meaning\", \"source_pdf_sha256\": \"aaaaaaaaaaaaaaaaaaaaaaa"
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\", \"source_content_sha256\""
	": \"efcb7e60f7d5536767e3feec6a8eedd99f89afefa14f5951c49af3641f2a3dec\""
	", \"extractor_version\": \"x\", \"parent_source_id\": null, \"cross_r"
	"eferences\": [], \"warnings\": [], \"needs_review\": false, \"needs_s"
	"tructured_review\": false, \"schema_version\": 3, \"layout_kind\": \""
	"PROSE\", \"retrievable\": true, \"is_front_matter\": false, \"is_toc_"
	"entry\": false, \"possible_table_continuation\": false, \"unit_positi"
	"on\": 2, \"table_structure\": null}, {\"source_id\": \"std-2653675273"
	"c01f866e109a3afff85a1d\", \"standard_id\": \"s\", \"revision\": \"r\""
	", \"section\": null, \"page\": 3, \"heading_path\": [], \"content_typ"
	"e\": \"UNKNOWN\", \"modality\": \"NONE\", \"text\": \"Speed 10 How fa"
	"st it goes\", \"source_pdf_sha256\": \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\", \"source_content_sha256\": \"68"
	"e1210af8a98699bf9edc548dad39af91505c639adfe5f37e76f62da3677833\", \"e"
	"xtractor_version\": \"x\", \"parent_source_id\": null, \"cross_refere"
	"nces\": [], \"warnings\": [], \"needs_review\": false, \"needs_struct"
	"ured_review\": false, \"schema_version\": 3, \"layout_kind\": \"PROSE"
	"\", \"retrievable\": true, \"is_front_matter\": false, \"is_toc_entry"
	"\": false, \"possible_table_continuation\": false, \"unit_position\":"
	" 3, \"table_structure\": null}, {\"source_id\": \"std-244b52d25a9ecb2"
	"94ffe0fd08642ca37\", \"standard_id\": \"s\", \"revision\": \"r\", \"s"
	"ection\": null, \"page\": 3, \"heading_path\": [], \"content_type\": "
	"\"UNKNOWN\", \"modality\": \"NONE\", \"text\": \"Mass 20 How heavy\","
	" \"source_pdf_sha256\": \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	"aaaaaaaaaaaaaaaaaaaaa\", \"source_content_sha256\": \"99f6d1db95de670"
	"55a112744069f3d4903541314512e094184ce669f98bc9369\", \"extractor_vers"
	"ion\": \"x\", \"parent_source_id\": null, \"cross_references\": [], \""
	"warnings\": [], \"needs_review\": false, \"needs_structured_review\":"
	" false, \"schema_version\": 3, \"layout_kind\": \"PROSE\", \"retrieva"
	"ble\": true, \"is_front_matter\": false, \"is_toc_entry\": false, \"p"
	"ossible_table_continuation\": false, \"unit_position\": 4, \"table_st"
	"ructure\": null}, {\"source_id\": \"std-3df1ca323e812770433cf143dc75f"
	"235\", \"standard_id\": \"s\", \"revision\": \"r\", \"section\": null"
	", \"page\": 3, \"heading_path\": [], \"content_type\": \"UNKNOWN\", \""
	"modality\": \"NONE\", \"text\": \"Flags field\", \"source_pdf_sha256\""
	": \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\""
	", \"source_content_sha256\": \"6df85e7d346ae8134d42f474e46c8546924726"
	"e6d5f1d0ff2a0a1c11b3074355\", \"extractor_version\": \"x\", \"parent_"
	"source_id\": null, \"cross_references\": [], \"warnings\": [], \"need"
	"s_review\": false, \"needs_structured_review\": false, \"schema_versi"
	"on\": 3, \"layout_kind\": \"PROSE\", \"retrievable\": true, \"is_fron"
	"t_matter\": false, \"is_toc_entry\": false, \"possible_table_continua"
	"tion\": false, \"unit_position\": 5, \"table_structure\": null}]";

/**
 * @brief Extracts, validates and fingerprints the structures of the page.
 */

static void test_extract(void)
{
	sp_val *artifact = sp_json_loads(artifact_json), *raw = sp_json_loads(units_json), *item;
	Vec *units = Vec::create();
	Set *ids = Set::create();
	StandardStructureSet *set;

	SPV_LIST_FOREACH(raw, item) {
		StandardDocumentUnit *unit = StandardDocumentUnit::from_val(item);

		SP_EXPECT(unit != NULL);
		if (!unit)
			return;

		units->push(unit);
		Set::add(ids, unit->source_id);
	}

	set = standard_structure_extract_structures(units, artifact, "s", "r",
						    "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");
	SP_EXPECT(set != NULL);
	if (!set)
		return;

	SP_EXPECT_INT(set->tables->len, 2);
	SP_EXPECT_INT(set->bitfields->len, 1);
	SP_EXPECT_INT(set->continuations->len, 0);
	SP_EXPECT_INT(standard_structure_validate_structures(set, artifact, ids), 0);
	SP_EXPECT_STR(standard_schema_sha256_json(set->to_val()),
		      "b0ad0f878058242735d69245782e21442989d90b598a0781346874d7f61fc4ca");
	SP_EXPECT_STR(standard_structure_structure_fingerprint(set),
		      "5f56bc36b5edae8ca78df499a711f24756d3b2aba06f5a9139a96c92ca3f4eda");
	SP_EXPECT_STR((const char *)standard_schema_canonical_json(
			      standard_structure_provenance_counts(set->tables)).data,
		      "{\"DIRECT_TEXT_MATCH\":8,\"ROW_INHERITED\":4,\"TABLE_REGION_INHERITED\":12,\"TOTAL\":24}");
	SP_EXPECT_STR(standard_structure_promotion_state(static_cast<const StandardTableCandidate*>(set->tables->items[0])),
		      "PROVENANCE_SUFFICIENT");
}

/**
 * @brief Runs the geometry tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_extract);

	return sp_test_report();
}
