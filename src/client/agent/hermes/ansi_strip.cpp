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

/*
 * C0 controls other than tab, newline and carriage return, plus DEL: they
 * survive the removal of well-formed sequences but still garble a terminal.
 */

#define CONTROL_CHARS_RE "[\\x00-\\x08\\x0b\\x0c\\x0e-\\x1f\\x7f]"

/* Fast path of the display sanitiser: any C0 control but tab and newline, DEL, C1. */

#define HAS_CONTROL "[\\x00-\\x08\\x0b-\\x1f\\x7f-\\x9f]"

/* A valid emoji tag sequence (kept, group 1), or any other tag character. */

#define UNICODE_TAG_SUB_RE \
	"(\\U0001F3F4[\\U000E0020-\\U000E007E]+\\U000E007F)|[\\U000E0000-\\U000E007F]"

#define HAS_UNICODE_TAG "[\\U000E0000-\\U000E007F]"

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

/**
 * @brief Makes stored or untrusted text safe to echo to a terminal.
 *
 * Removes the escape sequences and the bare control characters, keeping only
 * newlines and tabs; a carriage return becomes a newline, so that an
 * overwrite cannot hide content. Replayed text can then neither clear the
 * screen, move the cursor nor restyle what surrounds it.
 *
 * @param text  Text to clean; NULL is returned as NULL.
 * @return The sanitised text, or text itself when it holds no control
 *         character.
 */

const char *ansi_strip_sanitize_display_text(const char *text)
{
	if (sp_empty(text) || !Re::search_p(HAS_CONTROL, 0, text))
		return text;

	text = ansi_strip_strip_ansi(text);
	if (sp_contains(text, "\r"))
		text = sp_replace(sp_replace(text, "\r\n", "\n"), "\r", "\n");

	return Re::sub_p(CONTROL_CHARS_RE, 0, "", text, 0);
}

/**
 * @brief Replacement of one tag match: the emoji sequence, else nothing.
 *
 * @param m    The match.
 * @param ctx  Unused.
 * @return Group 1 when it took part in the match, "" otherwise.
 */

static char *keep_emoji_tag_sequence(const Match *m, void *ctx)
{
	return sp_strdup(sp_or(Match::group(m, 1), ""));
}

/**
 * @brief Removes the invisible Unicode TAG characters (U+E0000 to U+E007F).
 *
 * These render as nothing but a tokenizer reads them: a channel to smuggle
 * instructions through tool output. A valid emoji tag sequence (U+1F3F4, tag
 * characters, then U+E007F) is kept.
 *
 * @param text  Text to clean; NULL is returned as NULL.
 * @return The text without its stray tag characters, or text itself when it
 *         holds none.
 */

const char *ansi_strip_strip_unicode_tags(const char *text)
{
	if (sp_empty(text) || !Re::search_p(HAS_UNICODE_TAG, 0, text))
		return text;

	return Re::sub_fn_p(UNICODE_TAG_SUB_RE, 0, keep_emoji_tag_sequence, NULL, text, 0);
}
