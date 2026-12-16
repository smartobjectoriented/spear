/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the effect boundary: what a file mutation was observed to do. */

#include <unistd.h>

#include <client/harness/safeguards/mutation_boundary.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief What a fake mutation does: write some text, then maybe fail.
 */

struct io {
	const char *path;
	const char *text;  /**< written first; NULL writes nothing */
	const char *error; /**< OSError raised after; NULL for none */
	bool unlink;       /**< remove the path instead of writing */
	const char *verdict;
};

/**
 * @brief Performs a fake write or deletion.
 *
 * @param ctx  struct io.
 * @return 0, or -1 with an OSError pending.
 */

static int run_io(void *ctx)
{
	struct io *io = static_cast<struct io*>(ctx);

	if (io->unlink)
		sp_fs_unlink(io->path, false);

	if (io->text) {
		usleep(10000);
		sp_fs_write_text(io->path, io->text);
	}

	if (io->error)
		return SP_RAISE_INT(&OSError, "%s", io->error);

	return 0;
}

/**
 * @brief Performs a fake applier run and returns its verdict.
 *
 * @param ctx  struct io.
 * @return The verdict.
 */

static const char *run_change(void *ctx)
{
	struct io *io = static_cast<struct io*>(ctx);

	run_io(ctx);

	return io->verdict;
}

/**
 * @brief Checks an outcome against the reference.
 */

#define EXPECT_OUTCOME(o, want_effect, want_observed, want_detail, want_verified)  \
	do {                                                                   \
		SP_EXPECT_STR(mutation_effect_str((o)->effect), want_effect);  \
		SP_EXPECT((o)->observed == (want_observed));                   \
		SP_EXPECT_STR((o)->detail, want_detail);                       \
		SP_EXPECT(o->verified() == (want_verified));    \
	} while (0)

static const char *top;

/**
 * @brief Checks the verdicts of writes.
 */

static void test_write(void)
{
	const char *p = sp_path_join(top, "m.txt", NULL);
	struct io io = { .path = p, .text = "hello" };
	struct sp_bytes x = { .data = (const uint8_t *)"x", .len = 1 };
	MutationOutcome *o;

	o = mutation_boundary_write_and_verify(p, "hello", run_io, &io, NULL);
	EXPECT_OUTCOME(o, "changed", true, "", true);
	o = mutation_boundary_write_and_verify(p, "hello", run_io, &io, NULL);
	EXPECT_OUTCOME(o, "noop", false,
		       "the file already held exactly this content; nothing was observed to change",
		       true);
	io.text = "hel";
	o = mutation_boundary_write_and_verify(p, "hello!", run_io, &io, NULL);
	EXPECT_OUTCOME(o, "unverified", true, "the file holds 3 byte(s) where 6 were written",
		       false);
	io.text = NULL;
	io.error = "disk full";
	o = mutation_boundary_write_and_verify(p, "zz", run_io, &io, NULL);
	EXPECT_OUTCOME(o, "failed", false, "disk full", false);
	io.text = "x";
	io.error = "";
	o = mutation_boundary_write_and_verify(p, "zz", run_io, &io, NULL);
	EXPECT_OUTCOME(o, "partial", true, "OSError -- and the file was observed to change anyway",
		       false);
	io.text = NULL;
	io.error = NULL;
	o = mutation_boundary_write_and_verify(p, NULL, run_io, &io, NULL);
	EXPECT_OUTCOME(o, "noop", false, "the file content did not change", true);
	o = mutation_boundary_write_and_verify_bytes(p, &x, run_io, &io);
	EXPECT_OUTCOME(o, "noop", false,
		       "the file already held exactly this content; nothing was observed to change",
		       true);
}

/**
 * @brief Checks the verdicts of deletions.
 */

static void test_delete(void)
{
	const char *p = sp_path_join(top, "m.txt", NULL);
	const char *tree = sp_path_join(top, "tree", NULL);
	struct io io = { .path = p, .unlink = true };
	struct io busy = { .path = tree, .error = "busy" };
	struct io nothing = { .path = tree };
	MutationOutcome *o;

	o = mutation_boundary_delete_and_verify(p, run_io, &io, false);
	EXPECT_OUTCOME(o, "changed", true, "", true);
	o = mutation_boundary_delete_and_verify(p, run_io, &nothing, false);
	EXPECT_OUTCOME(o, "noop", false,
		       "the path was already absent; nothing was observed to change", true);
	sp_fs_makedirs(tree, 0777, true);
	sp_fs_write_text(sp_path_join(tree, "a", NULL), "a");
	o = mutation_boundary_delete_and_verify(tree, run_io, &busy, true);
	EXPECT_OUTCOME(o, "partial", true, "busy -- part of the tree may still be gone", false);
	o = mutation_boundary_delete_and_verify(tree, run_io, &busy, false);
	EXPECT_OUTCOME(o, "failed", true, "busy", false);
	o = mutation_boundary_delete_and_verify(tree, run_io, &nothing, false);
	EXPECT_OUTCOME(o, "unverified", true,
		       "the delete reported nothing, and the path is still there", false);
}

/**
 * @brief Checks the verdicts of changes another program applied.
 */

static void test_observe(void)
{
	const char *q = sp_path_join(top, "tree/a", NULL);
	struct io io = { .path = q, .verdict = "rejected" };
	MutationOutcome *o;
	enum mutation_effect effect;

	o = mutation_boundary_observe_change(q, run_change, &io);
	EXPECT_OUTCOME(o, "failed", false, "rejected", false);
	io.text = "more";
	o = mutation_boundary_observe_change(q, run_change, &io);
	EXPECT_OUTCOME(o, "partial", true, "rejected -- and the file was observed to change anyway",
		       false);
	io.text = "more and more";
	io.verdict = NULL;
	o = mutation_boundary_observe_change(q, run_change, &io);
	EXPECT_OUTCOME(o, "changed", true, "", true);
	io.text = NULL;
	o = mutation_boundary_observe_change(q, run_change, &io);
	EXPECT_OUTCOME(o, "noop", false, "the file was observed unchanged", true);

	o = MutationOutcome::create(MUTATION_EFFECT_CHANGED, "x", true, "", true);
	SP_EXPECT(!o->verified());
	SP_EXPECT(mutation_effect_parse("partial", &effect) && effect == MUTATION_EFFECT_PARTIAL);
	SP_EXPECT(!mutation_effect_parse("PARTIAL", &effect));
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
	top = sp_path_realpath(sp_fs_mkdtemp("test-mutation-boundary-", NULL, NULL));
	SP_RUN(test_write);
	SP_RUN(test_delete);
	SP_RUN(test_observe);
	rc = sp_test_report();
	sp_fs_rmtree(top, true);

	return rc;
}
