/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

static Args *make_parser(void)
{
	struct sp_args_parser_opt popts = {
		.description = "Curate canonical SPEARKA episodes into OpenAI-message SFT data.",
	};
	Args *parser = Args::create(&popts);

	parser->add("--source", SP_TEMP(struct sp_args_opt, {
		.required = true, .help = "Canonical TrainingStore root (contains episodes/)." }));
	parser->add("--output", SP_TEMP(struct sp_args_opt, {
		.required = true,
		.help = "Directory below which an immutable dataset ID is written." }));
	parser->add("--profile", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(export_profile_str(EXPORT_PROFILE_QWEN_AXOLOTL)),
		.choices = Args::choices("qwen_axolotl", "final_response_only",
					   "agent_tool_use", NULL) }));
	parser->add("--train-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(90), .type = &sp_args_type_int }));
	parser->add("--validation-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(5), .type = &sp_args_type_int }));
	parser->add("--test-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(5), .type = &sp_args_type_int }));
	parser->add("--max-approximate-tokens", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(32768), .type = &sp_args_type_int }));
	parser->add("--project", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "Only include an exact project/corpus name; repeatable." }));
	parser->add("--superseded-memory-id", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "Current superseded memory provenance ID; repeatable." }));
	parser->add("--allow-external-web", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "Explicitly include reviewed external-web-dependent targets." }));
	parser->add("--dry-run", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "Build and validate in memory without writing trainer files." }));
	parser->add("--report-only", SP_TEMP(struct sp_args_opt, {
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

static Strv *sorted_set(const sp_val *args, const char *dest)
{
	return (Strv::unique(Args::get_strv(args, dest)))->sorted();
}

/**
 * @brief Runs the export once the command line is parsed.
 *
 * @param args  The parsed namespace.
 * @return 0; -1 with a pending error.
 */

static int run(const sp_val *args)
{
	SftExportConfiguration *configuration = SftExportConfiguration::create();
	SftDatasetBuilder *builder;
	SftBuildResult *result;
	TrainingStore *store;
	const char *dataset_dir = NULL;
	sp_val *report;
	sp_val *summary;
	char *text;

	configuration->split->train = Args::get_int(args, "train_percent", 90);
	configuration->split->validation = Args::get_int(args, "validation_percent", 5);
	configuration->split->test = Args::get_int(args, "test_percent", 5);

	if (configuration->split->validate() < 0)
		return -1;

	configuration->profile = Args::get_str(args, "profile");
	configuration->allow_external_web = Args::get_bool(args, "allow_external_web");
	configuration->max_approximate_tokens = Args::get_int(args, "max_approximate_tokens",
								  32768);
	configuration->project_filters = sorted_set(args, "project");
	configuration->superseded_memory_ids = sorted_set(args, "superseded_memory_id");

	if (configuration->validate() < 0)
		return -1;

	store = TrainingStore::create(Args::get_str(args, "source"));

	if (!store)
		return -1;

	builder = SftDatasetBuilder::create(store, configuration, NULL, NULL);

	if (!builder)
		return -1;

	result = builder->materialize(Args::get_str(args, "output"),
						 Args::get_bool(args, "dry_run"),
						 Args::get_bool(args, "report_only"), &dataset_dir);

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
	Args *parser = make_parser();
	sp_val *args = parser->parse_argv(argc, argv);

	if (!args)
		return Args::exit_code();

	if (run(args) < 0) {
		fflush(stdout);
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}
