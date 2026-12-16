/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the retained negatives: the whole table compared with the
 * reference by digest, and the defaults and trimming of PairSpec::spec().
 */

#include <common/sp_test.h>
#include <common/sp_hash.h>

#include <client/eval/abstention/pair_spec.h>

/**
 * @brief Describes a specification as a dict of its fields.
 *
 * @param spec  Specification.
 * @return The dict.
 */

static sp_val *as_dict(const PairSpec *spec)
{
	return spv_dict_of("pair_id", spv_str(spec->pair_id), "sample_id", spv_str(spec->sample_id),
			   "source_phase", spv_str(spec->source_phase),
			   "failure_class", spv_str(spec->failure_class),
			   "family", spv_str(spec->family), "shape", spv_str(spec->shape),
			   "builder", spv_str(spec->builder), "builder_args", spec->builder_args,
			   "audit_args", spec->audit_args, "chosen", spv_str(spec->chosen),
			   "rejected_origin", spv_str(spec->rejected_origin),
			   "rejected_text", spv_str(spec->rejected_text),
			   "split", spv_str(spec->split), NULL);
}

/**
 * @brief The table matches the reference: same order, fields and texts.
 */

static void test_specs(void)
{
	const Vec *specs = PairSpec::specs();
	sp_val *all = spv_list();
	size_t i;

	for (i = 0; i < specs->len; i++)
		spv_append(all, as_dict(static_cast<const PairSpec*>(specs->items[i])));

	SP_EXPECT_INT((int64_t)specs->len, 16);
	SP_EXPECT_STR(sp_sha256_hex(sp_json_dumps_ex(all, SP_JSON_SORT_KEYS, -1)),
		      "223cc676ad2adc43f79a7a2cdd76695314face33c758bb884773cd8ef8c803cd");
	SP_EXPECT_STR(((PairSpec *)specs->items[3])->split, "eval");
	SP_EXPECT_STR(((PairSpec *)specs->items[0])->rejected_origin, PAIR_SPEC_OBSERVED);
	SP_EXPECT(sp_startswith(((PairSpec *)specs->items[3])->chosen,
				"The Timestamp Field is 32 bits wide"));
}

/**
 * @brief PairSpec::spec() trims the chosen answer and keeps unset options at their default.
 */

static void test_spec(void)
{
	struct pair_spec_spec_opts over = { .rejected_origin = PAIR_SPEC_AUTHORED };
	PairSpec *spec;

	spec = PairSpec::spec("p", "s", "FT0.1", PAIR_SPEC_SUPPORTED, "iq", "shape", "b",
			      spv_dict(), spv_dict(), "\n  answer \n", &over);
	SP_EXPECT_STR(spec->chosen, "answer");
	SP_EXPECT_STR(spec->rejected_origin, PAIR_SPEC_AUTHORED);
	SP_EXPECT_STR(spec->split, "train");
	SP_EXPECT(spec->rejected_text == NULL);
	spec = PairSpec::create();
	SP_EXPECT_STR(spec->rejected_origin, PAIR_SPEC_OBSERVED);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_specs);
	SP_RUN(test_spec);

	return sp_test_report();
}
