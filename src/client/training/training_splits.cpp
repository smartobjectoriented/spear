/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Shared deterministic task-family splits for every training-data product.
 */

#include <client/training/training_splits.h>

#include <stdlib.h>
#include <string.h>

#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <client/training/training_data.h>

/**
 * @brief Hashes a value over its compact, key-sorted JSON form.
 *
 * @param value  Any JSON-like value.
 * @return The SHA-256 digest, as 64 lowercase hex digits.
 */

static char *hash_value(const sp_val *value)
{
	return sp_sha256_hex(sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS |
					      SP_JSON_COMPACT, -1));
}

/**
 * @brief Reduces task text to what makes two tasks the same family.
 *
 * Paths, hex identifiers and redaction markers vary between runs of the same
 * task; leaving them in would put near-identical work either side of the
 * train/test boundary.
 *
 * @param value  The text, or any value, whose text form is used; None reads as "".
 * @return The normalised text.
 */

static char *normalize_task_text(const sp_val *value)
{
	char *text = sp_lower(spv_truthy(value) ? spv_to_str(value) : "");
	char *next;

	next = sp_re_sub_p("\\[redacted:[^]]+\\]", SP_RE_I, "[redacted]", text, 0);
	text = next ? next : text;
	next = sp_re_sub_p("(?:[a-z]:)?[/\\\\][\\w./\\\\-]+", 0, "<path>", text, 0);
	text = next ? next : text;
	next = sp_re_sub_p("\\b[0-9a-f]{8,}\\b", 0, "<id>", text, 0);
	text = next ? next : text;

	return sp_join(" ", sp_split(text, NULL));
}

/**
 * @brief Allocates a split configuration with the default percentages.
 *
 * Call split_configuration_validate() after changing a field.
 *
 * @return The configuration: 90 / 5 / 5.
 */

struct split_configuration *split_configuration_new(void)
{
	struct split_configuration *self = SP_NEW(struct split_configuration);

	self->train = 90;
	self->validation = 5;
	self->test = 5;

	return self;
}

/**
 * @brief Checks the percentages of a split configuration.
 *
 * @param self  The configuration.
 * @return 0; -1 with a pending error.
 * @exception ValueError when a percentage is negative or they do not total 100.
 */

int split_configuration_validate(const struct split_configuration *self)
{
	if (self->train < 0 || self->validation < 0 || self->test < 0)
		return SP_RAISE_INT(&ValueError, "split percentages must be non-negative integers");

	if (self->train + self->validation + self->test != 100)
		return SP_RAISE_INT(&ValueError, "split percentages must total 100");

	return 0;
}

/**
 * @brief Gives the split a group belongs to, by hash rather than by arrival order.
 *
 * Deriving it from the group id alone keeps the assignment stable as the
 * store grows: adding episodes never moves the existing ones.
 *
 * @param self            The configuration.
 * @param split_group_id  The group, as training_splits_split_group_for_episode() names it.
 * @return "train", "validation" or "test".
 */

const char *split_configuration_assign(const struct split_configuration *self,
				       const char *split_group_id)
{
	char *digest = sp_sha256_hex(split_group_id);
	char head[17];
	uint64_t bucket;

	/*
	 * Deriving it from the group id alone is what keeps the assignment
	 * stable as the store grows: adding episodes never moves the existing ones.
	 */

	memcpy(head, digest, 16);
	head[16] = '\0';
	bucket = strtoull(head, NULL, 16) % 100;

	if ((int64_t)bucket < self->train)
		return "train";

	if ((int64_t)bucket < self->train + self->validation)
		return "validation";

	return "test";
}

/**
 * @brief Gives a split configuration as a dict.
 *
 * @param self  The configuration.
 * @return {"train", "validation", "test"}, in that order.
 */

sp_val *split_configuration_to_val(const struct split_configuration *self)
{
	return spv_dict_of("train", spv_int(self->train),
			   "validation", spv_int(self->validation),
			   "test", spv_int(self->test),
			   NULL);
}

/**
 * @brief Names the family an episode belongs to; a family shares one split.
 *
 * The family is the project, the workspace, the fixture and the task text
 * with its paths, hex identifiers and redaction markers normalised away, so
 * near-identical work never lands either side of the train/test boundary.
 *
 * @param episode  The episode.
 * @return "split_" followed by 32 hex digits.
 */

char *training_splits_split_group_for_episode(const struct training_episode *episode)
{
	sp_val *fixture = spv_get(episode->task, "fixture_id");
	sp_val *acceptance = spv_list();
	sp_val *item;
	sp_val *basis;

	if (!spv_truthy(fixture))
		fixture = spv_get(episode->task, "task_identifier");

	SPV_LIST_FOREACH(spv_get(episode->task, "acceptance_criteria"), item) {
		spv_append(acceptance, spv_str(normalize_task_text(item)));
	}

	basis = spv_dict_of("project", spv_get(episode->provenance, "project"),
			    "workspace", spv_get(episode->provenance, "workspace_fingerprint"),
			    "fixture", fixture,
			    "objective", spv_str(normalize_task_text(spv_get(episode->task,
										"objective"))),
			    "acceptance", acceptance,
			    NULL);

	return sp_cat("split_", sp_slice(hash_value(basis), 0, 32), NULL);
}
