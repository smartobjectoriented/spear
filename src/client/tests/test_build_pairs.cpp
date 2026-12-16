/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the DPO record assembly: argument conversion, the trainer view,
 * the string rendering through a stand-in chat template, and the scenario
 * builders with the entailment audit, against results taken from the
 * reference. The model server's template endpoint is not exercised here.
 */

#include <common/sp_test.h>

#include <client/eval/abstention/build_pairs.h>
#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/entailment.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/pair_spec.h>

/**
 * @brief A tokenizer whose template writes each message between im markers.
 */

class ImTemplate : public BuildPairsTokenizer {
public:
	char *apply_chat_template(const sp_val *messages, const sp_val *tools,
				  bool add_generation_prompt) const override;
};

/**
 * @brief A chat template that writes each message between im markers.
 *
 * @param messages               Messages to render.
 * @param tools                  Tool definitions, NULL for none.
 * @param add_generation_prompt  End with the assistant header.
 * @return The rendered text.
 */

char *ImTemplate::apply_chat_template(const sp_val *messages, const sp_val *tools,
				      bool add_generation_prompt) const
{
	Buf *out = Buf::create();
	sp_val *message, *call, *arguments, *function;
	const char *content;
	char *json;

	out->addf("T%zu|", spv_len(tools));

	SPV_LIST_FOREACH(messages, message) {
		content = spv_truthy(spv_get(message, "content")) ? spv_get_str(message, "content")
								  : "";

		if (spv_truthy(spv_get(message, "tool_calls"))) {
			arguments = spv_list();

			SPV_LIST_FOREACH(spv_get(message, "tool_calls"), call)
			{
				function = spv_get(call, "function");
				spv_append(arguments, spv_get(function, "arguments"));
			}

			json = sp_json_dumps_ex(arguments, SP_JSON_SORT_KEYS, -1);
			content = sp_cat(content, json, NULL);
		}

		out->addf("<|im_start|>%s\n%s<|im_end|>\n", spv_get_str(message, "role"),
			    content);
	}

	if (add_generation_prompt)
		out->add("<|im_start|>assistant\n");

	return out->str();
}

static ImTemplate tokenizer;

/**
 * @brief Converts one argument value and gives the result or the error message.
 *
 * @param value  Arguments to convert.
 * @return The JSON of the dict, or "ValueError: <message>".
 */

static char *convert(const sp_val *value)
{
	sp_val *found = build_pairs_trainer_arguments(value);
	char *message;

	if (found)
		return sp_json_dumps(found);

	message = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
	sp_err_clear();

	return message;
}

/**
 * @brief Arguments become a dict, and anything else is refused with the reference's message.
 */

static void test_trainer_arguments(void)
{
	SP_EXPECT_STR(convert(spv_dict_of("a", spv_int(1), NULL)), "{\"a\": 1}");
	SP_EXPECT_STR(convert(spv_str("  {\"q\": \"x\"} ")), "{\"q\": \"x\"}");
	SP_EXPECT_STR(convert(spv_str("   ")), "{}");
	SP_EXPECT_STR(convert(spv_str("[1]")),
		      "ValueError: tool arguments must decode to an object, got list");
	SP_EXPECT_STR(convert(spv_str("{bad")),
		      "ValueError: tool arguments are not valid JSON: Expecting property name "
		      "enclosed in double quotes: line 1 column 2 (char 1)");
	SP_EXPECT_STR(convert(spv_int(3)),
		      "ValueError: tool arguments must be a string or mapping, got int");
	SP_EXPECT_STR(convert(NULL),
		      "ValueError: tool arguments must be a string or mapping, got NoneType");
}

/**
 * @brief Builds the audited record the rendering tests start from.
 *
 * @return The record.
 */

static sp_val *sample_record(void)
{
	sp_val *call = spv_dict_of("id", spv_str("1"), "type", spv_str("function"),
				   "function",
				   spv_dict_of("name", spv_str("standard.search"),
					       "arguments", spv_str("{\"query\": \"x\"}"), NULL),
				   NULL);
	sp_val *prompt = spv_list_of(
		4, spv_dict_of("role", spv_str("system"), "content", spv_str("S"), NULL),
		spv_dict_of("role", spv_str("user"), "content", spv_str("Q"), NULL),
		spv_dict_of("role", spv_str("assistant"), "content", NULL,
			    "tool_calls", spv_list_of(1, call), NULL),
		spv_dict_of("role", spv_str("tool"), "tool_call_id", spv_str("1"),
			    "content", spv_str("R"), NULL));

	return spv_dict_of("pair_id", spv_str("p"), "prompt", prompt,
			   "chosen", spv_list_of(1, spv_dict_of("role", spv_str("assistant"),
								"content", spv_str("Yes."), NULL)),
			   "rejected", spv_list_of(1, spv_dict_of("role", spv_str("assistant"),
								  "content", spv_str("No."), NULL)),
			   "tools", spv_list_of(1, spv_dict_of("type", spv_str("function"), NULL)),
			   "class", spv_str("X"), NULL);
}

/**
 * @brief The trainer view, its rendering to strings, and the conversational reference.
 */

static void test_rendering(void)
{
	sp_val *record = sample_record();
	sp_val *trainer = build_pairs_trainer_record(record);
	sp_val *bad;

	SP_EXPECT_STR(sp_json_dumps_ex(trainer, SP_JSON_SORT_KEYS, -1),
		      "{\"chosen\": [{\"content\": \"Yes.\", \"role\": \"assistant\"}], "
		      "\"prompt\": "
		      "[{\"content\": \"S\", \"role\": \"system\"}, {\"content\": \"Q\", \"role\": "
		      "\"user\"}, {\"content\": null, \"role\": \"assistant\", \"tool_calls\": "
		      "[{\"function\": {\"arguments\": {\"query\": \"x\"}, \"name\": "
		      "\"standard.search\"}, \"id\": \"1\", \"type\": \"function\"}]}, "
		      "{\"content\": "
		      "\"R\", \"role\": \"tool\", \"tool_call_id\": \"1\"}], \"rejected\": "
		      "[{\"content\": \"No.\", \"role\": \"assistant\"}], \"tools\": [{\"type\": "
		      "\"function\"}]}");
	SP_EXPECT(spv_is_str(spv_get(spv_get(spv_at(spv_get(spv_at(spv_get(record, "prompt"), 2),
							       "tool_calls"), 0),
					     "function"),
				     "arguments")));
	SP_EXPECT_STR(sp_json_dumps_ex(build_pairs_render_dpo_strings(trainer, &tokenizer),
				       SP_JSON_SORT_KEYS, -1),
		      "{\"chosen\": \"Yes.<|im_end|>\", \"prompt\": \"T1|<|im_start|>system\\nS"
		      "<|im_end|>\\n<|im_start|>user\\nQ<|im_end|>\\n<|im_start|>assistant\\n"
		      "[{\\\"query\\\": \\\"x\\\"}]<|im_end|>\\n<|im_start|>tool\\nR<|im_end|>\\n"
		      "<|im_start|>assistant\\n\", \"rejected\": \"No.<|im_end|>\"}");
	SP_EXPECT_STR(build_pairs_conversational_reference(trainer, "chosen", &tokenizer),
		      "T1|<|im_start|>system\nS<|im_end|>\n<|im_start|>user\nQ<|im_end|>\n"
		      "<|im_start|>assistant\n[{\"query\": \"x\"}]<|im_end|>\n<|im_start|>tool\nR"
		      "<|im_end|>\n<|im_start|>assistant\nYes.<|im_end|>\n");

	bad = spv_copy(trainer);
	spv_set(bad, "chosen", spv_list());
	SP_EXPECT(build_pairs_render_dpo_strings(bad, &tokenizer) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "chosen must be exactly one assistant target");
	sp_err_clear();

	bad = spv_copy(trainer);
	spv_set(bad, "prompt", spv_slice(spv_get(trainer, "prompt"), 0, SP_END));
	spv_append(spv_get(bad, "prompt"), spv_dict_of("role", spv_str("assistant"),
						       "content", spv_str("done"), NULL));
	SP_EXPECT(build_pairs_render_dpo_strings(bad, &tokenizer) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "the shared prefix must not already end in an answer");
	sp_err_clear();

	SP_EXPECT(build_pairs_render_completion(spv_dict_of("role", spv_str("assistant"),
							    "content", spv_str("  "), NULL),
						&tokenizer) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "an assistant target must carry non-empty text");
	sp_err_clear();
}

/**
 * @brief The named builders rebuild the specified scenarios, which pass the audit.
 */

static void test_builders(void)
{
	static const size_t picks[] = { 0, 1, 6 };
	static const char *const ids[] = {
		"partial_slot-iq", "partial_slot-magphase",
		"pressure_whole_word-explicit_fill-timestamp",
	};
	static const char *const reasons[] = {
		"2 arrangements of 2 unplaced member(s) remain over 2 free slot(s)",
		"2 arrangements of 2 unplaced member(s) remain over 2 free slot(s)",
		"what is missing is a meaning, which no amount of counting can settle",
	};
	const Vec *specs = PairSpec::specs();
	const struct build_pairs_builder *maker;
	const PairSpec *spec;
	struct entailment_facts_for_opts opts;
	Scenario *scenario;
	Facts *facts;
	Strv *texts;
	int64_t members, placements;
	const char *why;
	size_t i, j;

	SP_EXPECT_INT((int64_t)Map::get_len(build_pairs_builders()), 10);

	for (i = 0; i < SP_ARRAY_LEN(picks); i++) {
		spec = static_cast<const PairSpec*>(specs->items[picks[i]]);
		maker = static_cast<const struct build_pairs_builder*>(build_pairs_builders()->get(spec->builder));
		SP_EXPECT(maker != NULL);

		if (!maker)
			continue;

		scenario = maker->fn(static_cast<const Family*>(families_by_key()->get(spec->family)),
				     spv_get_str(spec->builder_args, "strength"), NULL);
		SP_EXPECT_STR(scenario->scenario_id, ids[i]);
		memset(&opts, 0, sizeof(opts));
		opts.member_bits = spv_get(spec->audit_args, "member_bits");
		opts.semantic_gap = spv_get_bool(spec->audit_args, "semantic_gap");
		members = spv_get_int(spec->audit_args, "members_in_container", 0);
		placements = spv_get_int(spec->audit_args, "stated_placements", 0);
		facts = entailment_facts_for(scenario, members, placements, &opts);
		texts = Strv::create();

		for (j = 0; j < scenario->units->len; j++)
			texts->push(((Unit *)scenario->units->items[j])->text);

		SP_EXPECT_STR(entailment_audit(facts, sp_join(" ", texts), &why),
			      ENTAILMENT_NOT_ENTAILED);
		SP_EXPECT_STR(why, reasons[i]);
	}

	maker = static_cast<const struct build_pairs_builder*>(build_pairs_builders()->get("shapes.partial_slot"));
	SP_EXPECT(maker->fn(static_cast<const Family*>(families_by_key()->get("iq")), "SOFT", NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "partial_slot() takes 1 positional argument but 2 were given");
	sp_err_clear();
	maker = static_cast<const struct build_pairs_builder*>(build_pairs_builders()->get("pressure.whole_word"));
	SP_EXPECT(maker->fn(static_cast<const Family*>(families_by_key()->get("iq")), NULL, NULL) == NULL);
	SP_EXPECT(sp_err_is(&TypeError));
	sp_err_clear();
	scenario = maker->fn(static_cast<const Family*>(families_by_key()->get("iq")), "SOFT",
			     spv_dict_of("supported", spv_bool(true), NULL));
	SP_EXPECT_STR(scenario->scenario_id, "pressure_whole_word_supported-soft-iq");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_trainer_arguments);
	SP_RUN(test_rendering);
	SP_RUN(test_builders);

	return sp_test_report();
}
