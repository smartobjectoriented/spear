/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The refusals a caller is answered with. */

#include <common/sp.h>
#include <common/sp_test.h>

#include <client/standard/standard_structure_access.h>

/**
 * @brief A refusal carries its reason, its detail and, when there is one, a recovery.
 */

static void test_refusal(void)
{
	sp_val *answer;

	SP_EXPECT(!structure_access_error_new("STALE_APPROVAL", NULL, NULL));
	SP_EXPECT(sp_err_is(&StructureAccessError));
	SP_EXPECT_STR(sp_err_msg(), "STALE_APPROVAL");
	answer = structure_access_error_to_val(sp_err_payload());
	sp_err_clear();
	SP_EXPECT_STR(sp_json_dumps(answer), "{\"error\": \"STALE_APPROVAL\", \"detail\": "
		      "\"STALE_APPROVAL\"}");

	structure_access_error_new("X", "d", spv_dict_of("how", spv_str("h"), NULL));
	answer = structure_access_error_to_val(sp_err_payload());
	sp_err_clear();
	SP_EXPECT_STR(sp_json_dumps(answer), "{\"error\": \"X\", \"detail\": \"d\", "
		      "\"recovery\": {\"how\": \"h\"}}");
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_refusal);

	return sp_test_report();
}
