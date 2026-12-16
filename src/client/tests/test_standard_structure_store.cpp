/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The refusal of malformed structure manifests, and their round trip. */

#include <common/sp.h>
#include <common/sp_test.h>

#include <client/standard/standard_structure.h>
#include <client/standard/standard_structure_store.h>

/**
 * @brief Malformed manifests are refused with the reference messages.
 */

static void test_from_val(void)
{
	StandardStructureManifest *manifest = StandardStructureManifest::create();
	StandardStructureManifest *back;

	SP_EXPECT(!StandardStructureManifest::from_val(NULL));
	SP_EXPECT_STR(sp_err_msg(), "malformed structure manifest: 'NoneType' object is not "
		      "subscriptable");
	sp_err_clear();

	SP_EXPECT(!StandardStructureManifest::from_val(spv_list()));
	SP_EXPECT_STR(sp_err_msg(), "malformed structure manifest: list indices must be "
		      "integers or slices, not str");
	sp_err_clear();

	SP_EXPECT(!StandardStructureManifest::from_val(spv_str("x")));
	SP_EXPECT_STR(sp_err_msg(), "malformed structure manifest: string indices must be "
		      "integers, not 'str'");
	sp_err_clear();

	SP_EXPECT(!StandardStructureManifest::from_val(spv_dict()));
	SP_EXPECT_STR(sp_err_msg(), "malformed structure manifest: 'schema_version'");
	sp_err_clear();

	manifest->schema_version = 2;
	manifest->standard_id = "std";
	manifest->table_count = 4;
	manifest->created_at = "2026-01-01T00:00:00+00:00";
	back = StandardStructureManifest::from_val(manifest->to_val());
	SP_EXPECT(back != NULL);
	SP_EXPECT_STR(back ? back->standard_id : NULL, "std");
	SP_EXPECT_INT(back ? back->table_count : 0, 4);
	SP_EXPECT(back && back->revision == NULL);
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_from_val);

	return sp_test_report();
}
