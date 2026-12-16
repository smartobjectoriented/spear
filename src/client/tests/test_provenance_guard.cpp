/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the provenance guard: references the tools never printed are cut out. */

#include <client/evidence/provenance_guard.h>
#include <common/sp_test.h>

/**
 * @brief A ledger, findings with code point spans, and the sanitised answer.
 */

static void test_guard(void)
{
	ProvenanceLedger *ledger = ProvenanceLedger::create();
	const char *answer = "Per [TT \xC2\xA7" "7.2.2-1, p.85, std-5287d23dffff]"
			     "(file:///home/user/verdin/x.pdf#page=85). Also std-5287d23d0011 and "
			     "bfd-0123abcd (see /home/user/other.pdf). Done \xC3\xA9 std-aaaa1111.";
	const char *quiet = "nothing here std-5287d23d0011";
	Strv *removed;
	sp_val *problems;
	bool fired;

	ledger->observe("hit std-5287d23d0011 at https://example.org/doc.pdf. "
				  "and /home/u/x.pdf, also C:\\docs\\a.pdf");
	SP_EXPECT_STR(sp_join(",", ledger->urls->sorted()), "https://example.org/doc.pdf.");
	SP_EXPECT_STR(sp_join(",", ledger->paths->sorted()), "/home/u/x.pdf,C:\\docs\\a.pdf");
	SP_EXPECT(ledger->knows("std-5287d23d0011"));

	SP_EXPECT_STR(sp_json_dumps_ex(provenance_guard_findings(answer, ledger), SP_JSON_COMPACT,
				       -1),
		      "[{\"kind\":\"FABRICATED_SOURCE_ID\",\"value\":\"std-5287d23dffff\",\"span\":[24,40]},"
		      "{\"kind\":\"FABRICATED_URL\",\"value\":\"file:///home/user/verdin/x.pdf#page=85\","
		      "\"span\":[42,80]},"
		      "{\"kind\":\"FABRICATED_SOURCE_ID\",\"value\":\"bfd-0123abcd\",\"span\":[109,121]},"
		      "{\"kind\":\"FABRICATED_PATH\",\"value\":\"/home/user/other.pdf\",\"span\":[127,147]},"
		      "{\"kind\":\"FABRICATED_SOURCE_ID\",\"value\":\"std-aaaa1111\",\"span\":[157,169]}]");

	SP_EXPECT_STR(provenance_guard_guard(answer, ledger, &problems, &removed, &fired),
		      "Per TT \xC2\xA7" "7.2.2-1, p.85,. Also std-5287d23d0011 and  (see). Done \xC3\xA9.");
	SP_EXPECT(fired);
	SP_EXPECT_INT(spv_len(problems), 5);
	SP_EXPECT_STR(sp_join("|", removed),
		      "/home/user/other.pdf|bfd-0123abcd|file:///home/user/verdin/x.pdf#page=85|"
		      "std-5287d23dffff|std-aaaa1111");

	SP_EXPECT(provenance_guard_guard(quiet, ledger, &problems, &removed, &fired) == quiet);
	SP_EXPECT(!fired);
	SP_EXPECT_INT(removed->len, 0);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_guard);

	return sp_test_report();
}
