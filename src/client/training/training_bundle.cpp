/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Immutable, reproducible training bundles; this module never runs training.
 * A bundle freezes the governed content of a training store: its datasets,
 * the trainer configurations of the stages readiness cleared, the reports
 * behind them, and a checksum list covering every file.
 */

#include <client/training/training_bundle.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_http.h>
#include <common/sp_proc.h>
#include <client/training/preference_dataset.h>
#include <client/training/sft_dataset.h>
#include <client/training/training_data.h>
#include <client/training/training_governance.h>
#include <client/training/training_readiness.h>
#include <client/training/training_splits.h>
#include <client/training/training_store.h>

SP_EXC_DEFINE(TrainingBundleError, RuntimeError);

static const char *const source_model_kind_values[] = {
	"instruct_post_trained", /* SOURCE_MODEL_KIND_INSTRUCT */
	"base_pretrained", /* SOURCE_MODEL_KIND_BASE */
};
static_assert(SOURCE_MODEL_KIND_INSTRUCT == 0 && SOURCE_MODEL_KIND_BASE == 1, "the table follows the order of its enum");

static const char *const vram_feasibility_values[] = {
	"LIKELY_FITS", /* VRAM_FEASIBILITY_LIKELY_FITS */
	"MAY_FIT", /* VRAM_FEASIBILITY_MAY_FIT */
	"LIKELY_DOES_NOT_FIT", /* VRAM_FEASIBILITY_LIKELY_DOES_NOT_FIT */
	"UNKNOWN", /* VRAM_FEASIBILITY_UNKNOWN */
};
static_assert(VRAM_FEASIBILITY_LIKELY_FITS == 0 && VRAM_FEASIBILITY_MAY_FIT == 1 &&
	      VRAM_FEASIBILITY_LIKELY_DOES_NOT_FIT == 2 && VRAM_FEASIBILITY_UNKNOWN == 3,
	      "the table follows the order of its enum");

/**
 * @brief Gives the stored text of a source model kind.
 *
 * @param kind  Kind to name.
 * @return "instruct_post_trained" or "base_pretrained".
 */

const char *source_model_kind_str(enum source_model_kind kind)
{
	return source_model_kind_values[kind];
}

/**
 * @brief Reads a source model kind from its stored text.
 *
 * @param text  Candidate value; NULL matches nothing.
 * @param kind  Receives the kind on success; may be NULL.
 * @return true when text names a kind.
 */

bool source_model_kind_parse(const char *text, enum source_model_kind *kind)
{
	size_t i;

	if (!text)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(source_model_kind_values); i++) {
		if (strcmp(text, source_model_kind_values[i]) == 0) {
			if (kind)
				*kind = (enum source_model_kind)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Gives the stored text of a feasibility verdict.
 *
 * @param feasibility  Verdict to name.
 * @return The value written in reports, e.g. "MAY_FIT".
 */

const char *vram_feasibility_str(enum vram_feasibility feasibility)
{
	return vram_feasibility_values[feasibility];
}

/**
 * @brief Reads a key that must be present, as a subscript does.
 *
 * @param value  Dict to read.
 * @param key    Key wanted.
 * @return The value under key; NULL with KeyError pending when it is absent.
 * @exception KeyError when value is not a dict holding key.
 */

static sp_val *need(const sp_val *value, const char *key)
{
	if (!spv_has(value, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_get(value, key);
}

/**
 * @brief Allocates the profile of the model production serves, unpinned.
 *
 * @return The new profile.
 */

struct source_model_profile *source_model_profile_new(void)
{
	struct source_model_profile *self = SP_NEW(struct source_model_profile);

	self->profile = "qwen4_35b_a3b_sft";
	self->base_model = "Qwen/Qwen4-35B-A3B";
	self->source_kind = source_model_kind_str(SOURCE_MODEL_KIND_INSTRUCT);

	return self;
}

/**
 * @brief Gives a profile by name.
 *
 * @param name  Profile name; only "qwen4_35b_a3b_sft" exists.
 * @return The profile; NULL with a pending error on failure.
 * @exception ValueError when the name is unknown.
 */

struct source_model_profile *source_model_profile_named(const char *name)
{
	/*
	 * The model production serves: one model, versioned, and nothing else
	 * to train. The revision is the operator's to pin; a start without one
	 * is refused.
	 */

	if (sp_streq(name, "qwen4_35b_a3b_sft"))
		return source_model_profile_new();

	return static_cast<struct source_model_profile*>(sp_raise(&ValueError, "unknown source model profile: %s", name ? name : "None"));
}

/**
 * @brief Refuses a source that cannot be fine-tuned.
 *
 * A GGUF path means training was pointed at a quantized inference build.
 *
 * @param self  Profile to check.
 * @return 0 when the profile is usable, -1 with a pending error otherwise.
 * @exception TrainingBundleError when the base model is a GGUF artifact or
 *            the source kind is unknown.
 */

int source_model_profile_validate(const struct source_model_profile *self)
{
	char *lower = sp_lower(sp_or(self->base_model, ""));

	/*
	 * A GGUF path here means someone pointed training at a quantized
	 * inference build, which cannot be fine-tuned.
	 */

	if (sp_endswith(sp_rstrip_chars(lower, "/"), ".gguf") || sp_contains(lower, ".gguf/"))
		return SP_RAISE_INT(&TrainingBundleError,
				    "GGUF is an inference artifact, not a training source");

	if (!source_model_kind_parse(self->source_kind, NULL))
		return SP_RAISE_INT(&TrainingBundleError, "unknown source model kind");

	return 0;
}

/**
 * @brief Gives a profile as a dict of its fields.
 *
 * @param self  Profile to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *source_model_profile_to_val(const struct source_model_profile *self)
{
	return spv_dict_of("profile", spv_str(self->profile),
			   "base_model", spv_str(self->base_model),
			   "source_kind", spv_str(self->source_kind),
			   "revision", spv_str(self->revision), NULL);
}

/**
 * @brief Builds a profile from the dict stored in a manifest.
 *
 * Absent fields take their default.
 *
 * @param value  Dict as written by source_model_profile_to_val().
 * @return The profile; NULL with a pending error on failure.
 * @exception TypeError when value is not a dict or names an unknown field.
 */

struct source_model_profile *source_model_profile_from_val(const sp_val *value)
{
	struct source_model_profile *self;
	const char *key;
	sp_val *item;

	if (!spv_is_dict(value))
		return static_cast<struct source_model_profile*>(sp_raise(&TypeError, "SourceModelProfile() argument after ** must be a "
				"mapping"));

	self = source_model_profile_new();

	SPV_DICT_FOREACH(value, key, item) {
		if (item && !spv_is_str(item))
			return static_cast<struct source_model_profile*>(sp_raise(&TypeError, "source model %s must be a string, not %s",
					key, spv_repr(item)));

		if (strcmp(key, "profile") == 0)
			self->profile = spv_as_str(item);
		else if (strcmp(key, "base_model") == 0)
			self->base_model = spv_as_str(item);
		else if (strcmp(key, "source_kind") == 0)
			self->source_kind = spv_as_str(item);
		else if (strcmp(key, "revision") == 0)
			self->revision = spv_as_str(item);
		else
			return static_cast<struct source_model_profile*>(sp_raise(&TypeError, "SourceModelProfile.__init__() got an "
					"unexpected keyword argument %s", sp_repr(key)));
	}

	return self;
}

/**
 * @brief Allocates a profile with the default hyper-parameters.
 *
 * @return The new profile.
 */

struct axolotl_profile *axolotl_profile_new(void)
{
	struct axolotl_profile *self = SP_NEW(struct axolotl_profile);

	self->sequence_len = 32768;
	self->micro_batch_size = 1;
	self->gradient_accumulation_steps = 16;
	self->learning_rate = 0.0001;
	self->num_epochs = 1;
	self->sample_packing = false;
	self->gradient_checkpointing = "true";
	self->lora_r = 16;
	self->lora_alpha = 32;

	return self;
}

/**
 * @brief Applies the checks a profile must pass once its fields are set.
 *
 * @param self  Profile to check.
 * @return 0 when the sizes are usable, -1 with a pending error otherwise.
 * @exception ValueError when the sequence length or the micro batch size is
 *            not positive.
 */

int axolotl_profile_validate(const struct axolotl_profile *self)
{
	if (self->sequence_len <= 0 || self->micro_batch_size <= 0)
		return SP_RAISE_INT(&ValueError, "invalid Axolotl size setting");

	return 0;
}

/**
 * @brief Gives a profile as a dict of its fields.
 *
 * @param self  Profile to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *axolotl_profile_to_val(const struct axolotl_profile *self)
{
	return spv_dict_of("sequence_len", spv_int(self->sequence_len),
			   "micro_batch_size", spv_int(self->micro_batch_size),
			   "gradient_accumulation_steps",
			   spv_int(self->gradient_accumulation_steps),
			   "learning_rate", spv_float(self->learning_rate),
			   "num_epochs", spv_int(self->num_epochs),
			   "max_steps", spv_copy(self->max_steps),
			   "sample_packing", spv_bool(self->sample_packing),
			   "gradient_checkpointing", spv_str(self->gradient_checkpointing),
			   "lora_r", spv_int(self->lora_r),
			   "lora_alpha", spv_int(self->lora_alpha), NULL);
}

/**
 * @brief Allocates a report with nothing known: empty lists, feasibility "UNKNOWN".
 *
 * @return The new report.
 */

struct training_hardware_report *training_hardware_report_new(void)
{
	struct training_hardware_report *self = SP_NEW(struct training_hardware_report);

	self->gpu_models = sp_strv_new();
	self->compute_capabilities = sp_strv_new();
	self->platform = "";
	self->source = "";
	self->vram_feasibility = vram_feasibility_str(VRAM_FEASIBILITY_UNKNOWN);
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Queries the local GPUs, best-effort.
 *
 * A row whose memory figure does not parse stops the scan, the model of that
 * row being already recorded, as the measured order dictates.
 *
 * @param models        Receives the GPU names.
 * @param memories      Receives the memory of each card, in GiB.
 * @param capabilities  Receives the compute capabilities.
 */

static void query_gpus(struct sp_strv *models, sp_val *memories, struct sp_strv *capabilities)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *result;
	struct sp_strv *lines;
	struct sp_strv *parts;
	struct sp_strv *fields;
	double memory;
	size_t i;
	size_t j;

	opts.capture_output = true;
	opts.text = true;
	opts.timeout = 2;
	opts.raise_timeout = true;
	result = sp_proc_run(sp_strv_of("nvidia-smi", "--query-gpu=name,memory.total,compute_cap",
					"--format=csv,noheader,nounits", NULL),
			     &opts);

	if (!result) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return;
	}

	if (result->returncode != 0)
		return;

	lines = sp_splitlines(result->out ? result->out : "", false);

	for (i = 0; i < lines->len; i++) {
		parts = sp_split(lines->items[i], ",");
		fields = sp_strv_new();

		for (j = 0; j < parts->len; j++)
			sp_strv_push(fields, sp_strip(parts->items[j]));

		if (fields->len < 2)
			continue;

		sp_strv_push(models, fields->items[0]);

		if (!sp_parse_float(fields->items[1], &memory))
			return;

		spv_append(memories, spv_float(memory / 1024));

		if (fields->len >= 3)
			sp_strv_push(capabilities, fields->items[2]);
	}
}

/**
 * @brief Reads the total memory of this host from /proc/meminfo, best-effort.
 *
 * @return The memory in GiB, or NULL when it cannot be read.
 */

static sp_val *system_ram(void)
{
	char *text = sp_fs_read_text("/proc/meminfo");
	struct sp_strv *lines;
	struct sp_strv *words;
	sp_val *ram = NULL;
	int64_t kib;
	size_t i;

	if (!text) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return NULL;
	}

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		if (!sp_startswith(lines->items[i], "MemTotal:"))
			continue;

		words = sp_split(lines->items[i], NULL);

		if (words->len < 2 || !sp_parse_int(words->items[1], &kib))
			return ram;

		ram = spv_float((double)kib / 1024 / 1024);
	}

	return ram;
}

/**
 * @brief Detects the hardware of this host.
 *
 * Every GPU and memory probe is best-effort: this host is not necessarily the
 * training host, and an undetectable GPU is reported as absent, not raised.
 *
 * @param path  Where the bundle will be written, to measure free disk space
 *              on its nearest existing ancestor; NULL for the current directory.
 * @return The report; NULL with a pending error on failure.
 * @exception OSError when the free space cannot be measured.
 */

struct training_hardware_report *training_hardware_report_detect(const char *path)
{
	struct training_hardware_report *report = training_hardware_report_new();
	struct sp_disk_usage usage;
	sp_val *memories = spv_list();
	sp_val *memory;
	char *disk_path;
	double total = 0;

	/*
	 * Every probe is best-effort: this host is not necessarily the training
	 * host, and an undetectable GPU is reported as absent rather than raised,
	 * so bundling still works from a laptop.
	 */

	query_gpus(report->gpu_models, memories, report->compute_capabilities);
	report->system_ram_gib = system_ram();

	/*
	 * The output root may not exist yet, so free space is measured on the
	 * nearest ancestor that does.
	 */

	disk_path = sp_path_resolve(path ? path : ".", false);

	if (!disk_path)
		return NULL;

	while (!sp_fs_exists(disk_path) && strcmp(disk_path, sp_path_parent(disk_path)) != 0)
		disk_path = sp_path_parent(disk_path);

	if (sp_fs_disk_usage(disk_path, &usage) < 0)
		return NULL;

	SPV_LIST_FOREACH(memories, memory)
		total += spv_as_float(memory, 0);

	report->cuda_available = spv_bool(report->gpu_models->len > 0);
	report->gpu_count = (int64_t)report->gpu_models->len;
	report->total_vram_gib = spv_len(memories) ? spv_float(total) : NULL;
	report->disk_available_gib = spv_float((double)usage.free / (1024.0 * 1024.0 * 1024.0));
	report->platform = sp_os_platform();
	report->source = "local_detection";

	return report;
}

/**
 * @brief Converts an optional figure the way the float constructor does.
 *
 * @param value  The figure; None stays None.
 * @param out    Receives a float value, or NULL.
 * @return 0 on success, -1 with a pending error.
 * @exception ValueError when the figure is not a number.
 */

static int optional_float(const sp_val *value, sp_val **out)
{
	double number;

	*out = NULL;

	if (!value)
		return 0;

	if (spv_is_number(value)) {
		*out = spv_float(spv_as_float(value, 0));

		return 0;
	}

	if (spv_is_str(value) && sp_parse_float(value->u.s, &number)) {
		*out = spv_float(number);

		return 0;
	}

	return SP_RAISE_INT(&ValueError, "could not convert to float: %s", spv_repr(value));
}

/**
 * @brief Converts a list field of a supplied report into text items.
 *
 * @param value  The field; NULL for an absent one.
 * @param out    Receives the items.
 * @return 0 on success, -1 with a pending error.
 * @exception TypeError when the field is not a list.
 */

static int text_items(const sp_val *value, struct sp_strv **out)
{
	sp_val *item;

	*out = sp_strv_new();

	if (!value)
		return 0;

	if (!spv_is_list(value))
		return SP_RAISE_INT(&TypeError, "%s object is not iterable", spv_repr(value));

	SPV_LIST_FOREACH(value, item)
		sp_strv_push(*out, spv_is_str(item) ? item->u.s : spv_to_str(item));

	return 0;
}

/**
 * @brief Builds a report from a dict supplied by the operator.
 *
 * @param value  Dict with the report's field names; absent fields take a default.
 * @return The report; NULL with a pending error on failure.
 * @exception ValueError when a figure is not a number.
 * @exception TypeError when a list field is not a list.
 */

struct training_hardware_report *training_hardware_report_from_val(const sp_val *value)
{
	struct training_hardware_report *report = training_hardware_report_new();
	const sp_val *count;
	int64_t gpu_count = 0;

	report->cuda_available = spv_copy(spv_get(value, "cuda_available"));

	if (text_items(spv_get(value, "gpu_models"), &report->gpu_models) < 0)
		return NULL;

	count = spv_get(value, "gpu_count");

	if (spv_has(value, "gpu_count")) {
		if (spv_is_number(count) && !spv_is_float(count))
			gpu_count = spv_as_int(count, 0);
		else if (spv_is_float(count))
			gpu_count = (int64_t)spv_as_float(count, 0);
		else if (!spv_is_str(count) || !sp_parse_int(count->u.s, &gpu_count))
			return static_cast<struct training_hardware_report*>(sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
					spv_repr(count)));
	}

	report->gpu_count = gpu_count;

	if (optional_float(spv_get(value, "total_vram_gib"), &report->total_vram_gib) < 0 ||
	    text_items(spv_get(value, "compute_capabilities"), &report->compute_capabilities) < 0 ||
	    optional_float(spv_get(value, "system_ram_gib"), &report->system_ram_gib) < 0 ||
	    optional_float(spv_get(value, "disk_available_gib"), &report->disk_available_gib) < 0)
		return NULL;

	report->platform = spv_has(value, "platform") ? spv_to_str(spv_get(value, "platform"))
						      : "unknown";
	report->source = spv_has(value, "source") ? spv_to_str(spv_get(value, "source"))
						  : "target_json";
	report->vram_feasibility = spv_has(value, "vram_feasibility")
					   ? spv_to_str(spv_get(value, "vram_feasibility"))
					   : vram_feasibility_str(VRAM_FEASIBILITY_UNKNOWN);

	if (text_items(spv_get(value, "warnings"), &report->warnings) < 0)
		return NULL;

	return report;
}

/**
 * @brief Classifies the coarse feasibility of a 4-bit QLoRA run of the source model.
 *
 * MAY_FIT means "run the load preflight", not "go".
 *
 * @param self  Report to classify; left untouched.
 * @return A copy carrying the verdict and the memory warning.
 */

struct training_hardware_report *
training_hardware_report_classify(const struct training_hardware_report *self)
{
	struct training_hardware_report *report = training_hardware_report_new();
	enum vram_feasibility value;
	double total = spv_as_float(self->total_vram_gib, 0);

	if (!self->total_vram_gib)
		value = VRAM_FEASIBILITY_UNKNOWN;
	else if (total >= 96)
		value = VRAM_FEASIBILITY_LIKELY_FITS;
	else if (total >= 48)
		value = VRAM_FEASIBILITY_MAY_FIT;
	else
		value = VRAM_FEASIBILITY_LIKELY_DOES_NOT_FIT;

	*report = *self;
	report->vram_feasibility = vram_feasibility_str(value);
	report->warnings = sp_strv_copy(self->warnings);
	sp_strv_push(report->warnings,
		     "Peak memory depends on sequence length, batch size, LoRA targets, "
		     "optimizer, checkpointing, packing, and library versions.");
	report->warnings = sp_strv_unique(report->warnings);

	return report;
}

/**
 * @brief Gives a report as a dict of its fields.
 *
 * @param self  Report to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *training_hardware_report_to_val(const struct training_hardware_report *self)
{
	return spv_dict_of("cuda_available", spv_copy(self->cuda_available),
			   "gpu_models", spv_from_strv(self->gpu_models),
			   "gpu_count", spv_int(self->gpu_count),
			   "total_vram_gib", spv_copy(self->total_vram_gib),
			   "compute_capabilities", spv_from_strv(self->compute_capabilities),
			   "system_ram_gib", spv_copy(self->system_ram_gib),
			   "disk_available_gib", spv_copy(self->disk_available_gib),
			   "platform", spv_str(self->platform),
			   "source", spv_str(self->source),
			   "vram_feasibility", spv_str(self->vram_feasibility),
			   "warnings", spv_from_strv(self->warnings), NULL);
}

/**
 * @brief Allocates an empty snapshot.
 *
 * @return The new snapshot, with empty dicts.
 */

struct frozen_dataset_snapshot *frozen_dataset_snapshot_new(void)
{
	struct frozen_dataset_snapshot *self = SP_NEW(struct frozen_dataset_snapshot);

	self->snapshot_id = "";
	self->schema_version = TRAINING_BUNDLE_BUNDLE_SCHEMA_VERSION;
	self->source_episode_checksums = spv_dict();
	self->sft_samples = spv_dict();
	self->unpaired_samples = spv_dict();
	self->paired_samples = spv_dict();
	self->split_policy = spv_dict();
	self->policy_versions = spv_dict();

	return self;
}

/**
 * @brief Gives a snapshot as the dict stored in a manifest.
 *
 * @param self  Snapshot to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *frozen_dataset_snapshot_to_val(const struct frozen_dataset_snapshot *self)
{
	return spv_dict_of("snapshot_id", spv_str(self->snapshot_id),
			   "schema_version", spv_int(self->schema_version),
			   "source_episode_checksums", spv_deepcopy(self->source_episode_checksums),
			   "sft_samples", spv_deepcopy(self->sft_samples),
			   "unpaired_samples", spv_deepcopy(self->unpaired_samples),
			   "paired_samples", spv_deepcopy(self->paired_samples),
			   "split_policy", spv_deepcopy(self->split_policy),
			   "policy_versions", spv_deepcopy(self->policy_versions), NULL);
}

/**
 * @brief Allocates a configuration made of the default profiles and policies.
 *
 * @return The new configuration.
 */

struct training_bundle_configuration *training_bundle_configuration_new(void)
{
	struct training_bundle_configuration *self = SP_NEW(struct training_bundle_configuration);

	self->model = source_model_profile_new();
	self->axolotl = axolotl_profile_new();
	self->readiness = training_readiness_policy_new();
	self->governance = training_data_governance_policy_new();
	self->split = split_configuration_new();

	return self;
}

/**
 * @brief Replaces a bundle file durably, creating its directory.
 *
 * Durable before the rename: a bundle file is either wholly there or not
 * there at all, which is what the checksum list is later able to assume.
 *
 * @param path     Destination.
 * @param content  Bytes to write.
 * @param len      Number of bytes.
 * @return 0 on success, -1 with a pending error.
 * @exception OSError from any step.
 */

static int write_file(const char *path, const char *content, size_t len)
{
	struct sp_atomic_opts opts = { 0 };

	if (sp_fs_mkdir(sp_path_parent(path), 0700, true, true) < 0)
		return -1;

	opts.prefix = sp_cat(".", sp_path_name(path), ".", NULL);
	opts.mode = 0600;

	return sp_fs_write_atomic(path, content, len, &opts);
}

/**
 * @brief Writes a text file of the bundle.
 *
 * @param root      Bundle directory being built.
 * @param relative  Path inside the bundle.
 * @param content   Text to write.
 * @return 0 on success, -1 with a pending error.
 * @exception OSError from any step.
 */

static int write_text(const char *root, const char *relative, const char *content)
{
	return write_file(sp_path_div(root, relative, NULL), content, strlen(content));
}

/**
 * @brief Writes a value as canonical JSON followed by a newline.
 *
 * @param root      Bundle directory being built.
 * @param relative  Path inside the bundle.
 * @param value     Value to write.
 * @return 0 on success, -1 with a pending error.
 * @exception OSError from any step.
 */

static int write_json(const char *root, const char *relative, const sp_val *value)
{
	return write_text(root, relative, sp_cat(sft_dataset_canonical_bytes(value), "\n", NULL));
}

/**
 * @brief Writes a scalar as a YAML value.
 *
 * @param value  None, a boolean, a number, or anything else written as quoted text.
 * @return The YAML text.
 */

static char *yaml_scalar(const sp_val *value)
{
	if (!value)
		return (char*)"null";

	if (spv_is_bool(value))
		return const_cast<char*>(value->u.b ? "true" : "false");

	if (spv_is_number(value))
		return spv_to_str(value);

	return sp_json_dumps(spv_str(spv_to_str(value)));
}

/**
 * @brief Binds a generator to a validated source model and to a profile.
 *
 * @param model    Source model.
 * @param profile  Hyper-parameters.
 * @return The generator; NULL with a pending error on failure.
 * @exception TrainingBundleError when the source model does not validate.
 */

struct axolotl_config_generator *axolotl_config_generator_new(struct source_model_profile *model,
							      struct axolotl_profile *profile)
{
	struct axolotl_config_generator *self;

	if (source_model_profile_validate(model) < 0)
		return NULL;

	self = SP_NEW(struct axolotl_config_generator);
	self->model = model;
	self->profile = profile;

	return self;
}

/**
 * @brief Gives the lines every configuration starts with.
 *
 * @param self     Generator.
 * @param dataset  Training dataset inside the bundle.
 * @param output   Output directory of the run.
 * @return The lines, ending with the dataset entry.
 */

static struct sp_strv *common_lines(const struct axolotl_config_generator *self,
				    const char *dataset, const char *output)
{
	const struct axolotl_profile *p = self->profile;
	struct sp_strv *lines = sp_strv_new();

	sp_strv_push(lines, sp_cat("base_model: ", yaml_scalar(spv_str(self->model->base_model)),
				   NULL));

	if (!sp_empty(self->model->revision))
		sp_strv_push(lines, sp_cat("revision: ",
					   yaml_scalar(spv_str(self->model->revision)), NULL));

	sp_strv_extend(lines, sp_strv_of("tokenizer_type: AutoTokenizer",
					 "trust_remote_code: false", "load_in_4bit: true",
					 "adapter: qlora", NULL));
	sp_strv_push(lines, sp_fmt("lora_r: %lld", (long long)p->lora_r));
	sp_strv_push(lines, sp_fmt("lora_alpha: %lld", (long long)p->lora_alpha));
	sp_strv_extend(lines, sp_strv_of("lora_dropout: 0.0", "lora_target_linear: false",
					 "lora_target_modules:", "  - q_proj", "  - k_proj",
					 "  - v_proj", "  - o_proj", NULL));
	sp_strv_push(lines, sp_fmt("sequence_len: %lld", (long long)p->sequence_len));
	sp_strv_push(lines, sp_fmt("micro_batch_size: %lld", (long long)p->micro_batch_size));
	sp_strv_push(lines, sp_fmt("gradient_accumulation_steps: %lld",
				   (long long)p->gradient_accumulation_steps));
	sp_strv_push(lines, sp_cat("learning_rate: ", sp_float_repr(p->learning_rate), NULL));
	sp_strv_push(lines, sp_fmt("num_epochs: %lld", (long long)p->num_epochs));

	if (p->max_steps)
		sp_strv_push(lines, sp_cat("max_steps: ", spv_to_str(p->max_steps), NULL));

	sp_strv_push(lines, sp_cat("gradient_checkpointing: ", sp_or(p->gradient_checkpointing,
								    "None"), NULL));
	sp_strv_push(lines, sp_cat("sample_packing: ", yaml_scalar(spv_bool(p->sample_packing)),
				   NULL));
	sp_strv_extend(lines, sp_strv_of("eval_sample_packing: false",
					 "optimizer: adamw_torch_4bit", "lr_scheduler: cosine",
					 "bf16: auto", "tf32: true", "val_set_size: 0", NULL));
	sp_strv_push(lines, sp_cat("output_dir: ", yaml_scalar(spv_str(output)), NULL));
	sp_strv_push(lines, "datasets:");
	sp_strv_push(lines, sp_cat("  - path: ", yaml_scalar(spv_str(dataset)), NULL));
	sp_strv_push(lines, "    ds_type: json");

	return lines;
}

/**
 * @brief Writes the supervised fine-tuning configuration.
 *
 * @param self                Generator.
 * @param include_validation  Adds the validation dataset as test dataset.
 * @return The YAML text.
 */

char *axolotl_config_generator_sft(const struct axolotl_config_generator *self,
				   bool include_validation)
{
	struct sp_strv *lines = common_lines(self, "datasets/sft/train.jsonl", "outputs/sft");

	sp_strv_extend(lines, sp_strv_of("    type: chat_template", "    field_messages: messages",
					 "    field_tools: tools",
					 "    message_field_training: train",
					 "    roles_to_train: []", "    train_on_eos: turn",
					 "chat_template: tokenizer_default", NULL));

	if (include_validation)
		sp_strv_extend(lines, sp_strv_of("test_datasets:",
						 "  - path: datasets/sft/validation.jsonl",
						 "    type: chat_template",
						 "    field_messages: messages",
						 "    field_tools: tools",
						 "    message_field_training: train",
						 "    roles_to_train: []", NULL));

	return sp_cat(sp_join("\n", lines), "\n", NULL);
}

/**
 * @brief Writes the unpaired preference (KTO) configuration.
 *
 * @param self  Generator.
 * @return The YAML text.
 */

char *axolotl_config_generator_kto(const struct axolotl_config_generator *self)
{
	struct sp_strv *lines = common_lines(self, "datasets/unpaired/train.jsonl",
					     "outputs/kto");

	sp_strv_remove(lines, "    ds_type: json");
	sp_strv_insert(lines, 0,
		       "# Requires Axolotl preprocessing validation on the training host.");
	sp_strv_extend(lines, sp_strv_of("    type:", "      field_prompt: prompt",
					 "      field_completion: completion",
					 "      field_label: label", "rl: kto", "rl_beta: 0.1",
					 "kto_desirable_weight: 1.0", "kto_undesirable_weight: 1.0",
					 "remove_unused_columns: false",
					 "chat_template: tokenizer_default", NULL));

	return sp_cat(sp_join("\n", lines), "\n", NULL);
}

/**
 * @brief Writes the paired preference (DPO) configuration.
 *
 * @param self  Generator.
 * @return The YAML text.
 */

char *axolotl_config_generator_dpo(const struct axolotl_config_generator *self)
{
	struct sp_strv *lines = common_lines(self, "datasets/paired/train.jsonl", "outputs/dpo");

	sp_strv_remove(lines, "    ds_type: json");
	sp_strv_extend(lines, sp_strv_of("    type:", "      field_prompt: prompt",
					 "      field_chosen: chosen",
					 "      field_rejected: rejected", "rl: dpo",
					 "dpo_beta: 0.1",
					 "remove_unused_columns: false",
					 "chat_template: tokenizer_default", NULL));

	return sp_cat(sp_join("\n", lines), "\n", NULL);
}

/**
 * @brief Allocates a validator.
 *
 * @param tokenizer_path  Local tokenizer to load when none is supplied; may be NULL.
 * @param tokenizer       Tokenizer to use; may be NULL.
 * @return The new validator.
 */

struct tokenizer_validator *tokenizer_validator_new(const char *tokenizer_path,
						    struct training_bundle_tokenizer *tokenizer)
{
	struct tokenizer_validator *self = SP_NEW(struct tokenizer_validator);

	self->path = tokenizer_path;
	self->tokenizer = tokenizer;

	return self;
}

/**
 * @brief Renders and tokenizes a chat with a model server's own template and tokenizer.
 *
 * @param self      Base URL of the server, without a trailing slash.
 * @param messages  Messages to render.
 * @param tools     Tool schemas rendered with them; NULL for none.
 * @return The token ids, a list; NULL with a pending error.
 * @exception HTTPError when the server cannot be reached or answers with an error.
 * @exception KeyError when an answer lacks "prompt" or "tokens".
 */

static sp_val *server_chat_tokens(void *self, const sp_val *messages, const sp_val *tools)
{
	const char *base = static_cast<const char*>(self);
	struct sp_http_resp *resp;
	sp_val *request = spv_dict_of("messages", spv_copy(messages), NULL);
	sp_val *answer;

	if (tools)
		spv_set(request, "tools", spv_copy(tools));

	resp = sp_http_post_json(sp_cat(base, "/apply-template", NULL), request, NULL, 60);

	if (!resp || sp_http_raise_for_status(resp) < 0)
		return NULL;

	answer = sp_http_resp_json(resp);

	if (!answer || (!need(answer, "prompt") && sp_err()))
		return NULL;

	resp = sp_http_post_json(sp_cat(base, "/tokenize", NULL),
				 spv_dict_of("content", spv_copy(spv_get(answer, "prompt")),
					     "add_special", spv_bool(false), NULL),
				 NULL, 60);

	if (!resp || sp_http_raise_for_status(resp) < 0)
		return NULL;

	answer = sp_http_resp_json(resp);

	if (!answer || (!need(answer, "tokens") && sp_err()))
		return NULL;

	return spv_is_list(spv_get(answer, "tokens")) ? spv_get(answer, "tokens") : spv_list();
}

/**
 * @brief Gives the result that defers the length check to preprocessing.
 *
 * @param reason  Why no exact count was possible.
 * @return The approximate validation dict.
 */

static sp_val *approximate(const char *reason)
{
	return spv_dict_of("exact", spv_bool(false), "kind", spv_str("approximate"),
			   "requires_preprocessing_validation", spv_bool(true),
			   "requires_axolotl_preprocessing_validation", spv_bool(true),
			   "reason", spv_str(reason), NULL);
}

/**
 * @brief Counts the tokens of each record and lists the ones over the sequence length.
 *
 * Without a usable tokenizer no exact count is possible: the result says so
 * and defers the check to the trainer's own preprocessing step.
 *
 * @param self          Validator.
 * @param records       List of SFT trainer records (dicts with messages and
 *                      optionally tools).
 * @param sequence_len  Longest sequence the training run accepts.
 * @return A dict: exact, kind and either a reason or the counts and
 *         overlong_indexes; NULL with a pending error when the tokenizer fails.
 */

sp_val *tokenizer_validator_validate(struct tokenizer_validator *self, const sp_val *records,
				     int64_t sequence_len)
{
	struct training_bundle_tokenizer *tokenizer = self->tokenizer;
	struct training_bundle_tokenizer server = { server_chat_tokens, NULL };
	sp_val *overlong = spv_list();
	sp_val *record;
	sp_val *tokens;
	const sp_val *tools;
	int64_t minimum = 0;
	int64_t maximum = 0;
	int64_t length;
	int64_t index = 0;
	bool remote = false;

	/*
	 * Without a real tokenizer no exact count is possible, so the result
	 * says so and defers the check to the trainer's own preprocessing step.
	 * A tokenizer path naming a model server is counted by that server; a
	 * local tokenizer directory cannot be loaded by this program.
	 */

	if (!tokenizer && !sp_empty(self->path)) {
		if (!sp_startswith(self->path, "http://") && !sp_startswith(self->path, "https://"))
			return approximate("local_tokenizer_unavailable:ImportError");

		server.self = sp_rstrip_chars(self->path, "/");
		tokenizer = &server;
		remote = true;
	}

	if (!tokenizer)
		return approximate("tokenizer_not_supplied");

	SPV_LIST_FOREACH(records, record) {
		/*
		 * Tool schemas are part of the rendered prompt, so a record that
		 * carries them must be measured with them.
		 */

		tools = spv_truthy(spv_get(record, "tools")) ? spv_get(record, "tools") : NULL;

		if (!need(record, "messages") && sp_err())
			return NULL;

		tokens = tokenizer->apply_chat_template(tokenizer->self,
							spv_get(record, "messages"), tools);

		if (!tokens) {
			if (remote && sp_err_is(&OSError)) {
				char *name = sp_strdup(sp_err_type()->name);

				sp_err_clear();

				return approximate(sp_cat("local_tokenizer_unavailable:", name,
							  NULL));
			}

			return NULL;
		}

		if (spv_is_dict(tokens)) {
			tokens = need(tokens, "input_ids");

			if (!tokens && sp_err())
				return NULL;
		}

		length = (int64_t)spv_len(tokens);

		if (index == 0 || length < minimum)
			minimum = length;

		if (index == 0 || length > maximum)
			maximum = length;

		if (length > sequence_len)
			spv_append(overlong, spv_int(index));

		index++;
	}

	return spv_dict_of("exact", spv_bool(true), "kind", spv_str("exact"),
			   "tokenizer", spv_str(sp_empty(self->path) ? "injected" : self->path),
			   "count", spv_int(index),
			   "minimum", spv_int(minimum),
			   "maximum", spv_int(maximum),
			   "overlong_indexes", overlong,
			   "requires_preprocessing_validation", spv_bool(false),
			   "requires_axolotl_preprocessing_validation", spv_bool(true), NULL);
}

/**
 * @brief Checks that an SFT record trains on its final assistant message and nothing else.
 *
 * Masking must be stated, not merely absent: a context message without an
 * explicit false flag is refused.
 *
 * @param record  SFT trainer record, a dict.
 * @return 0 when the invariant holds, -1 with a pending error otherwise.
 * @exception TrainingBundleError when the record has no messages, does not
 *            have exactly one trainable final assistant message, or leaves a
 *            context message unmasked.
 */

int training_bundle_validate_loss_mask_intent(const sp_val *record)
{
	const sp_val *messages = spv_get(record, "messages");
	const sp_val *item;
	int64_t n;
	int64_t i;
	int64_t trained = 0;
	bool last_trained = false;

	if (!spv_is_list(messages) || !spv_len(messages))
		return SP_RAISE_INT(&TrainingBundleError, "SFT record has no messages");

	n = (int64_t)spv_len(messages);

	for (i = 0; i < n; i++) {
		item = spv_at(messages, i);

		if (!spv_is_dict(item))
			return SP_RAISE_INT(&AttributeError, "message %lld is not an object",
					    (long long)i);
	}

	/*
	 * Exactly one trainable message, and it must be the final assistant
	 * turn: anything else means loss would be taken on context the model
	 * was given.
	 */

	for (i = 0; i < n; i++) {
		item = spv_get(spv_at(messages, i), "train");

		if (spv_is_bool(item) && item->u.b) {
			trained++;
			last_trained = i == n - 1;
		}
	}

	if (trained != 1 || !last_trained ||
	    !spv_eq(spv_get(spv_at(messages, n - 1), "role"), spv_str("assistant")))
		return SP_RAISE_INT(&TrainingBundleError,
				    "one-target loss-mask invariant violated");

	/*
	 * Masking must be stated, not merely absent, so a missing field is
	 * refused rather than read as false.
	 */

	for (i = 0; i < n - 1; i++) {
		item = spv_get(spv_at(messages, i), "train");

		if (!spv_is_bool(item) || item->u.b)
			return SP_RAISE_INT(&TrainingBundleError,
					    "context message is not explicitly masked");
	}

	return 0;
}

/**
 * @brief Binds a builder to a store.
 *
 * @param store          Store to freeze.
 * @param configuration  Policies and profiles; NULL for the defaults.
 * @param tokenizer      Tokenizer for exact length checks; may be NULL.
 * @return The builder; NULL with a pending error on failure.
 * @exception TrainingBundleError when the source model does not validate.
 */

struct training_bundle_builder *
training_bundle_builder_new(struct training_store *store,
			    struct training_bundle_configuration *configuration,
			    struct training_bundle_tokenizer *tokenizer)
{
	struct training_bundle_builder *self = SP_NEW(struct training_bundle_builder);

	self->store = store;
	self->configuration = configuration ? configuration : training_bundle_configuration_new();

	if (source_model_profile_validate(self->configuration->model) < 0)
		return NULL;

	self->tokenizer = tokenizer;

	return self;
}

/** What the governed store contributes to a bundle. */

struct bundle_inputs {
	struct sp_map *episodes;                   /**< Episode id to struct training_episode *. */
	sp_val *checksums;                         /**< Dict: episode id to checksum. */
	struct sp_vec *sft;      /**< struct sft_sample * allowed. */
	struct sp_vec *unpaired; /**< struct outcome_preference_sample * allowed. */
	struct sp_vec *paired;   /**< struct preference_candidate * allowed. */
	struct sft_build_result *sft_build;
	struct preference_build_result *pref_build;
	sp_val *origins;                           /**< Dict: origin to count. */
	sp_val *excluded;                          /**< Dict: exclusion reason to count. */
};

/**
 * @brief Adds one to a counter kept in a dict.
 *
 * @param counter  Dict of key to count.
 * @param key      Key counted.
 */

static void count(sp_val *counter, const char *key)
{
	key = key ? key : "null";
	spv_set_int(counter, key, spv_get_int(counter, key, 0) + 1);
}

/**
 * @brief Gives a copy of a dict with its keys in code-point order.
 *
 * @param dict  Dict to sort.
 * @return The sorted copy.
 */

static sp_val *sorted_dict(const sp_val *dict)
{
	struct sp_strv *keys = sp_strv_sorted(spv_keys(dict));
	sp_val *result = spv_dict();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_set(result, keys->items[i], spv_get(dict, keys->items[i]));

	return result;
}

/**
 * @brief Orders manifest entries by the text of their episode identifier.
 *
 * @param a    First entry.
 * @param b    Second entry.
 * @param ctx  Unused.
 * @return Negative when a comes first.
 */

static int by_episode_id(const void *a, const void *b, void *ctx)
{
	return strcmp(spv_to_str(spv_get(static_cast<const sp_val*>(a), "episode_id")), spv_to_str(spv_get(static_cast<const sp_val*>(b), "episode_id")));
}

/**
 * @brief Collects the governed episodes and the samples built from them.
 *
 * @param self  Builder.
 * @return The inputs; NULL with a pending error.
 * @exception TrainingStoreError when an indexed episode cannot be loaded.
 * @exception KeyError when a manifest entry lacks its identifier or checksum.
 */

static struct bundle_inputs *collect_inputs(struct training_bundle_builder *self)
{
	struct bundle_inputs *inputs = SP_NEW(struct bundle_inputs);
	struct sft_export_configuration *sft_configuration;
	struct preference_configuration *pref_configuration;
	struct sft_dataset_builder *sft_builder;
	struct preference_dataset_builder *pref_builder;
	struct governance_decision *decision;
	struct training_episode *episode;
	struct sp_vec *entries;
	const sp_val *metadata;
	const struct sft_sample *sample;
	const struct outcome_preference_sample *outcome;
	const struct preference_candidate *pair;
	size_t i;
	size_t j;

	inputs->episodes = sp_map_new();
	inputs->checksums = spv_dict();
	inputs->sft = sp_vec_new();
	inputs->unpaired = sp_vec_new();
	inputs->paired = sp_vec_new();
	inputs->origins = spv_dict();
	inputs->excluded = spv_dict();

	entries = training_store_iterate_metadata(self->store, NULL);

	if (!entries)
		return NULL;

	/* Sorted by episode id so the bundle is byte-identical across runs. */

	entries = sp_vec_copy(entries);
	sp_vec_sort(entries, by_episode_id, NULL);

	for (i = 0; i < entries->len; i++) {
		metadata = static_cast<const sp_val*>(entries->items[i]);

		if (!need(metadata, "episode_id") && sp_err())
			return NULL;

		episode = training_store_load_episode(self->store,
						      spv_to_str(spv_get(metadata, "episode_id")));

		if (!episode)
			return NULL;

		decision = training_data_governance_policy_assess(self->configuration->governance,
								  episode);

		if (!decision)
			return NULL;

		count(inputs->origins, decision->origin);

		if (decision->allowed) {
			if (!need(metadata, "checksum") && sp_err())
				return NULL;

			sp_map_set(inputs->episodes, episode->episode_id, episode);
			spv_set_str(inputs->checksums, episode->episode_id,
				    spv_to_str(spv_get(metadata, "checksum")));
		} else {
			for (j = 0; j < decision->reasons->len; j++)
				count(inputs->excluded, decision->reasons->items[j]);
		}
	}

	/*
	 * The builders run over the whole store: the split assignment must not
	 * depend on which episodes governance happens to allow, so filtering
	 * comes after, never by restricting what they were given.
	 */

	sft_configuration = sft_export_configuration_new();
	sft_configuration->split = self->configuration->split;
	sft_builder = sft_dataset_builder_new(self->store, sft_configuration, NULL, NULL);

	if (!sft_builder)
		return NULL;

	inputs->sft_build = sft_dataset_builder_build(sft_builder);

	if (!inputs->sft_build)
		return NULL;

	pref_configuration = preference_configuration_new();
	pref_configuration->split = self->configuration->split;
	pref_builder = preference_dataset_builder_new(self->store, pref_configuration, NULL, NULL);

	if (!pref_builder)
		return NULL;

	inputs->pref_build = preference_dataset_builder_build(pref_builder);

	if (!inputs->pref_build)
		return NULL;

	for (i = 0; i < inputs->sft_build->samples->len; i++) {
		sample = static_cast<const struct sft_sample*>(inputs->sft_build->samples->items[i]);

		if (sp_map_has(inputs->episodes, sample->episode_id))
			sp_vec_push(inputs->sft, (void *)sample);
	}

	for (i = 0; i < inputs->pref_build->unpaired->len; i++) {
		outcome = static_cast<const struct outcome_preference_sample*>(inputs->pref_build->unpaired->items[i]);

		if (sp_map_has(inputs->episodes, outcome->source_episode_id))
			sp_vec_push(inputs->unpaired, (void *)outcome);
	}

	/*
	 * A pair needs BOTH of its episodes allowed; one excluded side would
	 * leave a preference with nothing to compare against.
	 */

	for (i = 0; i < inputs->pref_build->paired->len; i++) {
		pair = static_cast<const struct preference_candidate*>(inputs->pref_build->paired->items[i]);

		if (sp_map_has(inputs->episodes, pair->chosen_episode_id) &&
		    sp_map_has(inputs->episodes, pair->rejected_episode_id))
			sp_vec_push(inputs->paired, (void *)pair);
	}

	return inputs;
}

/**
 * @brief Gives the trainer record of an SFT sample with its loss mask stated.
 *
 * @param sample  Sample to export.
 * @return The record; NULL with a pending error.
 * @exception TrainingBundleError when the mask invariant does not hold.
 */

static sp_val *sft_record(const struct sft_sample *sample)
{
	sp_val *record = sft_sample_trainer_record(sample);
	sp_val *messages = spv_list();
	sp_val *message;
	int64_t index = 0;

	SPV_LIST_FOREACH(spv_get(record, "messages"), message) {
		message = spv_is_dict(message) ? spv_copy(message) : spv_dict();
		spv_set_bool(message, "train", index == sample->target_message_index);
		spv_append(messages, message);
		index++;
	}

	spv_set(record, "messages", messages);

	if (training_bundle_validate_loss_mask_intent(record) < 0)
		return NULL;

	return record;
}

/**
 * @brief Gives the triple a sample contributes to the logical fingerprint.
 *
 * @param id     Sample or preference identifier.
 * @param value  Stored form of the sample.
 * @param split  Split of the sample.
 * @return The list [id, hash, split].
 */

static sp_val *fingerprint_entry(const char *id, const sp_val *value, const char *split)
{
	return spv_list_of(3, spv_str(id), spv_str(sft_dataset_hash(value)), spv_str(split));
}

/**
 * @brief Builds the governance report shipped in the bundle.
 *
 * @param self              Builder.
 * @param inputs            Governed inputs.
 * @param token_validation  Result of the tokenizer check.
 * @return The report dict.
 */

static sp_val *governance_report(struct training_bundle_builder *self,
				 const struct bundle_inputs *inputs, const sp_val *token_validation)
{
	struct sp_map *episodes = inputs->episodes;
	struct sp_set *commits = sp_set_new();
	const struct training_episode *episode;
	const struct training_turn *turn;
	const struct sft_sample *sample;
	const struct preference_candidate *pair;
	sp_val *projects = spv_dict();
	sp_val *provenance = spv_dict();
	sp_val *project;
	sp_val *redaction;
	sp_val *fields;
	int64_t external = 0;
	int64_t redactions = 0;
	int64_t quarantine = 0;
	int64_t manual_review = 0;
	int64_t memory = 0;
	int64_t number;
	const char *key;
	void *value;
	size_t i;
	size_t j;

	/*
	 * The shipped samples feed the provenance counts; the held-back ones
	 * count too for quarantine, which is what those figures are about.
	 */

	for (i = 0; i < inputs->sft_build->samples->len; i++) {
		sample = static_cast<const struct sft_sample*>(inputs->sft_build->samples->items[i]);

		if (!sp_map_has(episodes, sample->episode_id) || !sample->provenance_classes)
			continue;

		for (j = 0; j < sample->provenance_classes->len; j++)
			count(provenance, sample->provenance_classes->items[j]);
	}

	for (i = 0; i < inputs->sft_build->all_samples->len; i++) {
		sample = static_cast<const struct sft_sample*>(inputs->sft_build->all_samples->items[i]);

		if (!sp_map_has(episodes, sample->episode_id))
			continue;

		quarantine += sp_streq(sample->review_status, "NEEDS_REVIEW");
		memory += sample->memory_provenance_ids && sample->memory_provenance_ids->len;

		if (!sp_empty(sample->harness_commit))
			sp_set_add(commits, sample->harness_commit);
	}

	for (i = 0; i < inputs->pref_build->all_paired->len; i++) {
		pair = static_cast<const struct preference_candidate*>(inputs->pref_build->all_paired->items[i]);

		if (sp_map_has(episodes, pair->chosen_episode_id) &&
		    sp_map_has(episodes, pair->rejected_episode_id))
			manual_review += sp_streq(pair->review_status, "NEEDS_REVIEW");
	}

	SP_MAP_FOREACH(episodes, key, value) {
		(void)key;
		episode = static_cast<const struct training_episode*>(value);
		project = spv_get(episode->provenance, "project");
		count(projects, spv_truthy(project) ? spv_to_str(project) : "unknown");

		for (j = 0; episode->turns && j < episode->turns->len; j++) {
			turn = static_cast<const struct training_turn*>(episode->turns->items[j]);
			external += turn->provenance &&
				    sp_strv_contains(turn->provenance, "external_web");
		}

		redaction = spv_has(episode->training_metadata, "redaction")
				    ? spv_get(episode->training_metadata, "redaction") : spv_dict();
		fields = spv_get(redaction, "fields_redacted");

		if (!spv_has(redaction, "fields_redacted"))
			number = 0;
		else if (spv_is_number(fields))
			number = spv_as_int(fields, 0);
		else if (!spv_is_str(fields) || !sp_parse_int(fields->u.s, &number))
			number = 0;

		redactions += number;
	}

	return spv_dict_of(
		"policy", training_data_governance_policy_to_val(self->configuration->governance),
		"source_projects_corpora", sorted_dict(projects),
		"origin_distribution", sorted_dict(inputs->origins),
		"provenance_categories", sorted_dict(provenance),
		"exclusions", sorted_dict(inputs->excluded),
		"external_content_exclusions", spv_int(external),
		"redaction_counts", spv_int(redactions),
		"quarantine_counts", spv_int(quarantine),
		"manual_review_counts", spv_int(manual_review),
		"memory_dependency_count", spv_int(memory),
		"source_harness_commits", spv_from_strv(sp_set_sorted(commits)),
		"license_origin_status", spv_str("preserved_for_human_review_no_legal_inference"),
		"token_validation", spv_deepcopy(token_validation), NULL);
}

/**
 * @brief Builds the held-out evaluation plan of the bundle.
 *
 * @param self      Builder.
 * @param snapshot  Frozen snapshot of the bundle.
 * @return The plan dict.
 */

static sp_val *evaluation_plan(struct training_bundle_builder *self,
			       const struct frozen_dataset_snapshot *snapshot)
{
	struct sp_set *groups = sp_set_new();
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(snapshot->sft_samples, key, value) {
		(void)key;
		sp_set_add(groups, spv_str_or(spv_get(value, "split_group_id"), ""));
	}

	return spv_dict_of(
		"schema_version", spv_int(1),
		"training_split_group_ids", spv_from_strv(sp_set_sorted(groups)),
		"permanent_holdout_group_ids",
		spv_from_strv(self->configuration->governance->permanent_holdout_groups),
		"held_out_only", spv_bool(true),
		"required_control_suite",
		spv_from_strv(sp_strv_of("simple_coding", "repository_navigation", "tool_calling",
					 "no_change_informational", "general_error_recovery",
					 NULL)),
		"future_comparison",
		spv_from_strv(sp_strv_of("original_model", "fine_tuned_model", NULL)),
		"metrics",
		spv_from_strv(sp_strv_of("deterministic_task_success", "tool_selection_quality",
					 "recovery_success", "verification_correctness",
					 "context_tool_cost", "general_control_regression", NULL)),
		NULL);
}

/**
 * @brief Writes the operator runbook of a bundle.
 *
 * @param configs           Dict of the configurations written, by relative path.
 * @param token_validation  Result of the tokenizer check.
 * @param smoke_test_only   The bundle may be preprocessed but not trained on.
 * @return The Markdown text.
 */

static char *runbook(const sp_val *configs, const sp_val *token_validation,
		     bool smoke_test_only)
{
	bool has_sft = spv_has(configs, "configs/axolotl-sft.yml");
	struct sp_strv *lines = sp_strv_of(
		"# Training bundle runbook", "",
		"This bundle does not execute training. "
		"Run these only on an approved training host.",
		"",
		"1. Validate `checksums.sha256` and run `spear-training validate-bundle ...`.",
		"2. Inspect governance, readiness, and held-out evaluation plan.",
		"3. Verify masking with Axolotl preprocessing debug output.",
		"4. Preprocess on the training host, then train.", "",
		"```sh", NULL);

	sp_strv_push(lines, has_sft ? "axolotl preprocess configs/axolotl-sft.yml --debug"
				    : "# No active training config: "
				      "continue collecting/reviewing data.");

	if (has_sft && !smoke_test_only)
		sp_strv_push(lines, "axolotl train configs/axolotl-sft.yml");

	sp_strv_extend(lines, sp_strv_of("```", "",
					 "After evaluation, a future phase may run `axolotl "
					 "merge-lora`; do not merge before approval.",
					 "", NULL));
	sp_strv_push(lines,
		     sp_cat("Tokenizer validation: ",
			    sp_json_dumps_ex(token_validation, SP_JSON_SORT_KEYS, -1), NULL));

	if (smoke_test_only)
		lines->items[2] = "SMOKE TEST ONLY: synthetic/evaluation-origin data is "
				  "training-prohibited; validate preprocessing only and do not "
				  "train.";

	return sp_cat(sp_join("\n", lines), "\n", NULL);
}

/** Everything freeze() has computed before it writes anything. */

struct bundle_plan {
	struct bundle_inputs *inputs;
	struct sp_vec *sft;                           /**< struct sft_sample * shipped. */
	sp_val *sft_records;                          /**< Their trainer records. */
	sp_val *token_validation;
	struct training_readiness_report *readiness;
	struct frozen_dataset_snapshot *snapshot;
	sp_val *manifest;
	sp_val *governance;
	const char *bundle_id;
};

/**
 * @brief Writes the datasets of one product, split by split.
 *
 * @param temporary  Bundle directory being built.
 * @param product    "sft", "unpaired" or "paired".
 * @param splits     Split of each item.
 * @param records    Trainer record of each item, in the same order.
 * @param manifest   Manifest receiving the dataset checksums.
 * @return 0 on success, -1 with a pending error.
 * @exception OSError from any write.
 */

static int write_product(const char *temporary, const char *product,
			 const struct sp_strv *splits, const sp_val *records, sp_val *manifest)
{
	static const char *const names[] = { "train", "validation", "test" };
	struct sp_buf *content;
	char *relative;
	char *text;
	size_t i;
	size_t k;

	for (k = 0; k < SP_ARRAY_LEN(names); k++) {
		content = sp_buf_new();

		for (i = 0; i < splits->len; i++) {
			if (!sp_streq(splits->items[i], names[k]))
				continue;

			sp_buf_add(content,
				   sft_dataset_canonical_bytes(spv_at(records, (int64_t)i)));
			sp_buf_add(content, "\n");
		}

		text = sp_buf_str(content);
		relative = sp_fmt("datasets/%s/%s.jsonl", product, names[k]);

		if (write_text(temporary, relative, text) < 0)
			return -1;

		spv_set_str(spv_get(manifest, "dataset_checksums"), relative, sp_sha256_hex(text));
	}

	return 0;
}

/**
 * @brief Writes every file of the bundle into its temporary directory.
 *
 * @param self       Builder.
 * @param plan       What freeze() computed.
 * @param temporary  Directory being built.
 * @return 0 on success, -1 with a pending error.
 * @exception OSError from any write.
 * @exception TrainingBundleError when the source model does not validate.
 */

static int write_bundle(struct training_bundle_builder *self, struct bundle_plan *plan,
			const char *temporary)
{
	const char *not_ready = readiness_level_str(READINESS_LEVEL_NOT_READY);
	struct training_readiness_report *readiness = plan->readiness;
	struct axolotl_config_generator *generator;
	struct sp_strv *splits = sp_strv_new();
	struct sp_strv *files;
	struct sp_bytes *bytes;
	struct sp_buf *rows;
	sp_val *records = spv_list();
	sp_val *configs = spv_dict();
	sp_val *content;
	const struct sft_sample *sample;
	const struct outcome_preference_sample *outcome;
	const struct preference_candidate *pair;
	const char *key;
	bool has_validation = false;
	size_t i;

	for (i = 0; i < plan->sft->len; i++) {
		sample = static_cast<const struct sft_sample*>(plan->sft->items[i]);
		sp_strv_push(splits, sp_or(sample->split, ""));
		has_validation = has_validation || sp_streq(sample->split, "validation");
	}

	if (write_product(temporary, "sft", splits, plan->sft_records, plan->manifest) < 0)
		return -1;

	splits = sp_strv_new();

	for (i = 0; i < plan->inputs->unpaired->len; i++) {
		outcome = static_cast<const struct outcome_preference_sample*>(plan->inputs->unpaired->items[i]);
		sp_strv_push(splits, sp_or(outcome->split, ""));
		spv_append(records, outcome_preference_sample_trainer_record(outcome));
	}

	if (write_product(temporary, "unpaired", splits, records, plan->manifest) < 0)
		return -1;

	splits = sp_strv_new();
	records = spv_list();

	for (i = 0; i < plan->inputs->paired->len; i++) {
		pair = static_cast<const struct preference_candidate*>(plan->inputs->paired->items[i]);
		sp_strv_push(splits, sp_or(pair->split, ""));
		spv_append(records, preference_candidate_trainer_record(pair));
	}

	if (write_product(temporary, "paired", splits, records, plan->manifest) < 0)
		return -1;

	generator = axolotl_config_generator_new(self->configuration->model,
						 self->configuration->axolotl);

	if (!generator)
		return -1;

	/*
	 * A config is only emitted for a stage the readiness evaluator cleared:
	 * an absent config is how a not-ready stage stays unrunnable.
	 */

	if (!sp_streq(readiness->sft->level, not_ready))
		spv_set_str(configs, "configs/axolotl-sft.yml",
			    axolotl_config_generator_sft(generator, has_validation));

	if (!sp_streq(readiness->unpaired_preference->level, not_ready))
		spv_set_str(configs, "configs/axolotl-kto.yml",
			    axolotl_config_generator_kto(generator));

	if (!sp_streq(readiness->paired_preference->level, not_ready))
		spv_set_str(configs, "configs/axolotl-dpo.yml",
			    axolotl_config_generator_dpo(generator));

	SPV_DICT_FOREACH(configs, key, content) {
		if (write_text(temporary, key, content->u.s) < 0)
			return -1;

		spv_set_str(spv_get(plan->manifest, "config_checksums"), key,
			    sp_sha256_hex(content->u.s));
	}

	if (write_json(temporary, "configs/preference-readiness.json",
		       spv_dict_of("kto",
				   spv_bool(sp_streq(readiness->unpaired_preference->level,
						     not_ready)),
				   "dpo",
				   spv_bool(sp_streq(readiness->paired_preference->level,
						     not_ready)),
				   NULL)) < 0 ||
	    write_json(temporary, "readiness.json",
		       training_readiness_report_to_val(readiness)) < 0 ||
	    write_text(temporary, "readiness.md",
		       training_readiness_report_to_markdown(readiness)) < 0 ||
	    write_json(temporary, "governance.json", plan->governance) < 0 ||
	    write_json(temporary, "evaluation-plan.json",
		       evaluation_plan(self, plan->snapshot)) < 0 ||
	    write_text(temporary, "RUNBOOK.md",
		       runbook(configs, plan->token_validation,
			       self->configuration->smoke_test_only)) < 0)
		return -1;

	if (self->configuration->hardware_report &&
	    write_json(temporary, "hardware.json",
		       training_hardware_report_to_val(self->configuration->hardware_report)) < 0)
		return -1;

	if (write_json(temporary, "manifest.json", plan->manifest) < 0)
		return -1;

	/*
	 * Written last and covering every other file, which is why it has to
	 * exclude itself from the walk.
	 */

	files = sp_fs_rglob(temporary, "*");

	if (!files)
		return -1;

	sp_path_sort(files);
	rows = sp_buf_new();

	for (i = 0; i < files->len; i++) {
		if (!sp_fs_is_file(files->items[i]) ||
		    sp_streq(sp_path_name(files->items[i]), "checksums.sha256"))
			continue;

		bytes = sp_fs_read_bytes(files->items[i]);

		if (!bytes)
			return -1;

		sp_buf_addf(rows, "%s  %s\n", sp_sha256_hex_bytes(bytes->data, bytes->len),
			    sp_path_relative_to(files->items[i], temporary));
	}

	return write_text(temporary, "checksums.sha256", sp_buf_str(rows));
}


/**
 * @brief Computes the bundle of the store's current content without writing it.
 *
 * @param self  Builder.
 * @return The plan; NULL with a pending error.
 * @exception TrainingBundleError when a record breaks the masking invariant.
 * @exception TrainingStoreError when an indexed episode cannot be loaded.
 */

static struct bundle_plan *plan_bundle(struct training_bundle_builder *self)
{
	struct training_bundle_configuration *configuration = self->configuration;
	struct bundle_plan *plan = SP_NEW(struct bundle_plan);
	struct training_readiness_evaluator *evaluator;
	struct training_stage_readiness *stage;
	struct frozen_dataset_snapshot *snapshot;
	struct bundle_inputs *inputs;
	struct sp_set *overlong = sp_set_new();
	struct sp_vec *kept;
	const struct sft_sample *sample;
	const struct outcome_preference_sample *outcome;
	const struct preference_candidate *pair;
	const struct training_episode *episode;
	sp_val *sft_entries = spv_list();
	sp_val *unpaired_entries = spv_list();
	sp_val *paired_entries = spv_list();
	sp_val *records;
	sp_val *record;
	sp_val *index;
	sp_val *logical;
	sp_val *hardware;
	sp_val *split_policy;
	char *logical_hash;
	char *checksum;
	const char *created = NULL;
	const char *key;
	void *value;
	size_t i;

	inputs = collect_inputs(self);

	if (!inputs)
		return NULL;

	plan->inputs = inputs;
	plan->sft = inputs->sft;
	plan->sft_records = spv_list();

	for (i = 0; i < plan->sft->len; i++) {
		record = sft_record(static_cast<const struct sft_sample*>(plan->sft->items[i]));

		if (!record)
			return NULL;

		spv_append(plan->sft_records, record);
	}

	plan->token_validation =
		tokenizer_validator_validate(tokenizer_validator_new(configuration->tokenizer_path,
								     self->tokenizer),
					     plan->sft_records,
					     configuration->axolotl->sequence_len);

	if (!plan->token_validation)
		return NULL;

	/*
	 * A sample longer than the configured sequence would be silently
	 * truncated by the trainer, so it is dropped from the bundle instead.
	 */

	SPV_LIST_FOREACH(spv_get(plan->token_validation, "overlong_indexes"), index)
		sp_set_add(overlong, spv_to_str(index));

	if (sp_set_len(overlong)) {
		kept = sp_vec_new();
		records = spv_list();

		for (i = 0; i < plan->sft->len; i++) {
			if (sp_set_has(overlong, sp_int_str((int64_t)i)))
				continue;

			sp_vec_push(kept, plan->sft->items[i]);
			spv_append(records, spv_at(plan->sft_records, (int64_t)i));
		}

		plan->sft = kept;
		plan->sft_records = records;
	}

	evaluator = training_readiness_evaluator_new(self->store, configuration->readiness,
						     configuration->governance,
						     configuration->split);
	plan->readiness = training_readiness_evaluator_evaluate(evaluator, plan->token_validation);

	if (!plan->readiness)
		return NULL;

	/*
	 * The evaluator did not see the exclusion, so the verdict is amended
	 * here: a warning while samples remain, NOT_READY once none do.
	 */

	if (sp_set_len(overlong)) {
		stage = training_stage_readiness_new();
		*stage = *plan->readiness->sft;
		stage->metrics = spv_copy(stage->metrics);
		spv_set_int(stage->metrics, "exact_overlong_excluded",
			    (int64_t)sp_set_len(overlong));
		spv_set_int(stage->metrics, "auto_approved_in_bundle", (int64_t)plan->sft->len);

		if (plan->sft->len) {
			stage->warnings = sp_strv_copy(stage->warnings);
			sp_strv_push(stage->warnings, "exact_token_overlong_excluded");
			stage->warnings = sp_strv_unique(stage->warnings);
		} else {
			stage->state = "NEEDS_REVIEW";
			stage->level = "NOT_READY";
			stage->reasons = sp_strv_copy(stage->reasons);
			sp_strv_push(stage->reasons, "all_samples_exact_token_overlong");
			stage->reasons = sp_strv_unique(stage->reasons);
			plan->readiness->recommendation = "NEEDS_MANUAL_DATA_REVIEW";
		}

		plan->readiness->sft = stage;
	}

	/*
	 * Everything the bundle's identity depends on. The id is derived from
	 * this alone, so an identical input set always yields the same bundle.
	 */

	snapshot = frozen_dataset_snapshot_new();

	for (i = 0; i < plan->sft->len; i++) {
		sample = static_cast<const struct sft_sample*>(plan->sft->items[i]);
		checksum = sft_dataset_hash(sft_sample_to_val(sample));
		spv_append(sft_entries,
			   fingerprint_entry(sample->sample_id, sft_sample_to_val(sample),
					     sample->split));
		spv_set(snapshot->sft_samples, sample->sample_id,
			spv_dict_of("checksum", spv_str(checksum),
				    "split", spv_str(sample->split),
				    "episode_id", spv_str(sample->episode_id),
				    "split_group_id", spv_str(sample->split_group_id), NULL));
	}

	for (i = 0; i < inputs->unpaired->len; i++) {
		outcome = static_cast<const struct outcome_preference_sample*>(inputs->unpaired->items[i]);
		checksum = sft_dataset_hash(outcome_preference_sample_to_val(outcome));
		spv_append(unpaired_entries,
			   fingerprint_entry(outcome->sample_id,
					     outcome_preference_sample_to_val(outcome),
					     outcome->split));
		spv_set(snapshot->unpaired_samples, outcome->sample_id,
			spv_dict_of("checksum", spv_str(checksum),
				    "split", spv_str(outcome->split),
				    "episode_id", spv_str(outcome->source_episode_id),
				    "split_group_id", spv_str(outcome->split_group_id), NULL));
	}

	for (i = 0; i < inputs->paired->len; i++) {
		pair = static_cast<const struct preference_candidate*>(inputs->paired->items[i]);
		checksum = sft_dataset_hash(preference_candidate_to_val(pair));
		spv_append(paired_entries,
			   fingerprint_entry(pair->preference_id, preference_candidate_to_val(pair),
					     pair->split));
		spv_set(snapshot->paired_samples, pair->preference_id,
			spv_dict_of("checksum", spv_str(checksum),
				    "split", spv_str(pair->split),
				    "chosen_episode_id", spv_str(pair->chosen_episode_id),
				    "rejected_episode_id", spv_str(pair->rejected_episode_id),
				    "split_group_id", spv_str(pair->split_group_id), NULL));
	}

	hardware = configuration->hardware_report
			   ? training_hardware_report_to_val(configuration->hardware_report) : NULL;
	logical = spv_dict_of(
		"schema", spv_int(TRAINING_BUNDLE_BUNDLE_SCHEMA_VERSION),
		"sources", inputs->checksums,
		"sft", sft_entries,
		"unpaired", unpaired_entries,
		"paired", paired_entries,
		"model", source_model_profile_to_val(configuration->model),
		"axolotl", axolotl_profile_to_val(configuration->axolotl),
		"readiness", training_readiness_policy_to_val(configuration->readiness),
		"governance", training_data_governance_policy_to_val(configuration->governance),
		"split", split_configuration_to_val(configuration->split),
		"smoke_test_only", spv_bool(configuration->smoke_test_only),
		"hardware", hardware, NULL);
	logical_hash = sft_dataset_hash(logical);
	plan->bundle_id = sp_cat("training_", sp_slice(logical_hash, 0, 24), NULL);

	split_policy = spv_dict_of("method", spv_str("shared_sha256_split_group"),
				   "version", spv_int(1), NULL);
	spv_update(split_policy, split_configuration_to_val(configuration->split));
	snapshot->snapshot_id = sp_cat("snapshot_", sp_slice(logical_hash, 0, 24), NULL);
	snapshot->source_episode_checksums = inputs->checksums;
	snapshot->split_policy = split_policy;
	snapshot->policy_versions =
		spv_dict_of("sft_selection", spv_int(1), "preference_outcome", spv_int(1),
			    "readiness", spv_int(configuration->readiness->policy_version),
			    "governance", spv_int(configuration->governance->policy_version),
			    "masking", spv_int(TRAINING_BUNDLE_MASKING_POLICY_VERSION), NULL);
	plan->snapshot = snapshot;

	/*
	 * Dated by its newest source episode rather than by the clock, so
	 * rebuilding the same inputs produces a byte-identical manifest.
	 */

	SP_MAP_FOREACH(inputs->episodes, key, value) {
		(void)key;
		episode = static_cast<const struct training_episode*>(value);

		if (!created || strcmp(sp_or(episode->timestamp, ""), created) > 0)
			created = sp_or(episode->timestamp, "");
	}

	plan->manifest = spv_dict_of(
		"bundle_id", spv_str(plan->bundle_id),
		"schema_version", spv_int(TRAINING_BUNDLE_BUNDLE_SCHEMA_VERSION),
		"smoke_test_only", spv_bool(configuration->smoke_test_only),
		"creation_timestamp", spv_str(created ? created : "1970-01-01T00:00:00+00:00"),
		"source_training_store", spv_str(self->store->root),
		"source_model", source_model_profile_to_val(configuration->model),
		"frozen_snapshot", frozen_dataset_snapshot_to_val(snapshot),
		"logical_fingerprint", spv_str(logical_hash),
		"dataset_counts",
		spv_dict_of("sft", spv_int((int64_t)plan->sft->len),
			    "unpaired", spv_int((int64_t)inputs->unpaired->len),
			    "paired", spv_int((int64_t)inputs->paired->len), NULL),
		"dataset_checksums", spv_dict(),
		"config_checksums", spv_dict(),
		"token_validation", plan->token_validation,
		"masking",
		spv_dict_of("policy_version", spv_int(TRAINING_BUNDLE_MASKING_POLICY_VERSION),
			    "message_field", spv_str("train"),
			    "trainable_messages_per_sample", spv_int(1),
			    "prior_assistant_messages_masked", spv_bool(true),
			    "axolotl_preprocess_debug_required", spv_bool(true), NULL),
		"axolotl_profile_version", spv_int(TRAINING_BUNDLE_AXOLOTL_PROFILE_VERSION),
		"hardware_compatibility",
		hardware ? spv_deepcopy(hardware)
			 : spv_dict_of("vram_feasibility",
				       spv_str(vram_feasibility_str(VRAM_FEASIBILITY_UNKNOWN)),
				       "reason", spv_str("training_host_not_specified"), NULL),
		"future_output_lineage_schema",
		spv_dict_of("source_base_model", spv_str("required"),
			    "base_revision_hash", spv_str("required"),
			    "training_bundle_id", spv_str("required"),
			    "dataset_checksums", spv_str("required"),
			    "training_config_checksum", spv_str("required"),
			    "harness_commits", spv_str("required"),
			    "training_library_versions", spv_str("required"),
			    "result_hash", spv_str("required"), NULL),
		NULL);
	plan->governance = governance_report(self, inputs, plan->token_validation);

	return plan;
}

/**
 * @brief Builds the bundle of the store's current content, or only reports on it.
 *
 * The bundle identifier is the fingerprint of the inputs: an existing
 * directory with that name is already this exact bundle, and is validated and
 * handed back unchanged. A new one is built under a temporary name and
 * renamed at the end, so a half-written bundle never exists.
 *
 * @param self         Builder.
 * @param output_root  Directory under which bundles/ is created.
 * @param dry_run      Computes everything and writes nothing.
 * @param directory    Receives the bundle directory, or NULL on a dry run;
 *                     may itself be NULL.
 * @return On a dry run a dict with manifest, readiness and governance;
 *         otherwise the manifest dict. NULL with a pending error on failure.
 * @exception TrainingBundleError when a record breaks the masking invariant
 *            or the written bundle does not validate.
 * @exception TrainingStoreError when an indexed episode cannot be loaded.
 * @exception OSError on a filesystem failure.
 */

sp_val *training_bundle_builder_freeze(struct training_bundle_builder *self,
				       const char *output_root, bool dry_run,
				       const char **directory)
{
	struct bundle_plan *plan;
	struct sp_err_state *state;
	char *resolved;
	char *bundles;
	char *destination;
	char *temporary;
	char *text;
	sp_val *manifest;
	int rc;

	if (directory)
		*directory = NULL;

	plan = plan_bundle(self);

	if (!plan)
		return NULL;

	if (dry_run)
		return spv_dict_of("manifest", plan->manifest,
				   "readiness", training_readiness_report_to_val(plan->readiness),
				   "governance", plan->governance, NULL);

	resolved = sp_path_resolve(output_root, false);

	if (!resolved)
		return NULL;

	bundles = sp_path_div(resolved, "bundles", NULL);
	destination = sp_path_div(bundles, plan->bundle_id, NULL);

	/*
	 * The id is the fingerprint of the inputs, so an existing directory is
	 * already this exact bundle: validate it and hand it back unchanged.
	 */

	if (sp_fs_exists(destination)) {
		if (!training_bundle_validate_training_bundle(destination, self->store))
			return NULL;

		text = sp_fs_read_text(sp_path_div(destination, "manifest.json", NULL));

		if (!text)
			return NULL;

		manifest = sp_json_loads(text);

		if (sp_err())
			return NULL;

		if (directory)
			*directory = destination;

		return manifest;
	}

	if (sp_fs_mkdir(bundles, 0700, true, true) < 0)
		return NULL;

	/*
	 * Built under a temporary name and renamed at the end, so a bundle
	 * directory never exists in a half-written state.
	 */

	temporary = sp_fs_mkdtemp(sp_cat(".", plan->bundle_id, ".", NULL), NULL, bundles);

	if (!temporary)
		return NULL;

	rc = write_bundle(self, plan, temporary);

	if (rc == 0)
		rc = sp_fs_replace(temporary, destination);

	/* Gone on the success path, where the rename consumed it. */

	state = sp_err_fetch();

	if (sp_fs_exists(temporary) && sp_fs_rmtree(temporary, false) < 0 && state)
		sp_err_clear();

	if (state)
		sp_err_restore(state);

	if (rc < 0 || sp_err())
		return NULL;

	if (!training_bundle_validate_training_bundle(destination, self->store))
		return NULL;

	if (directory)
		*directory = destination;

	return plan->manifest;
}

/**
 * @brief Reads a JSON file of a bundle.
 *
 * @param path  File to read.
 * @return The value; NULL with a pending error (NULL is also a valid null document).
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when it is not JSON.
 */

static sp_val *read_json(const char *path)
{
	char *text = sp_fs_read_text(path);

	if (!text)
		return NULL;

	return sp_json_loads(text);
}

/**
 * @brief Concatenates the list values of two keys of a record.
 *
 * @param record  Record to read.
 * @param first   Key of the first list; absent means empty.
 * @param second  Second list itself; NULL means empty.
 * @return The concatenated list.
 */

static sp_val *joined_messages(const sp_val *record, const char *first, const sp_val *second)
{
	sp_val *messages = spv_list();

	spv_extend(messages, spv_get(record, first));
	spv_extend(messages, second);

	return messages;
}

/**
 * @brief Checks the structure of one bundled conversation.
 *
 * @param messages  Messages ending with the target.
 * @param record    Record supplying the tools.
 * @return 0 when it is well formed, -1 with a pending error.
 * @exception SFTDatasetError when it is not.
 */

static int check_structure(const sp_val *messages, const sp_val *record)
{
	const sp_val *tools = spv_has(record, "tools") ? spv_get(record, "tools") : spv_list();

	return sft_dataset_validate_structure(messages, tools, (int64_t)spv_len(messages) - 1,
					      false);
}

/**
 * @brief Checks every record of one dataset file of a bundle.
 *
 * @param path     Dataset file.
 * @param product  "sft", "unpaired" or "paired".
 * @param counts   Counter of records per product.
 * @return 0 when every record is valid, -1 with a pending error.
 * @exception TrainingBundleError, SFTDatasetError on an invalid record.
 */

static int check_dataset(const char *path, const char *product, sp_val *counts)
{
	char *text = sp_fs_read_text(path);
	struct sp_strv *lines;
	sp_val *record;
	sp_val *messages;
	sp_val *message;
	sp_val *stripped;
	const char *key;
	sp_val *item;
	size_t i;

	if (!text)
		return -1;

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		record = sp_json_loads(lines->items[i]);

		if (sp_err())
			return -1;

		count(counts, product);

		/*
		 * Each product has its own record shape, but all three are held
		 * to the same structural rules the exporters wrote them under.
		 */

		if (strcmp(product, "sft") == 0) {
			if (training_bundle_validate_loss_mask_intent(record) < 0)
				return -1;

			messages = spv_list();

			SPV_LIST_FOREACH(spv_get(record, "messages"), message) {
				stripped = spv_dict();

				SPV_DICT_FOREACH(message, key, item) {
					if (strcmp(key, "train") != 0)
						spv_set(stripped, key, item);
				}

				spv_append(messages, stripped);
			}

			if (check_structure(messages, record) < 0)
				return -1;
		} else if (strcmp(product, "unpaired") == 0) {
			if (check_structure(joined_messages(record, "prompt",
							    spv_get(record, "completion")),
					    record) < 0)
				return -1;

			if (!spv_is_bool(spv_get(record, "label")))
				return SP_RAISE_INT(&TrainingBundleError,
						    "unpaired label is not boolean");
		} else {
			if (check_structure(joined_messages(record, "prompt",
							    spv_get(record, "chosen")),
					    record) < 0 ||
			    check_structure(joined_messages(record, "prompt",
							    spv_get(record, "rejected")),
					    record) < 0)
				return -1;
		}
	}

	return 0;
}

/**
 * @brief Records which split a group or an episode appears in.
 *
 * @param splits  Dict of key to a dict used as a set of splits.
 * @param key     Group or episode identifier.
 * @param split   Split seen.
 */

static void note_split(sp_val *splits, const char *key, const char *split)
{
	sp_val *seen = spv_setdefault(splits, key, spv_dict());

	spv_set(seen, split ? split : "None", spv_bool(true));
}

/**
 * @brief Tells whether any group or episode appears in more than one split.
 *
 * @param splits  Dict filled by note_split().
 * @return true on leakage.
 */

static bool leaks(const sp_val *splits)
{
	const char *key;
	sp_val *seen;

	SPV_DICT_FOREACH(splits, key, seen) {
		(void)key;

		if (spv_len(seen) > 1)
			return true;
	}

	return false;
}

/**
 * @brief Rebuilds the frozen samples from the originating store and compares them.
 *
 * @param store     Store the bundle was frozen from.
 * @param snapshot  Frozen snapshot of the manifest.
 * @return 0 when the bundle still describes the store, -1 with a pending error.
 * @exception TrainingBundleError on any difference.
 */

static int check_sources(struct training_store *store, const sp_val *snapshot)
{
	struct split_configuration *split = split_configuration_new();
	struct sft_export_configuration *sft_configuration;
	struct preference_configuration *pref_configuration;
	struct sft_dataset_builder *sft_builder;
	struct preference_dataset_builder *pref_builder;
	struct sft_build_result *sft_build;
	struct preference_build_result *preference;
	sp_val *available[3];
	static const char *const fields[] = { "sft_samples", "unpaired_samples", "paired_samples" };
	const sp_val *checksums = need(snapshot, "source_episode_checksums");
	const sp_val *split_raw;
	const struct sft_sample *sample;
	const struct outcome_preference_sample *outcome;
	const struct preference_candidate *pair;
	const char *key;
	sp_val *value;
	char *current;
	size_t i;

	if (!checksums && sp_err())
		return -1;

	SPV_DICT_FOREACH(checksums, key, value) {
		current = sp_fs_read_text(sp_path_div(store->episodes, sp_cat(key, ".sha256", NULL),
						      NULL));

		if (!current)
			return -1;

		if (!spv_eq(spv_str(sp_strip(current)), value))
			return SP_RAISE_INT(&TrainingBundleError,
					    "source episode checksum mismatch");
	}

	split_raw = need(snapshot, "split_policy");

	need(split_raw, "train");
	need(split_raw, "validation");
	need(split_raw, "test");

	if (sp_err())
		return -1;

	split->train = spv_as_int(spv_get(split_raw, "train"), 0);
	split->validation = spv_as_int(spv_get(split_raw, "validation"), 0);
	split->test = spv_as_int(spv_get(split_raw, "test"), 0);

	if (split_configuration_validate(split) < 0)
		return -1;

	sft_configuration = sft_export_configuration_new();
	sft_configuration->split = split;
	sft_builder = sft_dataset_builder_new(store, sft_configuration, NULL, NULL);

	if (!sft_builder)
		return -1;

	sft_build = sft_dataset_builder_build(sft_builder);

	if (!sft_build)
		return -1;

	pref_configuration = preference_configuration_new();
	pref_configuration->split = split;
	pref_builder = preference_dataset_builder_new(store, pref_configuration, NULL, NULL);

	if (!pref_builder)
		return -1;

	preference = preference_dataset_builder_build(pref_builder);

	if (!preference)
		return -1;

	for (i = 0; i < 3; i++)
		available[i] = spv_dict();

	for (i = 0; i < sft_build->samples->len; i++) {
		sample = static_cast<const struct sft_sample*>(sft_build->samples->items[i]);
		spv_set_str(available[0], sample->sample_id,
			    sft_dataset_hash(sft_sample_to_val(sample)));
	}

	for (i = 0; i < preference->unpaired->len; i++) {
		outcome = static_cast<const struct outcome_preference_sample*>(preference->unpaired->items[i]);
		spv_set_str(available[1], outcome->sample_id,
			    sft_dataset_hash(outcome_preference_sample_to_val(outcome)));
	}

	for (i = 0; i < preference->paired->len; i++) {
		pair = static_cast<const struct preference_candidate*>(preference->paired->items[i]);
		spv_set_str(available[2], pair->preference_id,
			    sft_dataset_hash(preference_candidate_to_val(pair)));
	}

	for (i = 0; i < 3; i++) {
		const sp_val *frozen = need(snapshot, fields[i]);

		if (!frozen && sp_err())
			return -1;

		SPV_DICT_FOREACH(frozen, key, value) {
			if (!need(value, "checksum") && sp_err())
				return -1;

			if (!spv_eq(spv_get(available[i], key), spv_get(value, "checksum")))
				return SP_RAISE_INT(&TrainingBundleError,
						    "frozen source sample checksum mismatch");
		}
	}

	return 0;
}

/**
 * @brief Gives the readiness level of one stage of readiness.json.
 *
 * @param readiness  Parsed readiness.json.
 * @param stage      Stage key.
 * @return The level value; NULL with KeyError pending when it is missing.
 */

static const sp_val *stage_level(const sp_val *readiness, const char *stage)
{
	const sp_val *value = need(readiness, stage);

	if (!value && sp_err())
		return NULL;

	return need(value, "level");
}

/**
 * @brief Verifies a bundle directory end to end.
 *
 * Checks the required files, every checksum, the agreement of manifest and
 * checksum list, the structure and masking of every record, split leakage,
 * forbidden origins, and that configurations match the readiness verdict.
 * Given the originating store, the frozen samples are rebuilt from it and
 * compared.
 *
 * @param bundle  Bundle directory.
 * @param store   Store the bundle was frozen from; NULL skips the source checks.
 * @return The manifest dict; NULL with a pending error on failure.
 * @exception TrainingBundleError naming the first inconsistency found.
 * @exception SFTDatasetError when a record is structurally invalid.
 * @exception KeyError when a manifest, snapshot or readiness entry is missing.
 * @exception ValueError when a line of the checksum list is malformed.
 * @exception OSError when a file cannot be read.
 * @exception JSONDecodeError when a JSON file is malformed.
 */

sp_val *training_bundle_validate_training_bundle(const char *bundle, struct training_store *store)
{
	static const char *const required[] = {
		"manifest.json", "readiness.json", "readiness.md", "governance.json",
		"evaluation-plan.json", "RUNBOOK.md", "checksums.sha256",
	};
	static const char *const products[] = { "sft", "unpaired", "paired" };
	static const char *const fields[] = { "sft_samples", "unpaired_samples", "paired_samples" };
	static const char *const splits[] = { "train", "validation", "test" };
	static const char *const episode_keys[] = {
		"episode_id", "chosen_episode_id", "rejected_episode_id",
	};
	const char *not_ready = readiness_level_str(READINESS_LEVEL_NOT_READY);
	struct sp_strv *lines;
	struct sp_bytes *bytes;
	char *root = sp_path_resolve(bundle, false);
	char *text;
	char *digest;
	char *relative;
	char *path;
	char *sft_config;
	const char *key;
	sp_val *manifest;
	sp_val *listed = spv_dict();
	sp_val *expected_checksums;
	sp_val *counts = spv_dict();
	sp_val *manifest_counts;
	sp_val *nonzero = spv_dict();
	sp_val *group_splits = spv_dict();
	sp_val *episode_splits = spv_dict();
	sp_val *snapshot;
	sp_val *frozen;
	sp_val *value;
	sp_val *governance;
	sp_val *allowed;
	sp_val *readiness;
	const sp_val *level;
	struct source_model_profile *model;
	size_t i;
	size_t k;

	if (!root)
		return NULL;

	for (i = 0; i < SP_ARRAY_LEN(required); i++) {
		if (!sp_fs_is_file(sp_path_div(root, required[i], NULL)))
			return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "bundle omits required files"));
	}

	manifest = read_json(sp_path_div(root, "manifest.json", NULL));

	if (sp_err())
		return NULL;

	if (!spv_eq(spv_get(manifest, "schema_version"),
		    spv_int(TRAINING_BUNDLE_BUNDLE_SCHEMA_VERSION)))
		return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "unsupported bundle schema"));

	value = need(manifest, "source_model");

	if (sp_err())
		return NULL;

	model = source_model_profile_from_val(value);

	if (!model || source_model_profile_validate(model) < 0)
		return NULL;

	/*
	 * Every file is re-hashed against the checksum list, and the path is
	 * confined to the bundle so a crafted row cannot reach outside it.
	 */

	text = sp_fs_read_text(sp_path_div(root, "checksums.sha256", NULL));

	if (!text)
		return NULL;

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		if (!sp_partition(lines->items[i], "  ", &digest, &relative))
			return static_cast<sp_val*>(sp_raise(&ValueError,
					"not enough values to unpack (expected 2, got 1)"));

		path = sp_path_resolve(sp_path_div(root, relative, NULL), false);

		if (!path)
			return NULL;

		if (!sp_path_is_relative_to(path, root) || strcmp(path, root) == 0 ||
		    !sp_fs_is_file(path))
			return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "checksum references invalid file"));

		bytes = sp_fs_read_bytes(path);

		if (!bytes)
			return NULL;

		if (strcmp(sp_sha256_hex_bytes(bytes->data, bytes->len), digest) != 0)
			return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "bundle checksum mismatch: %s",
					relative));

		spv_set_str(listed, relative, digest);
	}

	/*
	 * The checksum file and the manifest are independent records of the
	 * same bytes, so they are also checked against each other.
	 */

	expected_checksums = spv_dict();

	need(manifest, "dataset_checksums");
	need(manifest, "config_checksums");

	if (sp_err())
		return NULL;

	spv_update(expected_checksums, spv_get(manifest, "dataset_checksums"));
	spv_update(expected_checksums, spv_get(manifest, "config_checksums"));

	SPV_DICT_FOREACH(expected_checksums, key, value) {
		if (!spv_eq(spv_get(listed, key), value))
			return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "manifest checksum mismatch: %s",
					key));
	}

	snapshot = need(manifest, "frozen_snapshot");

	if (sp_err())
		return NULL;

	for (k = 0; k < SP_ARRAY_LEN(products); k++) {
		for (i = 0; i < SP_ARRAY_LEN(splits); i++) {
			path = sp_path_div(root, "datasets", products[k],
					   sp_cat(splits[i], ".jsonl", NULL), NULL);

			if (!sp_fs_is_file(path))
				return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "bundle omits dataset split"));

			if (check_dataset(path, products[k], counts) < 0)
				return NULL;
		}

		/*
		 * Which splits each group and each source episode appear in;
		 * anything landing in more than one is leakage, checked below.
		 */

		frozen = need(snapshot, fields[k]);

		if (sp_err())
			return NULL;

		SPV_DICT_FOREACH(frozen, key, value) {
			const sp_val *group = need(value, "split_group_id");
			const sp_val *split = need(value, "split");
			size_t e;

			if (sp_err())
				return NULL;

			note_split(group_splits, spv_to_str(group), spv_to_str(split));

			for (e = 0; e < SP_ARRAY_LEN(episode_keys); e++) {
				if (spv_truthy(spv_get(value, episode_keys[e])))
					note_split(episode_splits,
						   spv_to_str(spv_get(value, episode_keys[e])),
						   spv_to_str(split));
			}
		}
	}

	/*
	 * Empty products are absent from the manifest counts, so a mismatch is
	 * re-checked per product to name the one that actually disagrees.
	 */

	manifest_counts = need(manifest, "dataset_counts");

	if (sp_err())
		return NULL;

	SPV_DICT_FOREACH(manifest_counts, key, value) {
		if (spv_truthy(value))
			spv_set(nonzero, key, value);
	}

	if (!spv_eq(counts, nonzero)) {
		SPV_DICT_FOREACH(manifest_counts, key, value) {
			if (!spv_eq(spv_int(spv_get_int(counts, key, 0)), value))
				return static_cast<sp_val*>(sp_raise(&TrainingBundleError,
						"dataset counts disagree with manifest"));
		}
	}

	if (leaks(group_splits))
		return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "split-group leakage across datasets"));

	if (leaks(episode_splits))
		return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "source episode leakage across datasets"));

	/*
	 * Evaluation and synthetic data may be preprocessed but never trained
	 * on, so their presence is only tolerated in a bundle declared
	 * smoke-test-only.
	 */

	governance = read_json(sp_path_div(root, "governance.json", NULL));

	if (sp_err())
		return NULL;

	value = need(governance, "policy");
	allowed = value ? need(value, "allowed_origins") : NULL;

	if (sp_err())
		return NULL;

	if ((spv_contains_str(allowed, data_origin_str(DATA_ORIGIN_BENCHMARK)) ||
	     spv_contains_str(allowed, data_origin_str(DATA_ORIGIN_TEST_FIXTURE)) ||
	     spv_contains_str(allowed, data_origin_str(DATA_ORIGIN_SYNTHETIC))) &&
	    !spv_truthy(spv_get(manifest, "smoke_test_only")))
		return static_cast<sp_val*>(sp_raise(&TrainingBundleError,
				"evaluation/synthetic origin enabled in real bundle"));

	/*
	 * Given the originating store, the frozen samples are rebuilt from it
	 * and compared: this is what proves the bundle still describes that
	 * store.
	 */

	if (store && check_sources(store, snapshot) < 0)
		return NULL;

	/*
	 * Config presence must match the readiness verdict in both directions:
	 * a not-ready stage carries no config, and a ready one must carry a
	 * usable config that actually points at this bundle's masked data.
	 */

	readiness = read_json(sp_path_div(root, "readiness.json", NULL));

	if (sp_err())
		return NULL;

	path = sp_path_div(root, "configs/axolotl-sft.yml", NULL);
	level = stage_level(readiness, "sft");

	if (sp_err())
		return NULL;

	if (spv_eq(level, spv_str(not_ready))) {
		if (sp_fs_exists(path))
			return static_cast<sp_val*>(sp_raise(&TrainingBundleError,
					"SFT config active while stage is not ready"));
	} else {
		if (!sp_fs_is_file(path))
			return static_cast<sp_val*>(sp_raise(&TrainingBundleError, "ready SFT stage omits config"));

		sft_config = sp_fs_read_text(path);

		if (!sft_config)
			return NULL;

		if (!sp_contains(sft_config, "datasets/sft/train.jsonl") ||
		    !sp_contains(sft_config, "message_field_training: train"))
			return static_cast<sp_val*>(sp_raise(&TrainingBundleError,
					"SFT config does not reference masked bundle data"));
	}

	level = stage_level(readiness, "unpaired_preference");

	if (sp_err())
		return NULL;

	if (spv_eq(level, spv_str(not_ready)) &&
	    sp_fs_exists(sp_path_div(root, "configs/axolotl-kto.yml", NULL)))
		return static_cast<sp_val*>(sp_raise(&TrainingBundleError,
				"preference config active while stage is not ready"));

	level = stage_level(readiness, "paired_preference");

	if (sp_err())
		return NULL;

	if (spv_eq(level, spv_str(not_ready)) &&
	    sp_fs_exists(sp_path_div(root, "configs/axolotl-dpo.yml", NULL)))
		return static_cast<sp_val*>(sp_raise(&TrainingBundleError,
				"preference config active while stage is not ready"));

	return manifest;
}
