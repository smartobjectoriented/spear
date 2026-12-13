/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Whether the operator asked for the code to change: judged, not matched.
 *
 * The write pattern is the floor the model's reading can only raise, and a
 * message whose sentences merely deliberate about a change is settled as a
 * question before the model is consulted.
 */

#include <client/task/classification/request_intent.h>

#include <client/models/model_backend.h>

/*
 * A sentence that deliberates about a change rather than asking for it. The
 * subject matters: "could WE move it?" weighs an option, "could YOU move it?"
 * is a polite imperative and is not listed here.
 */

#define ADVISORY_OPENER \
	sp_re_compile( \
		"^\\W*(?:(?:and|so|but|then|also|ok|okay|hmm|well)\\W+)?(?:(?:could|can|s" \
		"hould|shall|may|might|would|must)\\s+(?:we|i|one|it|this|that|these|thos" \
		"e|there|the\\b)|(?:would|will|is|was)\\s+it\\s+(?:be\\s+)?(?:possible|fe" \
		"asible|better|wise|reasonable|a\\s+good\\s+idea|make\\s+sense|sensible|w" \
		"orth)|(?:does|would|will)\\s+it\\s+make\\s+sense|is\\s+there\\s+(?:a|any" \
		")\\s+(?:way|reason|chance|option)|how\\s+(?:could|can|would|should|might" \
		"|shall)\\s+(?:we|i|one|this|that|it|these|those)\\b|how\\s+(?:hard|diffi" \
		"cult|easy|risky|much\\s+work)\\b|what\\s+(?:would|could|if|about|should" \
		"\\s+we|do\\s+we\\s+need|(?:is|are)\\s+(?:needed|required)\\s+to|(?:would" \
		"|does)\\s+it\\s+take)\\b|why\\s+(?:not|don'?t\\s+we|do\\s+we)\\b|(?:i\\s" \
		"+)?wonder(?:ing)?\\s+(?:if|whether)|(?:pourrait|peut|devrait|faudrait)[-" \
		"\\s](?:on|il)\\b|(?:serait|est)[-\\s]il\\s+(?:possible|envisageable|fais" \
		"able|utile)|est[-\\s]ce\\s+qu|comment\\s+(?:pourrait|peut|faudrait|faire" \
		")|et\\s+si\\b)", \
		SP_RE_I)

/*
 * Accepting what the previous answer proposed. A write by itself: nothing in
 * "yes, do it" is a question, and the proposal it accepts was the question.
 */

#define FOLLOW_UP \
	sp_re_compile( \
		"^\\W*(?:(?:yes|yep|yeah|ok(?:ay)?|sure|fine|good|great|right|oui|d'accor" \
		"d|parfait|ok\\s+go)\\b[\\s,.!]*)*(?:please\\s+|s'il\\s+te\\s+pla[iî]t\\s" \
		"+)?(?:(?:do|apply|make|implement|go\\s+(?:for|with))\\s+(?:it|that|this|" \
		"them|those|these|so)\\b|go\\s+ahead|proceed|let'?s\\s+(?:do|go)|ship\\s+" \
		"it|make\\s+it\\s+so|vas[-\\s]y|allez[-\\s]y|fais[-\\s](?:le|la|les)|appl" \
		"ique[-\\s](?:le|la)|on\\s+y\\s+va)\\b|^\\W*(?:yes|yep|yeah|oui)(?:\\s+pl" \
		"ease|\\s+s'il\\s+te\\s+pla[iî]t)?\\W*$", \
		SP_RE_I)

/* A polite imperative: the assistant is asked to act, however softly. */

#define POLITE_REQUEST \
	sp_re_compile( \
		"^\\W*(?:please\\s+)?(?:could|can|would|will)\\s+you\\s+(?:please\\s+)?", \
		SP_RE_I)

#define SENTENCE \
	sp_re_compile( \
		"[^.?!\\n]+(?:[.?!]+|$)", \
		0)

/*
 * The verbs the write pattern lists are also nouns. After a determiner or a
 * hardware noun they name a thing, not an order: "the register write".
 */

#define NOUN_USE \
	sp_re_compile( \
		"\\b(?:a|an|the|this|that|these|those|each|every|one|single|its|their|reg" \
		"ister|memory|mmio|atomic|posted|pending|partial|byte|word|disk|buffered|" \
		"last|first|next|previous)\\s+(?:writes?|updates?|fix(?:es)?|patch(?:es)?" \
		"|edits?|moves?|adds?|removes?|deletes?)\\b", \
		SP_RE_I)

/* "apply the fix", "make these changes": there the noun is what is asked for. */

#define ACTION_BEFORE \
	sp_re_compile( \
		"\\b(?:do|make|apply|carry\\s+out|perform)\\s+(?:all\\s+)?(?:\\w+\\s+){0," \
		"2}$", \
		SP_RE_I)

/*
 * What the model may answer and be believed. Anything else is treated as no
 * answer at all: a classifier that has to be interpreted is a second guess.
 */

#define YES "write"
#define NO "ask"

/**
 * @brief Replaces one noun use of a write verb by its first word.
 *
 * @param m    The noun use found.
 * @param ctx  The text being rewritten, a `const char *`.
 * @return The match itself when an action verb asks for the noun, else the
 *         word before the verb.
 */

static char *drop_noun_use(const struct sp_match *m, void *ctx)
{
	const char *text = static_cast<const char*>(ctx);
	const char *whole = sp_match_group(m, 0);

	if (sp_re_search(ACTION_BEFORE, sp_strndup(text, (size_t)sp_match_start(m, 0))))
		return sp_strdup(whole);

	return sp_strdup(sp_strv_at(sp_split(whole, NULL), 0));
}

/**
 * @brief Gives `text` with the write verbs that are used as nouns taken out.
 *
 * After a determiner or a hardware noun a verb of the write pattern names a
 * thing ("the register write"). It is kept where an action verb asks for it
 * ("apply the fix").
 *
 * @param text  The message; NULL reads as "".
 * @return The text with each such noun use reduced to its first word.
 */

char *request_intent_without_noun_uses(const char *text)
{
	text = sp_or(text, "");

	return sp_re_sub_fn(NOUN_USE, drop_noun_use, (void *)text, text, 0);
}

/**
 * @brief Cuts the message into sentences; a question keeps its mark.
 *
 * @param text  The message; NULL reads as "".
 * @return The stripped sentences, without those made of punctuation only.
 */

struct sp_strv *request_intent_sentences(const char *text)
{
	struct sp_strv *found = sp_re_findall(SENTENCE, sp_or(text, ""));
	struct sp_strv *kept = sp_strv_new();
	size_t i;

	for (i = 0; found && i < found->len; i++) {
		if (!sp_empty(sp_strip_chars(found->items[i], " \t.?!")))
			sp_strv_push(kept, sp_strip(found->items[i]));
	}

	return kept;
}

/**
 * @brief Tells whether a sentence deliberates about a change.
 *
 * @param sentence  One sentence of the message.
 * @return true when it opens as a question about feasibility.
 */

static bool advisory_sentence(const char *sentence)
{
	return sp_re_search(ADVISORY_OPENER, sentence) != NULL;
}

/**
 * @brief Tells whether the message accepts what the previous answer proposed.
 *
 * @param text  The message; NULL reads as "".
 * @return true when one of its sentences is an acceptance ("yes, do it").
 */

bool request_intent_follow_up(const char *text)
{
	struct sp_strv *items = request_intent_sentences(text);
	size_t i;

	for (i = 0; i < items->len; i++) {
		if (sp_re_search(FOLLOW_UP, items->items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Reads the intent from the sentences alone.
 *
 * "write": a sentence asks for the change, as an imperative the pattern
 * knows, a polite "could you <change>" or, when `answered`, an acceptance.
 * "advisory": no sentence asks for it and at least one deliberates about it;
 * nothing may raise it to a write. "unknown": neither.
 *
 * A sentence only counts toward "write" when it is not itself advisory.
 *
 * @param text           The message; NULL reads as "".
 * @param write_pattern  Compiled pattern of the verbs that ask for a change.
 * @param answered       An answer precedes the message, so there is a
 *                       proposal to accept; false by default.
 * @return "write", "advisory" or "unknown".
 */

const char *request_intent_mutation_intent(const char *text, const struct sp_re *write_pattern,
					   bool answered)
{
	struct sp_strv *items = request_intent_sentences(request_intent_without_noun_uses(text));
	struct sp_match *polite;
	const char *item;
	bool advisory = false;
	size_t i;

	for (i = 0; i < items->len; i++) {
		item = items->items[i];

		/* "do it" with nothing before it accepts nothing. */

		if (answered && sp_re_search(FOLLOW_UP, item))
			return "write";

		polite = sp_re_match(POLITE_REQUEST, item);

		if (polite) {
			if (sp_re_search(write_pattern, item + sp_match_end(polite, 0)))
				return "write";

			continue;
		}

		if (advisory_sentence(item)) {
			advisory = true;
			continue;
		}

		if (sp_re_search(write_pattern, item))
			return "write";
	}

	return advisory ? "advisory" : "unknown";
}

/**
 * @brief Tells whether the message is a question about a change, not a request for one.
 *
 * @param text           The message; NULL reads as "".
 * @param write_pattern  Compiled pattern of the verbs that ask for a change.
 * @return true when request_intent_mutation_intent() reads "advisory".
 */

bool request_intent_advisory(const char *text, const struct sp_re *write_pattern)
{
	return sp_streq(request_intent_mutation_intent(text, write_pattern, false), "advisory");
}

/**
 * @brief Tells whether a message carries text the operator wrote.
 *
 * @param message  One message of the conversation.
 * @return true for a user message authored by the operator with a non-empty
 *         text block.
 */

static bool operator_turn(const struct conversation_message *message)
{
	const struct content_block *block;
	size_t i;

	if (!sp_streq(message->role, "user"))
		return false;

	if (message->authored_by && !sp_streq(message->authored_by, "operator"))
		return false;

	for (i = 0; message->content && i < message->content->len; i++) {
		block = SP_VEC_AT(struct content_block, message->content, i);

		if (block && block->kind == CONTENT_BLOCK_TEXT &&
		    !sp_empty(((const struct text_block *)block)->text))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether an answer preceded the operator's latest message.
 *
 * Tool results and harness nudges travel as user messages too; only text the
 * operator wrote is a turn of theirs.
 *
 * @param conversation  Vector of `struct conversation_message *`; NULL reads
 *                      as empty.
 * @return true when an assistant message sits between the operator's last two
 *         messages, or before the only one.
 */

bool request_intent_answered(const struct sp_vec *conversation)
{
	const struct conversation_message *message;
	bool seen_operator = false;
	size_t i;

	for (i = conversation ? conversation->len : 0; i > 0; i--) {
		message = SP_VEC_AT(struct conversation_message, conversation, i - 1);

		if (!message)
			continue;

		/*
		 * Tool results travel as user messages too; only text the
		 * operator wrote is a turn of theirs.
		 */

		if (operator_turn(message)) {
			if (seen_operator)
				return false;

			seen_operator = true;
		} else if (sp_streq(message->role, "assistant") && seen_operator) {
			return true;
		}
	}

	return false;
}

/**
 * @brief Reads the model's one-word reply.
 *
 * @param text  The reply; NULL reads as "".
 * @return true for WRITE, false for ASK, as a bool value; NULL when the
 *         first word is neither.
 */

static sp_val *verdict(const char *text)
{
	struct sp_strv *first = sp_split(sp_strip(text), NULL);
	const char *word;

	if (!first->len)
		return NULL;

	word = sp_casefold(sp_strip_chars(first->items[0], ".,:;!?*_`\"'"));

	if (sp_streq(word, YES))
		return spv_bool(true);

	return sp_streq(word, NO) ? spv_bool(false) : NULL;
}

/**
 * @brief Asks the model whether this message asks for the code to change.
 *
 * NULL is a real answer, distinct from false: nothing was learned (no
 * backend, an empty question, a spent budget, a provider failure, a reply
 * that is neither word) and the caller falls back to the pattern. Only an
 * interrupt is left pending: test sp_err() after a NULL.
 *
 * @param backend         Model to ask; NULL gives NULL.
 * @param question        The operator's message; only its first 2000
 *                        characters are sent.
 * @param budget_manager  Budget debited of one unit before the call; NULL to
 *                        debit nothing.
 * @param budget_kind     Counter to debit; unused when `budget_manager` is
 *                        NULL.
 * @return A bool value, true for WRITE and false for ASK; NULL when unknown.
 * @exception KeyboardInterrupt when the call was interrupted.
 */

sp_val *request_intent_judge(struct model_backend *backend, const char *question,
			     struct budget_manager *budget_manager, enum budget_kind budget_kind)
{
	struct conversation_message *message;
	struct sp_vec *conversation;
	struct model_turn *turn;

	if (!backend || sp_empty(sp_strip(question)))
		return NULL;

	if (budget_manager && budget_manager_consume(budget_manager, budget_kind, 1, false) < 0) {
		/*
		 * A classification is not worth failing a turn over, and a
		 * spent auxiliary budget is a good enough reason to fall back.
		 */

		if (sp_err_is(&Exception))
			sp_err_clear();

		return NULL;
	}

	message = conversation_message_of("user", NULL,
					  text_block_new(sp_cpslice(question, 0, 2000)), NULL);

	if (!message)
		return NULL;

	conversation = sp_vec_new();
	sp_vec_push(conversation, message);
	turn = model_backend_complete(backend, REQUEST_INTENT_SYSTEM, conversation, sp_vec_new(),
				      false, NULL, NULL);

	if (!turn) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return NULL;
	}

	if (!sp_empty(turn->error))
		return NULL;

	return verdict(turn->text);
}

/**
 * @brief Raises the pattern's floor by the model's reading.
 *
 * Never lowered: a message the pattern recognises stays recognised even if
 * the model disagrees.
 *
 * @param pattern_says  What the deterministic reading concluded.
 * @param model_says    Answer of request_intent_judge(); NULL when unknown.
 * @return true when either says the message is a write request.
 */

bool request_intent_resolve(bool pattern_says, const sp_val *model_says)
{
	return pattern_says || (spv_is_bool(model_says) && model_says->u.b);
}
