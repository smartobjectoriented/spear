/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Non-interactive command line entry point for SFT exports.
 */

#include <client/training/training_export.h>

#include <stdio.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <client/training/sft_dataset.h>
#include <client/training/training_splits.h>
#include <client/training/training_store.h>

/**
 * @brief Declares the command line.
 *
 * @return The parser.
 */

static struct sp_args *make_parser(void)
{
	struct sp_args_parser_opt popts = {
		.description = "Curate canonical SPEAR episodes into OpenAI-message SFT data.",
	};
	struct sp_args *parser = sp_args_new(&popts);

	sp_args_add(parser, "--source", SP_TEMP(struct sp_args_opt, {
		.required = true, .help = "Canonical TrainingStore root (contains episodes/)." }));
	sp_args_add(parser, "--output", SP_TEMP(struct sp_args_opt, {
		.required = true,
		.help = "Directory below which an immutable dataset ID is written." }));
	sp_args_add(parser, "--profile", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(export_profile_str(EXPORT_PROFILE_QWEN_AXOLOTL)),
		.choices = sp_args_choices("qwen_axolotl", "final_response_only",
					   "agent_tool_use", NULL) }));
	sp_args_add(parser, "--train-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(90), .type = &sp_args_type_int }));
	sp_args_add(parser, "--validation-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(5), .type = &sp_args_type_int }));
	sp_args_add(parser, "--test-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(5), .type = &sp_args_type_int }));
	sp_args_add(parser, "--max-approximate-tokens", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(32768), .type = &sp_args_type_int }));
	sp_args_add(parser, "--project", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "Only include an exact project/corpus name; repeatable." }));
	sp_args_add(parser, "--superseded-memory-id", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "Current superseded memory provenance ID; repeatable." }));
	sp_args_add(parser, "--allow-external-web", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "Explicitly include reviewed external-web-dependent targets." }));
	sp_args_add(parser, "--dry-run", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "Build and validate in memory without writing trainer files." }));
	sp_args_add(parser, "--report-only", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "Print aggregate quality data without writing any files." }));

	return parser;
}

/**
 * @brief Gives the distinct values of a repeatable option, sorted.
 *
 * @param args  The parsed namespace.
 * @param dest  The option's dest.
 * @return The sorted distinct strings.
 */

static struct sp_strv *sorted_set(const sp_val *args, const char *dest)
{
	return sp_strv_sorted(sp_strv_unique(sp_args_get_strv(args, dest)));
}

/**
 * @brief Runs the export once the command line is parsed.
 *
 * @param args  The parsed namespace.
 * @return 0; -1 with a pending error.
 */

static int run(const sp_val *args)
{
	struct sft_export_configuration *configuration = sft_export_configuration_new();
	struct sft_dataset_builder *builder;
	struct sft_build_result *result;
	struct training_store *store;
	const char *dataset_dir = NULL;
	sp_val *report;
	sp_val *summary;
	char *text;

	configuration->split->train = sp_args_get_int(args, "train_percent", 90);
	configuration->split->validation = sp_args_get_int(args, "validation_percent", 5);
	configuration->split->test = sp_args_get_int(args, "test_percent", 5);

	if (split_configuration_validate(configuration->split) < 0)
		return -1;

	configuration->profile = sp_args_get_str(args, "profile");
	configuration->allow_external_web = sp_args_get_bool(args, "allow_external_web");
	configuration->max_approximate_tokens = sp_args_get_int(args, "max_approximate_tokens",
								  32768);
	configuration->project_filters = sorted_set(args, "project");
	configuration->superseded_memory_ids = sorted_set(args, "superseded_memory_id");

	if (sft_export_configuration_validate(configuration) < 0)
		return -1;

	store = training_store_new(sp_args_get_str(args, "source"));

	if (!store)
		return -1;

	builder = sft_dataset_builder_new(store, configuration, NULL, NULL);

	if (!builder)
		return -1;

	result = sft_dataset_builder_materialize(builder, sp_args_get_str(args, "output"),
						 sp_args_get_bool(args, "dry_run"),
						 sp_args_get_bool(args, "report_only"), &dataset_dir);

	if (!result)
		return -1;

	report = result->report;
	summary = spv_dict_of(
		"dataset_directory", dataset_dir ? spv_str(dataset_dir) : NULL,
		"episodes", spv_get(report, "episodes"),
		"turn_candidates", spv_get(report, "turn_candidates"),
		"selected_sample_types", spv_get(report, "selected_sample_types"),
		"review_status", spv_get(report, "review_status"),
		"exclusion_reasons", spv_get(report, "exclusion_reasons"),
		"split_sizes", spv_get(spv_get(report, "distribution"), "split_sizes"),
		"small_sample_warning", spv_get(report, "small_sample_warning"),
		NULL);
	text = sp_json_dumps_ex(summary, SP_JSON_SORT_KEYS, 2);

	if (!text)
		return -1;

	sp_print("%s", text);

	return 0;
}

/**
 * @brief Curates the episodes of a training store into OpenAI-message SFT data.
 *
 * Takes --source and --output, and optionally --profile, --train-percent,
 * --validation-percent, --test-percent, --max-approximate-tokens, --project,
 * --superseded-memory-id, --allow-external-web, --dry-run and --report-only.
 * Prints a summary of the build as indented JSON with sorted keys.
 *
 * @param argc  Argument count, program name included.
 * @param argv  Arguments.
 * @return 0 on success, 2 on a usage error, 1 when the export fails.
 */

int training_export_main(int argc, char **argv)
{
	struct sp_args *parser = make_parser();
	sp_val *args = sp_args_parse_argv(parser, argc, argv);

	if (!args)
		return sp_args_exit_code();

	if (run(args) < 0) {
		fflush(stdout);
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}
