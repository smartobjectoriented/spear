/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Cohesive non-interactive command line for readiness and frozen training
 * bundles: readiness, freeze, inspect-bundle and validate-bundle.
 */

#include <client/training/training_main.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <client/training/training_bundle.h>
#include <client/training/training_governance.h>
#include <client/training/training_readiness.h>
#include <client/training/training_splits.h>
#include <client/training/training_store.h>

/**
 * @brief Gives the sorted distinct values of a repeatable option.
 *
 * @param args  Parsed namespace.
 * @param dest  Option's namespace key.
 * @return The values, sorted, each once.
 */

static struct sp_strv *distinct(const sp_val *args, const char *dest)
{
	struct sp_strv *values = sp_args_get_strv(args, dest);

	return sp_strv_sorted(sp_strv_unique(values ? values : sp_strv_new()));
}

/**
 * @brief Builds the governance policy the command line asked for.
 *
 * @param args  Parsed namespace.
 * @return The policy; NULL with a pending error.
 * @exception ValueError when a project is both included and excluded.
 */

static struct training_data_governance_policy *governance(const sp_val *args)
{
	struct training_data_governance_policy *policy = training_data_governance_policy_new();

	policy->include_projects = distinct(args, "include_project");
	policy->exclude_projects = distinct(args, "exclude_project");
	policy->permanent_holdout_groups = distinct(args, "holdout_group");

	if (training_data_governance_policy_validate(policy) < 0)
		return NULL;

	return policy;
}

/**
 * @brief Declares the command line.
 *
 * @return The parser.
 */

static struct sp_args *parser(void)
{
	static const char *const names[] = { "readiness", "freeze" };
	struct sp_args_parser_opt parser_opts = {
		.prog = "spear-training",
		.description = "Inspect readiness and freeze governed SPEAR training bundles.",
	};
	struct sp_args_sub_opt sub_opts = { .dest = "command", .required = true };
	struct sp_args_opt required = { .required = true };
	struct sp_args_opt append = { .action = SP_ARGS_APPEND, .dflt = spv_list() };
	struct sp_args_opt store_true = { .action = SP_ARGS_STORE_TRUE };
	struct sp_args_opt percent = { .type = &sp_args_type_int };
	struct sp_args_opt profile = {
		.dflt = spv_str("qwen4_35b_a3b_sft"),
		.choices = sp_args_choices("qwen4_35b_a3b_sft", NULL),
	};
	struct sp_args *root = sp_args_new(&parser_opts);
	struct sp_args_arg *sub = sp_args_add_subparsers(root, &sub_opts);
	struct sp_args *item;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		item = sp_args_add_parser(sub, names[i], NULL);
		sp_args_add(item, "--source", &required);
		sp_args_add(item, "--include-project", &append);
		sp_args_add(item, "--exclude-project", &append);
		sp_args_add(item, "--holdout-group", &append);
		percent.dflt = spv_int(90);
		sp_args_add(item, "--train-percent", &percent);
		percent.dflt = spv_int(5);
		sp_args_add(item, "--validation-percent", &percent);
		sp_args_add(item, "--test-percent", &percent);

		if (i == 1) {
			sp_args_add(item, "--output", &required);
			sp_args_add(item, "--profile", &profile);
			sp_args_add(item, "--base-model", NULL);
			sp_args_add(item, "--tokenizer-path", NULL);
			sp_args_add(item, "--hardware-report", &store_true);
			sp_args_add(item, "--target-hardware-json", NULL);
			sp_args_add(item, "--dry-run", &store_true);
			sp_args_add(item, "--report-only", &store_true);
		}
	}

	item = sp_args_add_parser(sub, "inspect-bundle", NULL);
	sp_args_add(item, "bundle", NULL);
	item = sp_args_add_parser(sub, "validate-bundle", NULL);
	sp_args_add(item, "bundle", NULL);
	sp_args_add(item, "--source", NULL);

	return root;
}

/**
 * @brief Builds the split configuration the command line asked for.
 *
 * @param args  Parsed namespace.
 * @return The configuration; NULL with a pending error.
 * @exception ValueError when the percentages are invalid.
 */

static struct split_configuration *split_from(const sp_val *args)
{
	struct split_configuration *split = split_configuration_new();

	split->train = sp_args_get_int(args, "train_percent", 90);
	split->validation = sp_args_get_int(args, "validation_percent", 5);
	split->test = sp_args_get_int(args, "test_percent", 5);

	if (split_configuration_validate(split) < 0)
		return NULL;

	return split;
}

/**
 * @brief Prints a value as indented JSON with sorted keys.
 *
 * @param value  Value to print.
 */

static void print_json(const sp_val *value)
{
	printf("%s\n", sp_json_dumps_ex(value, SP_JSON_SORT_KEYS, 2));
}

/**
 * @brief Runs the readiness command.
 *
 * @param args  Parsed namespace.
 * @return 0; -1 with a pending error.
 */

static int run_readiness(const sp_val *args)
{
	struct training_data_governance_policy *policy;
	struct training_readiness_report *report;
	struct split_configuration *split = split_from(args);
	struct training_store *store;

	if (!split)
		return -1;

	store = training_store_new(sp_args_get_str(args, "source"));

	if (!store)
		return -1;

	policy = governance(args);

	if (!policy)
		return -1;

	report = training_readiness_evaluator_evaluate(
		training_readiness_evaluator_new(store, NULL, policy, split), NULL);

	if (!report)
		return -1;

	print_json(training_readiness_report_to_val(report));

	return 0;
}

/**
 * @brief Runs the freeze command.
 *
 * @param args  Parsed namespace.
 * @return 0; -1 with a pending error.
 */

static int run_freeze(const sp_val *args)
{
	struct training_bundle_configuration *configuration;
	struct training_hardware_report *hardware = NULL;
	struct training_bundle_builder *builder;
	struct source_model_profile *model;
	struct split_configuration *split = split_from(args);
	struct training_store *store;
	const char *directory = NULL;
	const char *target = sp_args_get_str(args, "target_hardware_json");
	char *text;
	sp_val *value;
	sp_val *summary;
	sp_val *output;

	if (!split)
		return -1;

	model = source_model_profile_named(sp_args_get_str(args, "profile"));

	if (!model)
		return -1;

	if (!sp_empty(sp_args_get_str(args, "base_model")))
		model->base_model = sp_args_get_str(args, "base_model");

	if (!sp_empty(target)) {
		text = sp_fs_read_text(target);

		if (!text)
			return -1;

		value = sp_json_loads(text);

		if (sp_err())
			return -1;

		hardware = training_hardware_report_from_val(value);

		if (!hardware)
			return -1;

		hardware = training_hardware_report_classify(hardware);
	} else if (sp_args_get_bool(args, "hardware_report")) {
		hardware = training_hardware_report_detect(sp_args_get_str(args, "output"));

		if (!hardware)
			return -1;

		hardware = training_hardware_report_classify(hardware);
	}

	configuration = training_bundle_configuration_new();
	configuration->model = model;
	configuration->governance = governance(args);

	if (!configuration->governance)
		return -1;

	configuration->split = split;
	configuration->tokenizer_path = sp_args_get_str(args, "tokenizer_path");
	configuration->hardware_report = hardware;

	store = training_store_new(sp_args_get_str(args, "source"));

	if (!store)
		return -1;

	builder = training_bundle_builder_new(store, configuration, NULL);

	if (!builder)
		return -1;

	summary = training_bundle_builder_freeze(builder, sp_args_get_str(args, "output"),
						 sp_args_get_bool(args, "dry_run") ||
							 sp_args_get_bool(args, "report_only"),
						 &directory);

	if (!summary)
		return -1;

	output = spv_dict_of("bundle_directory", spv_str(directory), NULL);
	spv_update(output, summary);
	print_json(output);

	return 0;
}

/**
 * @brief Runs the inspect-bundle command.
 *
 * @param args  Parsed namespace.
 * @return 0; -1 with a pending error.
 */

static int run_inspect(const sp_val *args)
{
	static const char *const names[] = { "manifest.json", "readiness.json", "governance.json" };
	char *root = sp_path_resolve(sp_args_get_str(args, "bundle"), false);
	sp_val *value = spv_dict();
	sp_val *item;
	char *text;
	size_t i;

	if (!root)
		return -1;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		text = sp_fs_read_text(sp_path_div(root, names[i], NULL));

		if (!text)
			return -1;

		item = sp_json_loads(text);

		if (sp_err())
			return -1;

		spv_set(value, names[i], item);
	}

	print_json(value);

	return 0;
}

/**
 * @brief Runs the validate-bundle command.
 *
 * @param args  Parsed namespace.
 * @return 0; -1 with a pending error.
 */

static int run_validate(const sp_val *args)
{
	const char *source = sp_args_get_str(args, "source");
	struct training_store *store = NULL;
	sp_val *manifest;

	if (source) {
		store = training_store_new(source);

		if (!store)
			return -1;
	}

	manifest = training_bundle_validate_training_bundle(sp_args_get_str(args, "bundle"), store);

	if (!manifest)
		return -1;

	if (!spv_has(manifest, "bundle_id")) {
		sp_raise(&KeyError, "'bundle_id'");

		return -1;
	}

	print_json(spv_dict_of("valid", spv_bool(true),
			       "bundle_id", spv_get(manifest, "bundle_id"), NULL));

	return 0;
}

/**
 * @brief Runs one training command: readiness, freeze, inspect-bundle or validate-bundle.
 *
 * Prints the command's JSON answer on standard output.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  Arguments.
 * @return 0 on success, 2 on a usage error, 1 when the command itself fails
 *         (the error is then printed on standard error).
 */

int training_main_main(int argc, char **argv)
{
	sp_val *args = sp_args_parse_argv(parser(), argc, argv);
	const char *command;
	int rc;

	if (!args)
		return sp_args_exit_code();

	command = sp_args_get_str(args, "command");

	if (sp_streq(command, "readiness"))
		rc = run_readiness(args);
	else if (sp_streq(command, "freeze"))
		rc = run_freeze(args);
	else if (sp_streq(command, "inspect-bundle"))
		rc = run_inspect(args);
	else
		rc = run_validate(args);

	if (rc < 0) {
		/* An unexpected failure ends the program as an uncaught error would. */

		fflush(stdout);
		fprintf(stderr, "%s\n", sp_err_format());
		sp_err_clear();

		return 1;
	}

	return 0;
}

