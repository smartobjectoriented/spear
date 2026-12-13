/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Non-interactive export command for paired and unpaired preference data.
 */

#include <client/training/preference_export.h>

#include <stdio.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <client/training/preference_dataset.h>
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
		.description = "Mine grounded preference data from canonical SPEAR episodes.",
	};
	struct sp_args *parser = sp_args_new(&popts);

	sp_args_add(parser, "--source", SP_TEMP(struct sp_args_opt, { .required = true }));
	sp_args_add(parser, "--output", SP_TEMP(struct sp_args_opt, { .required = true }));
	sp_args_add(parser, "--profile", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(preference_profile_str(PREFERENCE_PROFILE_PAIRED_DPO)),
		.choices = sp_args_choices("paired_dpo", "unpaired_outcome", NULL) }));
	sp_args_add(parser, "--train-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(90), .type = &sp_args_type_int }));
	sp_args_add(parser, "--validation-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(5), .type = &sp_args_type_int }));
	sp_args_add(parser, "--test-percent", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(5), .type = &sp_args_type_int }));
	sp_args_add(parser, "--max-approximate-tokens", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(32768), .type = &sp_args_type_int }));
	sp_args_add(parser, "--project", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list() }));
	sp_args_add(parser, "--split", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.choices = sp_args_choices("train", "validation", "test", NULL) }));
	sp_args_add(parser, "--superseded-memory-id", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list() }));
	sp_args_add(parser, "--allow-external-web", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--dry-run", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--report-only", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--rebuild-index", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE }));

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
	struct preference_configuration *configuration = preference_configuration_new();
	struct preference_dataset_builder *builder;
	struct preference_build_result *result;
	struct training_store *store;
	const char *dataset_dir = NULL;
	sp_val *summary;
	char *text;
	bool dry_run = sp_args_get_bool(args, "dry_run");
	bool report_only = sp_args_get_bool(args, "report_only");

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
	configuration->split_filters = sorted_set(args, "split");
	configuration->superseded_memory_ids = sorted_set(args, "superseded_memory_id");

	if (preference_configuration_validate(configuration) < 0)
		return -1;

	store = training_store_new(sp_args_get_str(args, "source"));

	if (!store)
		return -1;

	builder = preference_dataset_builder_new(store, configuration, NULL, NULL);

	if (!builder)
		return -1;

	if (sp_args_get_bool(args, "rebuild_index") && !(dry_run || report_only) &&
	    preference_dataset_builder_rebuild_index(builder) < 0)
		return -1;

	result = preference_dataset_builder_materialize(builder, sp_args_get_str(args, "output"),
							dry_run, report_only, &dataset_dir);

	if (!result)
		return -1;

	summary = spv_dict_of("dataset_directory", dataset_dir ? spv_str(dataset_dir) : NULL,
			      NULL);
	spv_update(summary, result->report);
	text = sp_json_dumps_ex(summary, SP_JSON_SORT_KEYS, 2);

	if (!text)
		return -1;

	sp_print("%s", text);

	return 0;
}

/**
 * @brief Mines grounded preference data from the episodes of a training store.
 *
 * Takes --source and --output, and optionally --profile, --train-percent,
 * --validation-percent, --test-percent, --max-approximate-tokens, --project,
 * --split, --superseded-memory-id, --allow-external-web, --dry-run,
 * --report-only and --rebuild-index. Prints the dataset directory and the
 * quality report as indented JSON with sorted keys.
 *
 * @param argc  Argument count, program name included.
 * @param argv  Arguments.
 * @return 0 on success, 2 on a usage error, 1 when the export fails.
 */

int preference_export_main(int argc, char **argv)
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
