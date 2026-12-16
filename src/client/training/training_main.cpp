/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

static Strv *distinct(const sp_val *args, const char *dest)
{
	Strv *values = Args::get_strv(args, dest);

	return (Strv::unique(values ? values : Strv::create()))->sorted();
}

/**
 * @brief Builds the governance policy the command line asked for.
 *
 * @param args  Parsed namespace.
 * @return The policy; NULL with a pending error.
 * @exception ValueError when a project is both included and excluded.
 */

static TrainingDataGovernancePolicy *governance(const sp_val *args)
{
	TrainingDataGovernancePolicy *policy = TrainingDataGovernancePolicy::create();

	policy->include_projects = distinct(args, "include_project");
	policy->exclude_projects = distinct(args, "exclude_project");
	policy->permanent_holdout_groups = distinct(args, "holdout_group");

	if (policy->validate() < 0)
		return NULL;

	return policy;
}

/**
 * @brief Declares the command line.
 *
 * @return The parser.
 */

static Args *parser(void)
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
		.choices = Args::choices("qwen4_35b_a3b_sft", NULL),
	};
	Args *root = Args::create(&parser_opts);
	struct sp_args_arg *sub = Args::add_subparsers(root, &sub_opts);
	Args *item;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		item = Args::add_parser(sub, names[i], NULL);
		item->add("--source", &required);
		item->add("--include-project", &append);
		item->add("--exclude-project", &append);
		item->add("--holdout-group", &append);
		percent.dflt = spv_int(90);
		item->add("--train-percent", &percent);
		percent.dflt = spv_int(5);
		item->add("--validation-percent", &percent);
		item->add("--test-percent", &percent);

		if (i == 1) {
			item->add("--output", &required);
			item->add("--profile", &profile);
			item->add("--base-model", NULL);
			item->add("--tokenizer-path", NULL);
			item->add("--hardware-report", &store_true);
			item->add("--target-hardware-json", NULL);
			item->add("--dry-run", &store_true);
			item->add("--report-only", &store_true);
		}
	}

	item = Args::add_parser(sub, "inspect-bundle", NULL);
	item->add("bundle", NULL);
	item = Args::add_parser(sub, "validate-bundle", NULL);
	item->add("bundle", NULL);
	item->add("--source", NULL);

	return root;
}

/**
 * @brief Builds the split configuration the command line asked for.
 *
 * @param args  Parsed namespace.
 * @return The configuration; NULL with a pending error.
 * @exception ValueError when the percentages are invalid.
 */

static SplitConfiguration *split_from(const sp_val *args)
{
	SplitConfiguration *split = SplitConfiguration::create();

	split->train = Args::get_int(args, "train_percent", 90);
	split->validation = Args::get_int(args, "validation_percent", 5);
	split->test = Args::get_int(args, "test_percent", 5);

	if (split->validate() < 0)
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
	TrainingDataGovernancePolicy *policy;
	TrainingReadinessReport *report;
	SplitConfiguration *split = split_from(args);
	TrainingStore *store;

	if (!split)
		return -1;

	store = TrainingStore::create(Args::get_str(args, "source"));

	if (!store)
		return -1;

	policy = governance(args);

	if (!policy)
		return -1;

	report = (TrainingReadinessEvaluator::create(store, NULL, policy, split))->evaluate(NULL);

	if (!report)
		return -1;

	print_json(report->to_val());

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
	TrainingBundleConfiguration *configuration;
	TrainingHardwareReport *hardware = NULL;
	TrainingBundleBuilder *builder;
	SourceModelProfile *model;
	SplitConfiguration *split = split_from(args);
	TrainingStore *store;
	const char *directory = NULL;
	const char *target = Args::get_str(args, "target_hardware_json");
	char *text;
	sp_val *value;
	sp_val *summary;
	sp_val *output;

	if (!split)
		return -1;

	model = SourceModelProfile::named(Args::get_str(args, "profile"));

	if (!model)
		return -1;

	if (!sp_empty(Args::get_str(args, "base_model")))
		model->base_model = Args::get_str(args, "base_model");

	if (!sp_empty(target)) {
		text = sp_fs_read_text(target);

		if (!text)
			return -1;

		value = sp_json_loads(text);

		if (sp_err())
			return -1;

		hardware = TrainingHardwareReport::from_val(value);

		if (!hardware)
			return -1;

		hardware = hardware->classify();
	} else if (Args::get_bool(args, "hardware_report")) {
		hardware = TrainingHardwareReport::detect(Args::get_str(args, "output"));

		if (!hardware)
			return -1;

		hardware = hardware->classify();
	}

	configuration = TrainingBundleConfiguration::create();
	configuration->model = model;
	configuration->governance = governance(args);

	if (!configuration->governance)
		return -1;

	configuration->split = split;
	configuration->tokenizer_path = Args::get_str(args, "tokenizer_path");
	configuration->hardware_report = hardware;

	store = TrainingStore::create(Args::get_str(args, "source"));

	if (!store)
		return -1;

	builder = TrainingBundleBuilder::create(store, configuration, NULL);

	if (!builder)
		return -1;

	summary = builder->freeze(Args::get_str(args, "output"),
						 Args::get_bool(args, "dry_run") ||
							 Args::get_bool(args, "report_only"),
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
	char *root = sp_path_resolve(Args::get_str(args, "bundle"), false);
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
	const char *source = Args::get_str(args, "source");
	TrainingStore *store = NULL;
	sp_val *manifest;

	if (source) {
		store = TrainingStore::create(source);

		if (!store)
			return -1;
	}

	manifest = training_bundle_validate_training_bundle(Args::get_str(args, "bundle"), store);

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
	sp_val *args = parser()->parse_argv(argc, argv);
	const char *command;
	int rc;

	if (!args)
		return Args::exit_code();

	command = Args::get_str(args, "command");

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

