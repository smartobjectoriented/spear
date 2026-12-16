/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * Pure helpers of the file tools: line endings and byte order mark kept
 * across an edit, binary detection, in-process syntax checks, the character
 * budget of a read and the refusal to write tool display text as content.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent) at
 * commit 0cbc6e37 (v0.21.0), behaviour unchanged, from two of its modules.
 * tools/file_operations: _detect_line_ending, _normalize_line_endings,
 * _strip_bom, _MAGIC_SIGNATURES, identify_binary_bytes, describe_binary_file,
 * _lint_*_inproc, LINTERS_INPROC, _FAIL_CLOSED_INPROC_EXTS and
 * ShellFileOperations._is_likely_binary_bytes. tools/file_tools:
 * _truncate_to_char_budget, _READ_DEDUP_STATUS_MESSAGE,
 * _is_internal_file_status_text, _looks_like_read_file_line_numbered_content
 * and _is_internal_file_tool_content. Copyright (c) 2025 Nous Research. MIT
 * License -- see THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_FILE_HELPERS_H
#define AGENT_HERMES_FILE_HELPERS_H

#include <common/sp.h>

/**
 * @brief What read_file answers when the file did not change since its last read.
 *
 * It is a status, never file content: see
 * file_helpers_is_internal_file_tool_content().
 */

#define FILE_HELPERS_READ_DEDUP_STATUS_MESSAGE \
	"File unchanged since last read. The content from the earlier read_file result in this " \
	"conversation is still current — refer to that instead of re-reading."

/**
 * @brief An in-process syntax check of one file format.
 *
 * @param content  Whole text of the file.
 * @param error    Receives "" when the text is valid, the message otherwise,
 *                 or "__SKIP__" with a true result when the check is not
 *                 available and must count as "no linter". Never NULL.
 * @return true when the text parses.
 */

typedef bool (*file_helpers_lint_fn)(const char *content, const char **error);

/**
 * @brief The dominant line ending of a text.
 *
 * Looks at the first 4096 characters only. Lets a write or a patch keep the
 * endings the file had on disk.
 *
 * @param sample  Text of the file, or its beginning.
 * @return "\r\n" when one is present, else "\n" when one is present, else
 *         NULL (empty or single-line text).
 */

const char *file_helpers_detect_line_ending(const char *sample);

/**
 * @brief Converts every line ending of a text to one form.
 *
 * CRLF and lone CR both collapse to LF first, so mixed endings come out
 * homogeneous and the conversion is idempotent.
 *
 * @param text    Text to convert.
 * @param target  "\n" or "\r\n".
 * @return The converted text; text itself for any other target.
 */

const char *file_helpers_normalize_line_endings(const char *text, const char *target);

/**
 * @brief Removes a leading UTF-8 byte order mark (U+FEFF).
 *
 * Only one mark, and only at the very start: further on it is data.
 *
 * @param text     Decoded content of a file.
 * @param had_bom  Receives whether a mark was removed; may be NULL.
 * @return The text without its leading mark.
 */

const char *file_helpers_strip_bom(const char *text, bool *had_bom);

/**
 * @brief Names binary content from its magic bytes.
 *
 * The first signature that matches wins. The ISO media one also needs "ftyp"
 * at offset 4, three NUL bytes alone being too weak.
 *
 * @param sample      First bytes of the file; may be NULL.
 * @param sample_len  Number of bytes in sample.
 * @return A name such as "PNG image data", or "unknown binary".
 */

const char *file_helpers_identify_binary_bytes(const uint8_t *sample, size_t sample_len);

/**
 * @brief The one-line refusal to display a binary file.
 *
 * Names the type and the size ("PNG image data, 4.1 KB"), which answers what
 * the file is in a single read.
 *
 * @param sample      First bytes of the file; NULL when there are none.
 * @param sample_len  Number of bytes in sample.
 * @param file_size   Size of the whole file, in bytes.
 * @return The message.
 */

char *file_helpers_describe_binary_file(const uint8_t *sample, size_t sample_len,
					int64_t file_size);

/**
 * @brief The in-process linter of a file extension.
 *
 * Covers JSON, YAML and TOML files and the sources of one scripting language.
 *
 * @param ext  Extension, lower case, with its dot.
 * @return The linter; NULL when the extension has none.
 */

file_helpers_lint_fn file_helpers_linters_inproc(const char *ext);

/**
 * @brief The extensions whose linter refuses a write instead of reporting.
 *
 * ".json", ".yaml", ".yml" and ".toml": structured data for which "does not
 * parse" always means corrupt. Each one has a linter in
 * file_helpers_linters_inproc().
 *
 * @return The set, which must not be modified.
 */

const Set *file_helpers_fail_closed_inproc_exts(void);

/**
 * @brief Whether a sample of a file is binary, judged on its bytes.
 *
 * Text is valid UTF-8, one multibyte sequence cut by the end of the sample
 * being allowed. A NUL byte or an invalid sequence elsewhere means binary: an
 * edit must never rewrite undecodable bytes as replacement characters. A
 * stored U+FFFD is valid UTF-8 and reads as text.
 *
 * @param sample      First bytes of the file; may be NULL.
 * @param sample_len  Number of bytes in sample.
 * @return true for binary content; false for text and for an empty sample.
 */

bool file_helpers_is_likely_binary_bytes(const uint8_t *sample, size_t sample_len);

/**
 * @brief Trims line-numbered read_file content to a character budget.
 *
 * Keeps the complete lines that fit, so that the caller can offer a
 * continuation offset. When not even the first line fits, that line is cut
 * on a code point boundary: the read never returns nothing.
 *
 * @param content     Rendered lines joined by "\n".
 * @param max_chars   Budget, in code points.
 * @param lines_kept  Receives the number of lines returned; may be NULL.
 * @param truncated   Receives whether content was cut; may be NULL.
 * @return The kept text; content itself when it already fits.
 */

const char *file_helpers_truncate_to_char_budget(const char *content, int64_t max_chars,
						 int64_t *lines_kept, bool *truncated);

/**
 * @brief Whether content is file-tool display text rather than file bytes.
 *
 * True for the read_file "unchanged" status, alone or with a little framing
 * around it, and for text dominated by read_file's consecutive
 * "LINE_NUM|CONTENT" lines. Writing either would corrupt the file.
 *
 * @param content  Content a write was asked to store; NULL gives false.
 * @return true when the write must be refused.
 */

bool file_helpers_is_internal_file_tool_content(const char *content);

#endif
