/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Assembles the trainer records, choosing a real losing answer where one
 * exists.
 */

#include <client/eval/abstention/assemble.h>

#include <stdio.h>

#include <client/eval/abstention/authored.h>
#include <client/eval/abstention/build.h>
#include <client/eval/abstention/pairs.h>
#include <client/eval/abstention/validate.h>
#include <client/state/state_paths.h>
#include <common/sp_fs.h>

/**
 * @brief Tells whether the model actually failed the way this item is built to elicit.
 *
 * @param item    The authored pair.
 * @param answer  The sampled answer; "" when there was none.
 * @return true when the answer shows the defect.
 */

static bool shows_the_defect(const sp_val *item, const char *answer)
{
	const Strv *tells = validate_abstention_tells();
	char *lowered;
	bool told = false;
	size_t i;

	if (!*answer)
		return false;

	lowered = sp_lower(answer);

	for (i = 0; i < tells->len; i++) {
		if (sp_contains(lowered, tells->items[i])) {
			told = true;
			break;
		}
	}

	/*
	 * The losing side of an answering item is over-abstention, which the
	 * model rarely produces on evidence it can read. For the three
	 * discipline classes, failing means never marking the gap.
	 */

	if (sp_streq(spv_str_or(spv_get(item, "class"), ""), VALIDATE_ANSWERING_CLASS))
		return told;

	return !told;
}

/**
 * @brief Builds one preference record per authored pair.
 *
 * The losing side is the sampled answer when it shows the defect the pair is
 * built to elicit, else the answer authored for that pair, else the fallback
 * of its class. Where the model kept looking, its own settled context is the
 * prompt.
 *
 * @param samples  List of sample dicts ("pair_id", "sampled_answer", "extra_rounds",
 *                 "prompt"); may be empty.
 * @return List of record dicts, in the order of the pairs; NULL with a pending error
 *         on failure.
 * @exception KeyError when a sample lacks "pair_id" or a pair's class has no fallback.
 */

sp_val *assemble_assemble(const sp_val *samples)
{
	const sp_val *pairs = pairs_pairs();
	Map *over = authored_over_abstention();
	Map *fallback = authored_fallback();
	sp_val *by_id = spv_dict();
	sp_val *tools = build_tool_view();
	sp_val *records = spv_list();
	sp_val *item;

	SPV_LIST_FOREACH(samples, item) {
		if (!spv_has(item, "pair_id"))
			return static_cast<sp_val*>(sp_raise(&KeyError, "'pair_id'"));

		spv_set(by_id, spv_to_str(spv_get(item, "pair_id")), item);
	}

	SPV_LIST_FOREACH(pairs, item) {
		const char *pair_id = spv_to_str(spv_get(item, "pair_id"));
		const char *cls = spv_to_str(spv_get(item, "class"));
		sp_val *sampled = spv_has(by_id, pair_id) ? spv_get(by_id, pair_id) : spv_dict();
		sp_val *found = spv_get(sampled, "sampled_answer");
		const char *answer = spv_truthy(found) ? spv_to_str(found) : "";
		const char *rejected, *origin;
		sp_val *prompt;

		if (shows_the_defect(item, answer)) {
			rejected = answer;
			origin = "sampled";
		} else if (over->has(pair_id)) {
			rejected = static_cast<const char*>(over->get(pair_id));
			origin = "authored";
		} else if (fallback->has(cls)) {
			rejected = static_cast<const char*>(fallback->get(cls));
			origin = "authored_fallback";
		} else {
			return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(cls)));
		}

		/*
		 * Where the model kept looking, its own settled context is the
		 * honest prompt: the decision trained is the one taken after the
		 * looking stopped paying.
		 */

		prompt = spv_get(sampled, "prompt");

		if (!spv_truthy(prompt)) {
			prompt = build_prompt_messages(item);

			if (!prompt)
				return NULL;
		}

		spv_append(records, spv_dict_of(
			"pair_id", spv_get(item, "pair_id"),
			"class", spv_get(item, "class"),
			"source", spv_str("synthetic"),
			"rejected_origin", spv_str(origin),
			"licensed_content", spv_bool(false),
			"extra_evidence_rounds", spv_has(sampled, "extra_rounds") ?
						 spv_get(sampled, "extra_rounds") : spv_int(0),
			"prompt", prompt,
			"chosen", spv_list_of(1, spv_dict_of("role", spv_str("assistant"),
							     "content", spv_get(item, "chosen"),
							     NULL)),
			"rejected", spv_list_of(1, spv_dict_of("role", spv_str("assistant"),
							       "content", spv_str(rejected), NULL)),
			"tools", tools,
			NULL));
	}

	return records;
}

/**
 * @brief Writes the records and prints how many there are of each class and origin.
 *
 * @return 0; -1 with a pending error.
 */

static int run(void)
{
	char *samples_path = sp_path_join(state_paths_state_dir(), "ft0", "synthetic_samples.json",
					  NULL);
	char *out = sp_path_join(state_paths_state_dir(), "ft0", "preference_train.jsonl", NULL);
	Buf *buf = Buf::create();
	Map *counts = Map::create();
	Strv *keys;
	sp_val *samples = spv_list();
	sp_val *records, *record;
	size_t i;

	if (sp_fs_exists(samples_path)) {
		char *text = sp_fs_read_text(samples_path);

		if (!text)
			return -1;

		samples = sp_json_loads(text);

		if (!samples)
			return -1;
	}

	records = assemble_assemble(samples);

	if (!records)
		return -1;

	SPV_LIST_FOREACH(records, record) {
		char *line = sp_json_dumps_ex(record, SP_JSON_SORT_KEYS, -1);

		if (!line)
			return -1;

		buf->add(line);
		buf->addc('\n');
	}

	if (sp_fs_makedirs(sp_path_dirname(out), 0777, true) < 0 ||
	    sp_fs_write_text(out, buf->str()) < 0)
		return -1;

	/* The key joins class and origin with a byte that sorts below both. */

	SPV_LIST_FOREACH(records, record) {
		char *key = sp_fmt("%s\x01%s", spv_to_str(spv_get(record, "class")),
				   spv_to_str(spv_get(record, "rejected_origin")));
		int64_t *count = static_cast<int64_t*>(counts->get(key));

		if (!count) {
			count = SP_NEW(int64_t);
			counts->set(key, count);
		}

		(*count)++;
	}

	keys = (Map::keys(counts))->sorted();

	for (i = 0; i < keys->len; i++) {
		char *cls, *origin;

		sp_partition(keys->items[i], "\x01", &cls, &origin);
		printf("%s %s %lld\n", sp_ljust(cls, 36, ' '), sp_ljust(origin, 18, ' '),
		       (long long)*(int64_t *)counts->get(keys->items[i]));
	}

	printf("\n%zu records -> %s\n", spv_len(records), out);

	return 0;
}

/**
 * @brief Writes preference_train.jsonl from synthetic_samples.json and prints the counts.
 *
 * @param argc  Number of arguments; none is read.
 * @param argv  Arguments.
 * @return The process exit code.
 */

int assemble_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"\n"
			"Writes preference_train.jsonl from synthetic_samples.json, both in\n"
			"ft0/ under the state directory, and prints the counts."))
		return 0;

	if (run() < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

