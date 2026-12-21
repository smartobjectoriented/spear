/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the knowledge exposure bench. The expected values are the
 * reference output on the same records.
 */

#include <stdlib.h>
#include <unistd.h>

#include <common/sp_test.h>

#include <client/eval/knowledge/knowledge_bench.h>
#include <common/sp_fs.h>

/**
 * @brief The first records are the facts, the rest numbered modules.
 */

static void test_records(void)
{
	KnowledgeStore *store = KnowledgeStore::create(":memory:", NULL, false, NULL, NULL);
	Vec *listed = KnowledgeBench::records(store, "bench", 12);
	const Record *last = static_cast<const Record*>(listed->items[11]);

	SP_EXPECT_INT((int64_t)listed->len, 12);
	SP_EXPECT_STR(((const Record *)listed->items[0])->subject, "thermal driver");
	SP_EXPECT_STR(last->subject, "module m011");
	SP_EXPECT_STR(last->statement,
		      "Module m011 is maintained by team 4 and lives in src/modules/m011/.");
	store->close();
}

/**
 * @brief Without a server, tokens are the harness's own estimate.
 */

static void test_counter(void)
{
	void *ctx;
	knowledge_bench_count_fn count = KnowledgeBench::counter(NULL, &ctx);

	SP_EXPECT_INT(count(ctx, "abcdefghi"), workspace_knowledge_estimate("abcdefghi"));
}

static char *temporary;

/**
 * @brief The latency bench removes the directories it works in; the
 *        reference left five behind on every run.
 */

static void test_latency(void)
{
	SP_EXPECT_INT(KnowledgeBench::latency_bench(), 0);
	SP_EXPECT_INT((int64_t)sp_fs_listdir(temporary)->len, 0);
}

/**
 * @brief Runs every test, with temporary files in a directory of their own.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	char pattern[] = "/tmp/spearka-knowledge-XXXXXX";

	temporary = mkdtemp(pattern);
	setenv("TMPDIR", temporary, 1);
	sp_init();
	SP_RUN(test_records);
	SP_RUN(test_counter);
	SP_RUN(test_latency);
	rmdir(temporary);

	return sp_test_report();
}
