/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the line reference check: drifted references moved, everything else left alone. */

#include <client/evidence/line_references.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Writes a small C file in a fresh directory.
 *
 * @return The directory, which holds src/smp.c.
 */

static const char *tree(void)
{
	const char *root = sp_fs_mkdtemp("lr-", "", NULL);

	sp_fs_makedirs(sp_path_join(root, "src", NULL), 0777, true);
	sp_fs_write_text(sp_path_join(root, "src", "smp.c", NULL),
			 "int x;\n\nstatic void ipi_setup_sgi(int a)\n{\n  call_thing(a);\n}\n\n"
			 "int helper_fn(void);\nint other(void)\n{\n  return helper_fn();\n}\n");

	return root;
}

/**
 * @brief Each answer gives the corrected text the reference implementation gives.
 */

static void test_check(void)
{
	const char *root = tree();
	Strv *log = Strv::of("read_file src/smp.c", NULL);
	Vec *made;
	const struct line_references_correction *first;
	const char *same = "ipi_setup_sgi is at smp.c:3 already.";

	SP_EXPECT_STR(line_references_check("`ipi_setup_sgi` at src/smp.c:2 sets it up.", root,
					    log, &made),
		      "`ipi_setup_sgi` at src/smp.c:3 sets it up.\n\nLine references corrected "
		      "against the files: src/smp.c:2 \xE2\x86\x92 3 (ipi_setup_sgi).");
	SP_EXPECT_INT(made->len, 1);
	first = static_cast<const struct line_references_correction*>(made->items[0]);
	SP_EXPECT_STR(first->name, "src/smp.c");
	SP_EXPECT_INT(first->old_line, 2);
	SP_EXPECT_INT(first->new_line, 3);

	SP_EXPECT_STR(line_references_check("The ipi_setup_sgi() (smp.c:4) and helper_fn in :7",
					    root, log, &made),
		      "The ipi_setup_sgi() (smp.c:3) and helper_fn in :8\n\nLine references "
		      "corrected against the files: smp.c:4 \xE2\x86\x92 3 (ipi_setup_sgi), "
		      "smp.c:7 \xE2\x86\x92 8 (helper_fn).");
	SP_EXPECT_INT(made->len, 2);

	SP_EXPECT(line_references_check(same, root, log, &made) == same);
	SP_EXPECT_INT(made->len, 0);
	SP_EXPECT_STR(line_references_check("ipi_setup_sgi sees the overheat (smp.c:5)", root, log,
					    NULL),
		      "ipi_setup_sgi sees the overheat (smp.c:5)");
	SP_EXPECT_STR(line_references_check("helper_fn at src/smp.c:9-11 and `other` at :10", root,
					    log, NULL),
		      "helper_fn at src/smp.c:9-11 and `other` at :9\n\nLine references corrected "
		      "against the files: smp.c:10 \xE2\x86\x92 9 (other).");
	SP_EXPECT_STR(line_references_check("bits [47:44] ipi_setup_sgi :1", root, log, NULL),
		      "bits [47:44] ipi_setup_sgi :1");
	SP_EXPECT_STR(line_references_check("ipiSetup at smp.c:1 \xE2\x80\x94 helper_fn() at smp.c:10.",
					    root, log, NULL),
		      "ipiSetup at smp.c:1 \xE2\x80\x94 helper_fn() at smp.c:10.");
	SP_EXPECT_STR(line_references_check("`ipi_setup_sgi` at src/smp.c:2", root, NULL, NULL),
		      "`ipi_setup_sgi` at src/smp.c:2");
	sp_fs_rmtree(root, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_check);

	return sp_test_report();
}
