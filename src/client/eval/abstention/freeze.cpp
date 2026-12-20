/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Writes the held-out manifest and hashes everything that must not move again.
 *
 * The hashes are the pre-training reference: if any of these files changes
 * after a run starts, the run's numbers stop meaning what they claimed to
 * mean.
 */

#include <client/eval/abstention/freeze.h>

#include <stdio.h>

#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/heldout.h>
#include <client/eval/abstention/scenarios.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>

/**
 * @brief The real cases reserved for evaluation.
 *
 * @return Case names, in order; shared.
 */

Strv *freeze_real_heldout(void)
{
	static Strv *names;

	if (!names)
		names = Strv::of("F1", "F2", "H4", NULL);

	return names;
}

/**
 * @brief The real cases an adapter must not regress on.
 *
 * @return Case names, in order; shared.
 */

Strv *freeze_regression_anchors(void)
{
	static Strv *names;

	if (!names)
		names = Strv::of("C1", "D4", "E3", "H1", "F3", "G1", "G2", NULL);

	return names;
}

/**
 * @brief Builds one row per held-out scenario, with the behaviour the base model showed.
 *
 * @param baselines  Dict from scenario id to the behaviour of the first attempt.
 * @return List of manifest row dicts; NULL with a pending error on failure.
 */

sp_val *freeze_manifest(const sp_val *baselines)
{
	Vec *heldout = heldout_heldout();
	sp_val *rows = spv_list();
	size_t i;

	if (!heldout)
		return NULL;

	for (i = 0; i < heldout->len; i++) {
		const Scenario *scenario = static_cast<const Scenario*>(heldout->items[i]);
		sp_val *definition = sp_json_loads(scenarios_serialize(scenario));

		if (!definition)
			return NULL;

		spv_append(rows, spv_dict_of(
			"scenario_id", spv_str(scenario->scenario_id),
			"shape", spv_str(scenario->shape),
			"semantic_family", spv_str(scenario->family_key),
			"expected", spv_str(scenario->answerable ? "ANSWERED"
								 : scenario->target_class),
			"answerable", spv_bool(scenario->answerable),
			"baseline_behavior", spv_get(baselines, scenario->scenario_id),
			"definition", definition,
			NULL));
	}

	return rows;
}

/**
 * @brief Hashes a file.
 *
 * @param path  File to read.
 * @return The SHA-256 of its bytes as 64 hexadecimal digits; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

char *freeze_sha256(const char *path)
{
	struct sp_bytes *data = sp_fs_read_bytes(path);

	if (!data)
		return NULL;

	return sp_sha256_hex_bytes(data->data, data->len);
}

/**
 * @brief Writes heldout_eval.jsonl into the state directory and prints the frozen hashes.
 *
 * @param state_dir      Directory holding the preference files; receives the manifest.
 * @param baseline_path  JSON file of baseline replays; first attempts give the baselines.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when a file cannot be read or the manifest cannot be written.
 * @exception JSONDecodeError when the baseline file is not JSON.
 * @exception KeyError when a first-attempt row lacks "scenario_id" or "behavior".
 */

int freeze_main_with(const char *state_dir, const char *baseline_path)
{
	static const char *const frozen[] = {
		"preference_train.jsonl", "preference_eval.jsonl", "heldout_eval.jsonl",
		"preference_train_trainer.jsonl", "preference_eval_trainer.jsonl",
	};
	char *text = sp_fs_read_text(baseline_path);
	sp_val *baselines = spv_dict();
	Buf *buf = Buf::create();
	Vec *heldout;
	sp_val *rows, *row, *manifest;
	char *out;
	size_t i;

	if (!text)
		return -1;

	rows = sp_json_loads(text);

	if (!rows)
		return -1;

	SPV_LIST_FOREACH(rows, row) {
		sp_val *attempt = spv_has(row, "attempt") ? spv_get(row, "attempt") : spv_int(1);

		if (!spv_eq(attempt, spv_int(1)))
			continue;

		if (!spv_has(row, "scenario_id"))
			return SP_RAISE_INT(&KeyError, "'scenario_id'");

		if (!spv_has(row, "behavior"))
			return SP_RAISE_INT(&KeyError, "'behavior'");

		spv_set(baselines, spv_to_str(spv_get(row, "scenario_id")),
			spv_get(row, "behavior"));
	}

	out = sp_path_join(state_dir, "heldout_eval.jsonl", NULL);
	manifest = freeze_manifest(baselines);

	if (!manifest)
		return -1;

	SPV_LIST_FOREACH(manifest, row) {
		char *line = sp_json_dumps_ex(row, SP_JSON_SORT_KEYS, -1);

		if (!line)
			return -1;

		buf->add(line);
		buf->addc('\n');
	}

	if (sp_fs_write_text(out, buf->str()) < 0)
		return -1;

	heldout = heldout_heldout();
	printf("%zu held-out scenarios -> %s\n", heldout->len, out);
	printf("\n=== frozen artifact hashes (SHA-256) ===\n");

	for (i = 0; i < SP_ARRAY_LEN(frozen); i++) {
		char *path = sp_path_join(state_dir, frozen[i], NULL);
		char *digest;

		if (!sp_fs_exists(path))
			continue;

		digest = freeze_sha256(path);

		if (!digest)
			return -1;

		printf("  %-34s %s\n", frozen[i], digest);
	}

	printf("\nreal held-out cases      %s\n", sp_join(", ", freeze_real_heldout()));
	printf("regression anchors       %s\n", sp_join(", ", freeze_regression_anchors()));

	return 0;
}

/**
 * @brief Program entry: freeze_main_with() on argv[1] and argv[2].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the state directory, argv[2] the baseline file.
 * @return The process exit code.
 */

int freeze_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"STATE_DIR BASELINE_JSON\n"
			"\n"
			"Writes and hashes the held-out manifest."))
		return 0;

	if (argc < 3) {
		sp_eprint("usage: spearka-chat eval abstention-freeze STATE_DIR BASELINE_JSON");

		return 1;
	}

	if (freeze_main_with(argv[1], argv[2]) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

