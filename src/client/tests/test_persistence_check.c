/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the check that a patch series reproduces an attached tree. */

#include <client/harness/safeguards/persistence_check.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

static const char *top;
static const char *pin;

/**
 * @brief Writes a file of the fixture, its directories first.
 *
 * @param rel   Path under the fixture.
 * @param text  Content.
 */

static void put(const char *rel, const char *text)
{
	const char *path = sp_path_join(top, rel, NULL);

	sp_fs_makedirs(sp_path_dirname(path), 0777, true);
	sp_fs_write_text(path, text);
}

/**
 * @brief Builds a pristine copy, a series and the tree the series makes of it.
 */

static void fixture(void)
{
	struct sp_copytree_opts links = { .symlinks = true };

	top = sp_path_realpath(sp_fs_mkdtemp("test-persistence-check-", NULL, NULL));
	put("pkg.pristine/a.txt", "one\n");
	put("pkg.pristine/sub/b.txt", "two\n");
	sp_fs_symlink("a.txt", sp_path_join(top, "pkg.pristine/link", NULL));
	put("pkg.pristine/.git/HEAD", "x");
	put("pkg.pristine/patches/x", "y");
	put("patches/0001.patch", "--- a/a.txt\n+++ b/a.txt\n@@ -1 +1 @@\n-one\n+uno\n");
	put("patches/0002.patch", "--- a/a.txt\n+++ b/a.txt\n@@ -1 +1 @@\n-zzz\n+uno\n");
	sp_fs_copytree(sp_path_join(top, "pkg.pristine", NULL), sp_path_join(top, "pkg", NULL),
		       &links);
	put("pkg/a.txt", "uno\n");
	put("proj/build/meta/classes/patch.bbclass",
	    "python do_x() {\n    exclude_patterns = [\n        # objects\n"
	    "        '*.o', \"*.a\",  # trailing\n        'module.lds',\n    ]\n}\n");
}

/**
 * @brief Checks the one-line summary of a result.
 */

static void test_summary(void)
{
	struct persistence_check_verification *v = persistence_check_verification_new(false, "boom");

	sp_strv_push(v->differences, "a");
	v->patches = 3;
	v->base = "0123456789abcdefXYZ";
	v->series = "s";
	v->reconstructed = "r";
	v->attached = "a";
	v->seconds = 1.25;
	SP_EXPECT_STR(persistence_check_verification_summary(v),
		      "PERSISTENCE_VERIFIED=false patches=3 differences=1 seconds=1.2 "
		      "base=0123456789abcdef series=s reconstructed=r attached=a reason=boom");
	v = persistence_check_verification_new(true, NULL);
	v->seconds = 0.05;
	SP_EXPECT_STR(persistence_check_verification_summary(v),
		      "PERSISTENCE_VERIFIED=true patches=0 differences=0 seconds=0.1 base= series= "
		      "reconstructed= attached=");
}

/**
 * @brief Checks the digests and the exclude list.
 */

static void test_digests(void)
{
	pin = persistence_check_tree_digest(sp_path_join(top, "pkg.pristine", NULL));
	SP_EXPECT_STR(pin, "ddbf7f065aec13f022fd140066c0c2737881b57bbdffce152e81b94850397b20");
	SP_EXPECT_STR(persistence_check_series_digest(sp_path_join(top, "patches", NULL),
						      sp_strv_of("0001.patch", NULL)),
		      "032757b9929f426b0e08dd147ffab678a303e4d9d9daa898e550acbb01e372e9");
	SP_EXPECT_STR(sp_join(" ", persistence_check_exclude_patterns(
					   sp_path_join(top, "proj", NULL))),
		      "*.o *.a module.lds");
	SP_EXPECT(!persistence_check_exclude_patterns(top) && sp_err_is(&OSError));
	sp_err_clear();
}

/**
 * @brief Runs the check on the fixture.
 *
 * @param listed   Patches of the series.
 * @param pinned   Digest pinned for the pristine copy.
 * @param timeout  Seconds the check may take.
 * @return The result.
 */

static struct persistence_check_verification *check(struct sp_strv *listed, const char *pinned,
						    double timeout)
{
	return persistence_check_verify(sp_path_join(top, "pkg", NULL),
					sp_path_join(top, "pkg.pristine", NULL), pinned,
					sp_strv_of("*.o", NULL), sp_path_join(top, "patches", NULL),
					listed, timeout);
}

/**
 * @brief Checks every verdict of the check.
 */

static void test_verify(void)
{
	struct sp_strv *one = sp_strv_of("0001.patch", NULL);
	struct persistence_check_verification *v;

	v = check(one, pin, 300);
	SP_EXPECT(v->verified);
	SP_EXPECT_STR(v->reason, "");
	SP_EXPECT_STR(v->base, pin);
	SP_EXPECT_STR(sp_cpslice(v->attached, 0, 8), "52f1410e");
	SP_EXPECT_STR(sp_cpslice(v->reconstructed, 0, 8), "52f1410e");

	put("pkg/x.o", "obj");
	v = check(one, pin, 300);
	SP_EXPECT(v->verified);

	put("pkg/new.c", "n");
	v = check(one, pin, 300);
	SP_EXPECT(!v->verified);
	SP_EXPECT_STR(v->reason, "the series does not reproduce the attached tree");
	SP_EXPECT_STR(sp_join("|", v->differences), "new.c: not reproduced by the series");
	SP_EXPECT_STR(sp_cpslice(v->attached, 0, 8), "f4e86178");
	sp_fs_unlink(sp_path_join(top, "pkg/new.c", NULL), false);

	v = check(one, "bad", 300);
	SP_EXPECT_STR(v->reason, "the pristine copy is not the one this session pinned");
	SP_EXPECT_STR(sp_cpslice(v->series, 0, 8), "032757b9");
	SP_EXPECT_STR(v->attached, "");

	v = check(sp_strv_of("0001.patch", "0002.patch", NULL), pin, 300);
	SP_EXPECT_STR(v->reason, "0002.patch does not apply");
	SP_EXPECT_INT(v->patches, 2);
	SP_EXPECT_STR(sp_cpslice(v->series, 0, 8), "d0cc423e");

	v = check(sp_strv_of("0003.patch", NULL), pin, 300);
	SP_EXPECT(sp_startswith(v->reason, "reconstruction failed: FileNotFoundError: "));
	SP_EXPECT_STR(v->series, "");

	v = check(one, pin, 0);
	SP_EXPECT_STR(v->reason, "reconstruction timed out");
	SP_EXPECT_STR(v->base, "");
	SP_EXPECT(!sp_err());
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	int rc;

	sp_init();
	fixture();
	SP_RUN(test_summary);
	SP_RUN(test_digests);
	SP_RUN(test_verify);
	rc = sp_test_report();
	sp_fs_rmtree(top, true);

	return rc;
}
