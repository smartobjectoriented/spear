/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Five trajectory rows shared by the training tests, and the store built
 * from them. The expected values of the tests were taken from the reference
 * implementation on exactly these rows.
 */

#ifndef TRAINING_FIXTURE_H
#define TRAINING_FIXTURE_H

#include <common/sp.h>
#include <common/sp_fs.h>
#include <client/training/training_store.h>
#include <client/training/trajectory_episodes.h>

/* Two answers to one question, a leaked key, a corrected answer, an unrated row. */

static const char training_fixture_rows[] =
	"[{\"task_id\":\"t-alpha\",\"question\":\"How do I build the project?\",\"answer\""
	":\"Run make in the root.\",\"verdict\":\"pass\",\"project\":\"demo\",\"steps\":["
	"{\"tool\":\"read_file\",\"action_id\":\"a1\",\"arguments\":{\"path\":\"Makefile\""
	"},\"result\":\"all:\\n\\tcc main.c\",\"status\":\"ok\"}],\"timestamp\":\"2026-01"
	"-01T00:00:00+00:00\",\"source\":\"chat\"},{\"task_id\":\"t-alpha\",\"question\":"
	"\"How do I build the project?\",\"answer\":\"Use cmake.\",\"verdict\":\"fail\",\""
	"project\":\"demo\",\"steps\":[{\"tool\":\"read_file\",\"action_id\":\"a1\",\"arg"
	"uments\":{\"path\":\"Makefile\"},\"result\":\"all:\\n\\tcc main.c\",\"status\":\""
	"ok\"}],\"timestamp\":\"2026-01-02T00:00:00+00:00\",\"source\":\"chat\"},{\"task_"
	"id\":\"t/beta?\",\"question\":\"My key is sk-abcdefghijklmnopqrstuv, why does au"
	"th fail?\",\"answer\":\"Rotate the key sk-abcdefghijklmnopqrstuv now.\",\"verdic"
	"t\":\"pass\",\"project\":\"demo\",\"timestamp\":\"2026-01-03T00:00:00+00:00\"},{"
	"\"task_id\":\"t-gamma\",\"question\":\"Explain the parser.\",\"answer\":\"It is "
	"recursive descent.\",\"verdict\":\"pass\",\"project\":\"demo\",\"timestamp\":\"2"
	"026-01-04T00:00:00+00:00\",\"steps\":[{\"tool\":\"search_code\",\"action_id\":\""
	"g1\",\"arguments\":{\"query\":\"parse\"},\"result\":\"src/parse.c:10\",\"status\""
	":\"ok\"},{\"tool\":\"read_file\",\"action_id\":\"g2\",\"arguments\":{\"path\":\""
	"src/parse.c\"},\"result\":\"int parse(void) { return expr(); }\",\"status\":\"ok"
	"\"}]},{\"task_id\":\"t-delta\",\"question\":\"What is ünïcode?\",\"answer\":\"Te"
	"xt — with accents é.\",\"verdict\":\"unrated\",\"project\":\"other\",\"timestamp"
	"\":\"2026-01-05T00:00:00+00:00\"}]";

/**
 * @brief Converts the fixture rows into episodes.
 *
 * @return struct training_episode *, in row order; NULL with a pending error.
 */

static inline struct sp_vec *training_fixture_episodes(void)
{
	sp_val *rows = sp_json_loads(training_fixture_rows);
	struct sp_vec *episodes = sp_vec_new();
	size_t i;

	for (i = 0; i < spv_len(rows); i++) {
		struct trajectory_episodes_episode_from_row_opts opts = { .index = (int64_t)i };
		struct training_episode *episode =
			trajectory_episodes_episode_from_row(spv_at(rows, i), &opts);

		if (!episode)
			return NULL;

		sp_vec_push(episodes, episode);
	}

	return episodes;
}

/**
 * @brief Builds a fresh store holding the fixture episodes and operator feedback.
 *
 * The first answer is approved, the second rejected and the fourth corrected.
 *
 * @param root  Directory of the store, removed first.
 * @return The store; NULL with a pending error.
 */

static inline struct training_store *training_fixture_store(const char *root)
{
	struct sp_vec *episodes = training_fixture_episodes();
	struct training_store *store;
	const struct training_episode *const *items;
	size_t i;

	if (!episodes)
		return NULL;

	sp_fs_rmtree(root, true);
	store = training_store_new(root);

	if (!store)
		return NULL;

	for (i = 0; i < episodes->len; i++) {
		if (!training_store_save_episode(store, static_cast<const struct training_episode*>(episodes->items[i])))
			return NULL;
	}

	items = (const struct training_episode *const *)episodes->items;

	if (training_store_record_verdict(store, items[0]->episode_id, "good") < 0 ||
	    training_store_record_verdict(store, items[1]->episode_id, "bad") < 0 ||
	    training_store_record_correction(store, items[3]->episode_id,
					     "It is a hand-written recursive descent parser.") < 0)
		return NULL;

	return store;
}

#endif
