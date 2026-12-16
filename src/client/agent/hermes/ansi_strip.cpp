/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/ansi_strip.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Strips ANSI escape sequences from command output before it reaches the
 * model.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/ansi_strip module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/ansi_strip.h>

#include <common/sp_re.h>

/*
 * In order: CSI, OSC (BEL or ST terminator), DCS/SOS/PM/APC strings, nF
 * escapes, Fp/Fe/Fs single-byte escapes, then the 8-bit CSI, the 8-bit OSC
 * and the other C1 controls.
 */

#define ANSI_ESCAPE_RE                                  \
	"\\x1b"                                         \
	"(?:"                                           \
	"\\[[\\x30-\\x3f]*[\\x20-\\x2f]*[\\x40-\\x7e]" \
	"|\\][\\s\\S]*?(?:\\x07|\\x1b\\\\)"             \
	"|[PX^_][\\s\\S]*?(?:\\x1b\\\\)"                \
	"|[\\x20-\\x2f]+[\\x30-\\x7e]"                  \
	"|[\\x30-\\x7e]"                                \
	")"                                             \
	"|\\x9b[\\x30-\\x3f]*[\\x20-\\x2f]*[\\x40-\\x7e]" \
	"|\\x9d[\\s\\S]*?(?:\\x07|\\x9c)"               \
	"|[\\x80-\\x9f]"

/* Fast path: the full pattern only runs when an escape-like character is there. */

#define HAS_ESCAPE "[\\x1b\\x80-\\x9f]"

/**
 * @brief Removes the ANSI escape sequences of a text.
 *
 * A text holding neither ESC nor a C1 control (U+0080 to U+009F) is returned
 * as it is, without a copy.
 *
 * @param text  Text to clean; NULL is returned as NULL.
 * @return The text without its escape sequences.
 */

const char *ansi_strip_strip_ansi(const char *text)
{
	if (sp_empty(text) || !Re::search_p(HAS_ESCAPE, 0, text))
		return text;

	return Re::sub_p(ANSI_ESCAPE_RE, SP_RE_S, "", text, 0);
}
