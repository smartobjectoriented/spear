/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Operator identity and the refusal of malformed semantic manifests. */

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

#include <client/standard/standard_semantic.h>
#include <client/standard/standard_semantic_store.h>
#include <client/standard/standard_store.h>

/**
 * @brief The identity is stripped, taken in order, and never an assistant's.
 */

static void test_operator_identity(void)
{
	sp_env_set("SPEARKA_OPERATOR", "  bob  ");

	SP_EXPECT_STR(StandardSemanticStore::operator_identity(NULL), "bob");
	SP_EXPECT_STR(StandardSemanticStore::operator_identity("  carol "), "carol");
	SP_EXPECT(!StandardSemanticStore::operator_identity("claude"));
	SP_EXPECT(sp_err_is(&StandardSemanticError));
	SP_EXPECT_STR(sp_err_msg(), "an assistant identity cannot approve a semantic promotion");
	sp_err_clear();
}

/**
 * @brief A manifest missing a field, or not a dict, is refused as the reference does.
 */

static void test_manifest(void)
{
	SP_EXPECT(!StandardSemanticManifest::from_val(spv_dict()));
	SP_EXPECT_STR(sp_err_msg(), "malformed semantic manifest: 'schema_version'");
	sp_err_clear();

	SP_EXPECT(!StandardSemanticManifest::from_val(spv_list_of(1, spv_str("a"))));
	SP_EXPECT_STR(sp_err_msg(), "malformed semantic manifest: list indices must be "
		      "integers or slices, not str");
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
	SP_RUN(test_operator_identity);
	SP_RUN(test_manifest);

	return sp_test_report();
}
