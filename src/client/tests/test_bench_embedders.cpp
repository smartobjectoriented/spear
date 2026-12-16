/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the embedder bench's naming. The expected values are the
 * reference output on the same names.
 */

#include <common/sp_test.h>

#include <client/eval/bench_embedders.h>
#include <client/retrieval/embedding.h>

/**
 * @brief Collection tags are lower-case, dash-separated and at most 40 long.
 */

static void test_tag(void)
{
	SP_EXPECT_STR(bench_embedders_tag("BAAI/bge-m3"), "baai-bge-m3");
	SP_EXPECT_STR(bench_embedders_tag("intfloat/multilingual-e5-large"),
		      "intfloat-multilingual-e5-large");
	SP_EXPECT_STR(bench_embedders_tag("--Some/Very_Long.Model-Name-That-Goes-On-And-On--"),
		      "some-very-long-model-name-that-goes-on-a");
}

/**
 * @brief The reference embedder is the store's default, listed first.
 */

static void test_models(void)
{
	const Map *models = bench_embedders_models();

	SP_EXPECT_STR(Map::keys(models)->items[0], EMBEDDING_DEFAULT);
	SP_EXPECT(models->get("BAAI/bge-m3") != NULL);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_tag);
	SP_RUN(test_models);

	return sp_test_report();
}
