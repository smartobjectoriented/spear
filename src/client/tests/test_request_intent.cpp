/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the write-or-ask reading of a request: the expected values are
 * those of the reference implementation on the same inputs.
 */

#include <client/models/model_backend.h>
#include <client/task/classification/request_intent.h>
#include <common/sp_test.h>

#define WRITE_PATTERN "\\b(?:fix|add|change|adapt|ajouter)\\b"

/**
 * @brief Builds a conversation message of one text block.
 *
 * @param role         "user" or "assistant".
 * @param authored_by  "operator" or "harness".
 * @param text         Its text.
 * @return The message.
 */

static ConversationMessage *message(const char *role, const char *authored_by,
					    const char *text)
{
	return ConversationMessage::of(role, authored_by, TextBlock::create(text), NULL);
}

/**
 * @brief Noun uses, sentences, follow-ups and the three readings.
 */

static void test_sentences(void)
{
	const Re *write = Re::compile(WRITE_PATTERN, SP_RE_I);

	SP_EXPECT_STR(request_intent_without_noun_uses("down to the GIC register write and apply "
						       "the fix"),
		      "down to the GIC register and apply the fix");
	SP_EXPECT_STR(request_intent_without_noun_uses("Make these changes to the parser and the "
						       "last write."),
		      "Make these changes to the parser and the last.");
	SP_EXPECT_STR(sp_join("|", request_intent_sentences("Could we add a flag? It would be "
							    "nice.")),
		      "Could we add a flag?|It would be nice.");
	SP_EXPECT(request_intent_follow_up("yes, do it"));
	SP_EXPECT(request_intent_follow_up("ok go ahead"));
	SP_EXPECT(!request_intent_follow_up("What if we removed the cache?"));
	SP_EXPECT_STR(request_intent_mutation_intent("Could we add a flag? It would be nice.", write,
						     false), "advisory");
	SP_EXPECT_STR(request_intent_mutation_intent("Could you fix the build please?", write, false),
		      "write");
	SP_EXPECT_STR(request_intent_mutation_intent("yes, do it", write, false), "unknown");
	SP_EXPECT_STR(request_intent_mutation_intent("yes, do it", write, true), "write");
	SP_EXPECT_STR(request_intent_mutation_intent("Explain the parser. Then fix it.", write,
						     false), "write");
	SP_EXPECT_STR(request_intent_mutation_intent("Hmm, how hard would it be? Please fix the "
						     "tests.", write, false), "write");
	SP_EXPECT(request_intent_advisory("Pourrait-on ajouter un test ?", write));
}

/**
 * @brief request_intent_answered(), request_intent_resolve() and a judge without backend.
 */

static void test_answered_and_resolve(void)
{
	Vec *conversation = Vec::create();

	conversation->push(message("user", NULL, "fix main.c"));
	conversation->push(message("assistant", NULL, "ok"));
	conversation->push(message("user", "harness", "nudge"));
	conversation->push(message("user", NULL, "what about"));
	SP_EXPECT(request_intent_answered(conversation));

	conversation = Vec::create();
	conversation->push(message("user", NULL, "a"));
	conversation->push(message("user", NULL, "b"));
	SP_EXPECT(!request_intent_answered(conversation));

	conversation = Vec::create();
	conversation->push(message("assistant", NULL, "hi"));
	conversation->push(message("user", NULL, "b"));
	SP_EXPECT(request_intent_answered(conversation));

	SP_EXPECT(!request_intent_resolve(false, NULL));
	SP_EXPECT(request_intent_resolve(false, spv_bool(true)));
	SP_EXPECT(request_intent_resolve(true, spv_bool(false)));
	SP_EXPECT(request_intent_judge(NULL, "x", NULL, static_cast<budget_kind>(0)) == NULL);
	SP_EXPECT(!sp_err());
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_sentences);
	SP_RUN(test_answered_and_resolve);

	return sp_test_report();
}
