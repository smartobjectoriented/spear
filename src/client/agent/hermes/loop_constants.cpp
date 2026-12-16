/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * Predicates of Hermes Agent's conversation loop; its message texts are in
 * the header.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent) at
 * commit 0cbc6e37 (v0.21.0), behaviour unchanged, from its
 * agent/agent_runtime_helpers module. Copyright (c) 2025 Nous Research. MIT
 * License -- see THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/loop_constants.h>

#include <common/sp_re.h>

#define TRAILING_CONTINUE_INTENT_RE                                              \
	"(?:\\blet me now\\b|\\bi(?:['\\u2019])?ll now\\b|\\bi will now\\b"       \
	"|\\bnow i(?:['\\u2019]ll| will)\\b|\\bnext[,:] i\\b)"                    \
	"[^.!?\\n]{0,100}[.:\\u2026]?\\s*$"

/* A longer content is a substantive reply, not a dangling acknowledgement. */

#define TRAILING_CONTINUE_INTENT_MAX_CHARS 400

/**
 * @brief Whether a text is a short reply ending on an announced next action.
 *
 * "Let me now ...", "I'll now ...", "Next, I ..." closing a reply of at most
 * 400 characters: the turn would end on a promise, with no tool call. The
 * loop then asks the model again instead of stopping.
 *
 * @param text  Visible content of the assistant's reply; may be NULL.
 * @return true when the reply has that shape.
 */

bool loop_constants_trailing_continue_intent(const char *text)
{
	const char *t = sp_strip(sp_or(text, ""));

	if (sp_empty(t) || sp_cplen(t) > TRAILING_CONTINUE_INTENT_MAX_CHARS)
		return false;

	return Re::search_p(TRAILING_CONTINUE_INTENT_RE, SP_RE_I, sp_cpslice(t, -160, SP_END)) !=
	       NULL;
}
