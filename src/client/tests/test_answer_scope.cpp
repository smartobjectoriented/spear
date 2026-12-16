/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the answer scope of a turn: the expected values are those of the
 * reference implementation on the same inputs.
 */

#include <client/models/model_backend.h>
#include <client/task/classification/answer_scope.h>
#include <common/sp_test.h>

/**
 * @brief Builds a conversation message of one or two text blocks.
 *
 * @param role         "user" or "assistant".
 * @param authored_by  "operator" or "harness".
 * @param first        Text of the first block.
 * @param second       Text of a second block, or NULL.
 * @return The message.
 */

static ConversationMessage *message(const char *role, const char *authored_by,
					    const char *first, const char *second)
{
	Vec *content = Vec::create();

	content->push(TextBlock::create(first));

	if (second)
		content->push(TextBlock::create(second));

	return ConversationMessage::create(role, content, authored_by);
}

/**
 * @brief answer_scope_of() on subjects named, pointed at and left out.
 */

static void test_of(void)
{
	SP_EXPECT_STR(answer_scope_of("does that comply with the standard?", "IMPLEMENTATION",
				      false, false), "MIXED");
	SP_EXPECT_STR(answer_scope_of("What does clause 5 say?", NULL, false, false), "NORMATIVE");
	SP_EXPECT_STR(answer_scope_of("fix main.c", NULL, false, false), "IMPLEMENTATION");
	SP_EXPECT_STR(answer_scope_of("hello", NULL, true, false), "NORMATIVE");
	SP_EXPECT_STR(answer_scope_of("hello", NULL, false, true), "IMPLEMENTATION");
	SP_EXPECT_STR(answer_scope_of("improve yourself", NULL, false, false), "GENERAL");
	SP_EXPECT_STR(answer_scope_of("and what about its error handling", "NORMATIVE", false,
				      false), "NORMATIVE");
	SP_EXPECT_STR(answer_scope_of("Look at foo() please", NULL, false, false), "IMPLEMENTATION");
	SP_EXPECT_STR(answer_scope_of("Is it compliant?", "MIXED", true, false), "MIXED");
	SP_EXPECT_STR(answer_scope_of("améliorer toi-même", NULL, false, false), "GENERAL");
	SP_EXPECT_STR(answer_scope_of("Check board.dts against the spec", NULL, false, false),
		      "MIXED");
	SP_EXPECT(!answer_scope_self_contained("does it work?"));
	SP_EXPECT(!answer_scope_self_contained("  It is fine"));
	SP_EXPECT(answer_scope_self_contained("Iterate"));
	SP_EXPECT_STR(answer_scope_spoken_part("a\n\n[Tools executed during this turn]\nb"), "a");
}

/**
 * @brief answer_scope_carried() elides the code exchanges of a normative turn.
 */

static void test_carried(void)
{
	sp_val *history = spv_list_of(
		4,
		spv_dict_of("role", spv_str("user"), "content",
			    spv_str("Fix main.c please\n\n[Tools executed during this turn: ls]\nout"),
			    NULL),
		spv_dict_of("role", spv_str("assistant"), "content",
			    spv_str("Done, main() changed"), NULL),
		spv_dict_of("role", spv_str("user"), "content",
			    spv_str("What does clause 4 require?\n\n[Tools executed during this "
				    "turn: x]"),
			    NULL),
		spv_dict_of("role", spv_str("assistant"), "content", spv_str("It requires X"),
			    NULL));

	SP_EXPECT_STR(sp_json_dumps(answer_scope_carried(history, "NORMATIVE", true, true)),
		      "[{\"role\": \"user\", \"content\": \"[an earlier turn about this project's "
		      "own code]\"}, {\"role\": \"assistant\", \"content\": \"[the answer to it, not "
		      "repeated here: it described this project's code and is not evidence about "
		      "the document]\"}, {\"role\": \"user\", \"content\": \"What does clause 4 "
		      "require?\"}, {\"role\": \"assistant\", \"content\": \"It requires X\"}]");
	SP_EXPECT_STR(sp_json_dumps(answer_scope_carried(history, "NORMATIVE", true, false)),
		      sp_json_dumps(history));
}

/**
 * @brief answer_scope_operator_messages() and the prior scope.
 */

static void test_conversation(void)
{
	Vec *conversation = Vec::create();

	conversation->push(message("user", NULL, "fix main.c", NULL));
	conversation->push(message("assistant", NULL, "ok", NULL));
	conversation->push(message("user", "harness", "nudge", NULL));
	conversation->push(message("user", NULL, "what about", "the spec?"));
	SP_EXPECT_STR(sp_join("|", answer_scope_operator_messages(conversation)),
		      "fix main.c|what about\nthe spec?");
	SP_EXPECT_STR(answer_scope_prior_scope(conversation, false, false), "IMPLEMENTATION");
	SP_EXPECT_STR(answer_scope_prior_scope(Vec::slice(conversation, 0, 1), false, false),
		      NULL);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_of);
	SP_RUN(test_carried);
	SP_RUN(test_conversation);

	return sp_test_report();
}
