/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Edits recovered from a reply's prose: code blocks and leaked tool calls.
 */

#ifndef CLI_REPLY_EDITS_H
#define CLI_REPLY_EDITS_H

#include <common/sp.h>

struct agent_context;
struct agent_runtime;
struct model_backend;

/**
 * @brief Pattern of a fenced code block: its language, then its content.
 *
 * Matched with the dot spanning newlines.
 */

#define REPLY_EDITS_CODE_BLOCK_RE "```([\\w.+-]*)\\n(.*?)```"

/**
 * @brief Pattern of a source file name in a sentence.
 */

#define REPLY_EDITS_SRC_NAME_RE                                                           \
	"\\b([\\w./-]+\\.(?:c|h|cpp|hpp|cc|cxx|S|s|py|sh|mk|cmake|md|rst|txt|dts|"         \
	"dtsi|its|conf|cfg|ini|bb|bbappend|bbclass|inc|yaml|yml|json))\\b"

/**
 * @brief Pattern of what compilable source never holds: a directive, a heading underline.
 *
 * Matched in multiline mode.
 */

#define REPLY_EDITS_PROSE_MARKER_RE "^\\s*\\.\\.\\s+\\w|^[=#~^*+-]{4,}\\s*$"

/**
 * @brief Pattern of the file a reading command names.
 */

#define REPLY_EDITS_READ_CMD_RE                                                           \
	"\\b(?:cat|head|tail|sed|bat|less|more|nl)\\b[^|;&]*?"                              \
	"([\\w./-]+\\.[A-Za-z]\\w*)"

/**
 * @brief Pattern of a tool call leaked as text, its wrapper optional.
 *
 * Matched with the dot spanning newlines.
 */

#define REPLY_EDITS_LEAKED_CALL_RE                                                        \
	"(?:<tool_call>\\s*)?<function=(\\w+)>(.*?)</function>(?:\\s*</tool_call>)?"

/**
 * @brief Pattern of one parameter of a leaked tool call.
 *
 * Matched with the dot spanning newlines.
 */

#define REPLY_EDITS_LEAKED_PARAM_RE "<parameter=(\\w+)>\\n?(.*?)\\n?</parameter>"

/**
 * @brief Pattern of the start of a tool call printed as bare JSON.
 */

#define REPLY_EDITS_JSON_CALL_RE "\\{\\s*\"name\"\\s*:\\s*\"(\\w+)\"\\s*,\\s*\"arguments\"\\s*:"

/**
 * @brief Extracts the largest fenced block, with the language its fence declared.
 *
 * The language is the cheapest evidence of what the block is.
 *
 * @param text      The reply; may be NULL.
 * @param language  Receives the language, lower case; "" when the fence gave none.
 * @return The block without its trailing newlines; "" when there is none.
 */

char *reply_edits_extract_code_block_with_language(const char *text, char **language);

/**
 * @brief Extracts the largest fenced block.
 *
 * @param text  The reply; may be NULL.
 * @return The block's content; "" when there is none.
 */

char *reply_edits_extract_code_block(const char *text);

/**
 * @brief What a fence language says the block is.
 *
 * A language absent from the table is not evidence of anything.
 *
 * @return A map of language to its file extensions (struct sp_set *).
 */

const struct sp_map *reply_edits_block_language_extensions(void);

/**
 * @brief Extensions of the files that must compile.
 *
 * @return The extensions, dot included.
 */

const struct sp_set *reply_edits_compiled_source_extensions(void);

/**
 * @brief Tells whether a printed block could plausibly be the target file.
 *
 * A file named in the request may be its subject rather than its target.
 * Refuses on positive evidence of a mismatch only, because this path exists
 * for models that cannot call tools reliably.
 *
 * @param block     The block's content.
 * @param language  The language its fence declared; may be NULL or "".
 * @param target    Path of the file the block would be written to.
 * @return False when the block does not belong in that file.
 */

bool reply_edits_block_fits_target(const char *block, const char *language, const char *target);

/**
 * @brief Finds the file the user means by a bare name.
 *
 * Prefers the file the model read this turn whose base name matches, then a
 * search of the tree. Never a path in a snapshot tree.
 *
 * @param user_input  The operator's message; may be NULL.
 * @param tool_log    The tool calls of the turn; may be NULL.
 * @return The file's path, or NULL when none is meant or found.
 */

const char *reply_edits_guess_target_file(const char *user_input, const struct sp_strv *tool_log);

/**
 * @brief Recovers the tool calls a model server leaked as raw text.
 *
 * Bare JSON calls are recovered too.
 *
 * @param text   The reply.
 * @param calls  Receives a list of [name, arguments dict] pairs, in order.
 * @return The reply without the calls.
 */

char *reply_edits_parse_leaked_tool_calls(const char *text, sp_val **calls);

/**
 * @brief Recovers the tool calls a model printed as bare JSON objects.
 *
 * Braces are matched over the whole object, so nested JSON parses. An object
 * that is not a call stays in the text.
 *
 * @param text   The reply.
 * @param calls  Receives a list of [name, arguments dict] pairs, in order.
 * @return The reply without the calls.
 */

char *reply_edits_parse_json_tool_calls(const char *text, sp_val **calls);

/**
 * @brief Gives the model one chance to express a whole-file rewrite as targeted edits.
 *
 * A full rewrite silently drops declarations and third-party headers. Only
 * edit_file and append_file calls are executed here; another whole-file
 * write is ignored so the caller falls back to the block.
 *
 * @param backend        Model backend of the session; not consulted.
 * @param system_prompt  System prompt of the turn; not consulted.
 * @param conversation   Messages so far (struct conversation_message *); not modified.
 * @param rel            Path of the file, relative to the project root.
 * @param full_block     The rewrite the model printed.
 * @param executed       The turn's tool cache, a dict.
 * @param tool_log       The turn's tool log; receives one entry per call run.
 * @param context_items  Context items of the turn; not consulted, may be NULL.
 * @param agent_context  Context of the turn; may be NULL.
 * @param runtime        Runtime to ask the model through; NULL for a new one.
 * @return True when at least one targeted edit was applied.
 */

bool reply_edits_try_surgical_edits(struct model_backend *backend, const char *system_prompt,
				    const struct sp_vec *conversation, const char *rel,
				    const char *full_block, sp_val *executed,
				    struct sp_strv *tool_log, const struct sp_vec *context_items,
				    struct agent_context *agent_context,
				    struct agent_runtime *runtime);

#endif
