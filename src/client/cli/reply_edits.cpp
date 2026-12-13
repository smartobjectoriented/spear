/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Edits recovered from a reply's prose: code blocks and leaked tool calls.
 *
 * Code-tuned models often print the whole improved file in a fenced block, or
 * a tool call as raw text, instead of calling the tool. Both are detected
 * here and turned back into the edit they stand for.
 */

#include <client/cli/reply_edits.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_model_turn.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/cli/session_workspace.h>
#include <client/cli/terminal_ui.h>
#include <client/cli/tool_routing.h>
#include <client/harness/tool_primitives.h>
#include <client/models/model_backend.h>

/**
 * @brief Compiles a pattern once and keeps it.
 *
 * @param slot     Where the compiled pattern is kept.
 * @param pattern  Its source.
 * @param flags    Its flags.
 * @return The compiled pattern.
 */

static struct sp_re *compiled(struct sp_re **slot, const char *pattern, int flags)
{
	if (!*slot)
		*slot = sp_re_compile(pattern, flags);

	return *slot;
}

/**
 * @brief The compiled pattern of a fenced code block.
 *
 * @return The pattern.
 */

static struct sp_re *code_block_re(void)
{
	static struct sp_re *re;

	return compiled(&re, REPLY_EDITS_CODE_BLOCK_RE, SP_RE_S);
}

/**
 * @brief The compiled pattern of a source file name.
 *
 * @return The pattern.
 */

static struct sp_re *src_name_re(void)
{
	static struct sp_re *re;

	return compiled(&re, REPLY_EDITS_SRC_NAME_RE, 0);
}

/**
 * @brief Extracts the largest fenced block, with the language its fence declared.
 *
 * The language is the cheapest evidence of what the block is.
 *
 * @param text      The reply; may be NULL.
 * @param language  Receives the language, lower case; "" when the fence gave none.
 * @return The block without its trailing newlines; "" when there is none.
 */

char *reply_edits_extract_code_block_with_language(const char *text, char **language)
{
	struct sp_vec *matches = sp_re_finditer(code_block_re(), sp_or(text, ""));
	const struct sp_match *best = NULL;
	size_t best_len = 0;

	for (size_t i = 0; i < matches->len; i++) {
		const struct sp_match *m = static_cast<const struct sp_match*>(matches->items[i]);
		size_t len = sp_cplen(sp_match_group(m, 2));

		if (!best || len > best_len) {
			best = m;
			best_len = len;
		}
	}

	if (!best) {
		if (language)
			*language = sp_strdup("");

		return sp_strdup("");
	}

	if (language)
		*language = sp_lower(sp_strip(sp_match_group(best, 1)));

	return sp_rstrip_chars(sp_match_group(best, 2), "\n");
}

/**
 * @brief Extracts the largest fenced block.
 *
 * @param text  The reply; may be NULL.
 * @return The block's content; "" when there is none.
 */

char *reply_edits_extract_code_block(const char *text)
{
	return reply_edits_extract_code_block_with_language(text, NULL);
}

/**
 * @brief What a fence language says the block is.
 *
 * A language absent from the table is not evidence of anything.
 *
 * @return A map of language to its file extensions (struct sp_set *).
 */

const struct sp_map *reply_edits_block_language_extensions(void)
{
	static struct sp_map *table;
	struct sp_set *c_family, *cpp_family, *yaml_family;

	if (table)
		return table;

	c_family = sp_set_of(".c", ".h", NULL);
	cpp_family = sp_set_of(".cpp", ".hpp", ".cc", ".cxx", ".h", NULL);
	yaml_family = sp_set_of(".yaml", ".yml", NULL);

	table = sp_map_new();
	sp_map_set(table, "c", c_family);
	sp_map_set(table, "h", c_family);
	sp_map_set(table, "cpp", cpp_family);
	sp_map_set(table, "c++", cpp_family);
	sp_map_set(table, "python", sp_set_of(".py", NULL));
	sp_map_set(table, "py", sp_set_of(".py", NULL));
	sp_map_set(table, "sh", sp_set_of(".sh", NULL));
	sp_map_set(table, "bash", sp_set_of(".sh", NULL));
	sp_map_set(table, "shell", sp_set_of(".sh", NULL));
	sp_map_set(table, "make", sp_set_of(".mk", NULL));
	sp_map_set(table, "makefile", sp_set_of(".mk", NULL));
	sp_map_set(table, "cmake", sp_set_of(".cmake", NULL));
	sp_map_set(table, "yaml", yaml_family);
	sp_map_set(table, "yml", yaml_family);
	sp_map_set(table, "json", sp_set_of(".json", NULL));
	sp_map_set(table, "rst", sp_set_of(".rst", NULL));
	sp_map_set(table, "restructuredtext", sp_set_of(".rst", NULL));
	sp_map_set(table, "markdown", sp_set_of(".md", NULL));
	sp_map_set(table, "md", sp_set_of(".md", NULL));
	sp_map_set(table, "dts", sp_set_of(".dts", ".dtsi", NULL));

	return table;
}

/**
 * @brief The compiled pattern of what compilable source never holds.
 *
 * @return The pattern.
 */

static struct sp_re *prose_marker_re(void)
{
	static struct sp_re *re;

	return compiled(&re, REPLY_EDITS_PROSE_MARKER_RE, SP_RE_M);
}

/**
 * @brief Extensions of the files that must compile.
 *
 * @return The extensions, dot included.
 */

const struct sp_set *reply_edits_compiled_source_extensions(void)
{
	static struct sp_set *extensions;

	if (!extensions)
		extensions = sp_set_of(".c", ".h", ".cpp", ".hpp", ".cc", ".cxx", ".s", ".S", NULL);

	return extensions;
}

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

bool reply_edits_block_fits_target(const char *block, const char *language, const char *target)
{
	const struct sp_set *declared;
	char *extension;

	sp_path_splitext(target, NULL, &extension);
	declared = static_cast<const struct sp_set*>(sp_map_get(reply_edits_block_language_extensions(), sp_or(language, "")));

	if (declared && !sp_empty(extension) && !sp_set_has(declared, extension))
		return false;

	if (sp_set_has(reply_edits_compiled_source_extensions(), extension)) {
		if (!sp_contains(block, "#include") && !sp_contains(block, ";"))
			return false;

		if (sp_re_search(prose_marker_re(), block))
			return false;
	}

	return true;
}

/**
 * @brief The compiled pattern of the file a reading command names.
 *
 * @return The pattern.
 */

static struct sp_re *read_cmd_re(void)
{
	static struct sp_re *re;

	return compiled(&re, REPLY_EDITS_READ_CMD_RE, 0);
}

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

const char *reply_edits_guess_target_file(const char *user_input, const struct sp_strv *tool_log)
{
	struct sp_vec *found = sp_re_finditer(src_name_re(), sp_or(user_input, ""));
	struct sp_strv *names = sp_strv_new();
	struct sp_set *bnames = sp_set_new();

	for (size_t i = 0; i < found->len; i++)
		sp_strv_push(names, sp_match_group(static_cast<const struct sp_match*>(found->items[i]), 1));

	if (!names->len)
		return NULL;

	for (size_t i = 0; i < names->len; i++)
		sp_set_add(bnames, sp_path_basename(names->items[i]));

	for (size_t i = 0; tool_log && i < tool_log->len; i++) {
		struct sp_vec *reads = sp_re_finditer(read_cmd_re(), tool_log->items[i]);

		for (size_t k = 0; k < reads->len; k++) {
			const char *cand = sp_match_group(static_cast<const struct sp_match*>(reads->items[k]), 1);
			const char *p;

			if (!sp_set_has(bnames, sp_path_basename(cand)))
				continue;

			p = session_workspace_resolve_path(cand);

			if (!p) {
				if (!sp_err_is(&PathPolicyError))
					return NULL;

				sp_err_clear();
				continue;
			}

			if (sp_fs_is_file(p) && !session_workspace_is_excluded_path(p))
				return p;
		}
	}

	/* Nothing was read: search the tree, snapshot copies left out. */

	for (size_t i = 0; i < names->len; i++) {
		const char *p = session_workspace_find_file(names->items[i]);

		if (!p && sp_err())
			return NULL;

		if (p && !session_workspace_is_excluded_path(p))
			return p;
	}

	return NULL;
}

/**
 * @brief The compiled pattern of a tool call leaked as text.
 *
 * @return The pattern.
 */

static struct sp_re *leaked_call_re(void)
{
	static struct sp_re *re;

	return compiled(&re, REPLY_EDITS_LEAKED_CALL_RE, SP_RE_S);
}

/**
 * @brief The compiled pattern of one parameter of a leaked tool call.
 *
 * @return The pattern.
 */

static struct sp_re *leaked_param_re(void)
{
	static struct sp_re *re;

	return compiled(&re, REPLY_EDITS_LEAKED_PARAM_RE, SP_RE_S);
}

/**
 * @brief Recovers the tool calls a model server leaked as raw text.
 *
 * Bare JSON calls are recovered too.
 *
 * @param text   The reply.
 * @param calls  Receives a list of [name, arguments dict] pairs, in order.
 * @return The reply without the calls.
 */

char *reply_edits_parse_leaked_tool_calls(const char *text, sp_val **calls)
{
	struct sp_vec *matches = sp_re_finditer(leaked_call_re(), text);
	sp_val *found = spv_list();
	sp_val *json_calls = NULL;
	char *cleaned = sp_strdup(text);

	for (size_t i = 0; i < matches->len; i++) {
		const struct sp_match *m = static_cast<const struct sp_match*>(matches->items[i]);
		struct sp_vec *params = sp_re_finditer(leaked_param_re(), sp_match_group(m, 2));
		sp_val *args = spv_dict();

		for (size_t k = 0; k < params->len; k++)
			spv_set_str(args, sp_match_group(static_cast<const struct sp_match*>(params->items[k]), 1),
				    sp_match_group(static_cast<const struct sp_match*>(params->items[k]), 2));

		spv_append(found, spv_list_of(2, spv_str(sp_match_group(m, 1)), args));
	}

	if (spv_len(found))
		cleaned = sp_strip(sp_re_sub(leaked_call_re(), "", cleaned, 0));

	/* A model may also print the call as bare JSON, without any wrapper. */

	cleaned = reply_edits_parse_json_tool_calls(cleaned, &json_calls);
	spv_extend(found, json_calls);

	if (calls)
		*calls = found;

	return cleaned;
}

/**
 * @brief The compiled pattern of the start of a bare JSON tool call.
 *
 * @return The pattern.
 */

static struct sp_re *json_call_re(void)
{
	static struct sp_re *re;

	return compiled(&re, REPLY_EDITS_JSON_CALL_RE, 0);
}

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

char *reply_edits_parse_json_tool_calls(const char *text, sp_val **calls)
{
	sp_val *found = spv_list();
	struct sp_buf *out = sp_buf_new();
	size_t len = strlen(text);
	size_t i = 0;

	for (;;) {
		struct sp_match *m = sp_re_search_at(json_call_re(), text, i);
		size_t start, j;
		int64_t depth = 0;
		bool instr = false, esc = false;
		const char *blob;
		sp_val *obj;

		if (!m) {
			sp_buf_add(out, text + i);
			break;
		}

		start = (size_t)sp_match_start(m, 0);
		sp_buf_addn(out, text + i, start - i);

		/* Match braces from the opening one, strings and escapes skipped. */

		for (j = start; j < len; j++) {
			char c = text[j];

			if (esc) {
				esc = false;
			} else if (c == '\\') {
				esc = true;
			} else if (c == '"') {
				instr = !instr;
			} else if (!instr) {
				if (c == '{') {
					depth++;
				} else if (c == '}') {
					depth--;

					if (depth == 0) {
						j++;
						break;
					}
				}
			}
		}

		blob = sp_strndup(text + start, j - start);
		obj = sp_json_loads(blob);

		if (sp_err()) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_err_clear();
			sp_buf_add(out, blob);
		} else if (!spv_is_dict(obj)) {
			sp_buf_add(out, blob);
		} else {
			sp_val *name = spv_get(obj, "name");
			sp_val *args = spv_get(obj, "arguments");

			if (spv_truthy(name) && spv_is_dict(args))
				spv_append(found, spv_list_of(2, name, args));
			else
				sp_buf_add(out, blob);
		}

		i = j;
	}

	if (calls)
		*calls = found;

	return sp_strip(sp_buf_str(out));
}

/**
 * @brief Counts one streamed token on a spinner.
 *
 * @param ctx  The spinner.
 */

static void count_token(void *ctx)
{
	struct spinner *spinner = static_cast<struct spinner*>(ctx);

	spinner->tokens++;
}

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
				    struct agent_runtime *runtime)
{
	struct model_turn_mixin_complete_model_turn_opts opts = { 0 };
	struct conversation_message *shown, *asked;
	struct sp_err_state *failure;
	struct model_turn *turn;
	struct spinner *spinner;
	struct sp_vec *msgs;
	bool applied = false;
	char *nudge;

	nudge = sp_cat(
		"STOP. Do NOT rewrite the whole file. Your change must be expressed as "
		"one or more edit_file calls that touch ONLY the lines that actually "
		"change. Keep every existing declaration, global, helper function and "
		"CLI option, and do NOT alter the existing copyright header. For each "
		"change emit:\n"
		"<tool_call><function=edit_file><parameter=path>",
		rel,
		"</parameter>"
		"<parameter=old_text>EXACT existing lines</parameter>"
		"<parameter=new_text>replacement</parameter></function></tool_call>\n"
		"Several small edits are better than one big one. Emit the edit_file "
		"call(s) now — no prose, no full-file code block.",
		NULL);

	shown = conversation_message_of("assistant", NULL,
					text_block_new(sp_cpslice(full_block, 0, 4000)), NULL);
	asked = conversation_message_of("user", NULL, text_block_new(nudge), NULL);

	if (!shown || !asked)
		return false;

	msgs = conversation ? sp_vec_copy(conversation) : sp_vec_new();
	sp_vec_push(msgs, shown);
	sp_vec_push(msgs, asked);

	spinner = spinner_enter(spinner_new("Refining to a minimal edit…"));
	opts.conversation = msgs;
	opts.on_token = count_token;
	opts.on_token_ctx = spinner;
	turn = model_turn_mixin_complete_model_turn(runtime ? runtime : agent_runtime_new(),
						    agent_context, true, &opts);
	failure = sp_err_fetch();
	spinner_exit(spinner);
	sp_err_restore(failure);

	if (!turn) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return false;
	}

	for (size_t i = 0; turn->tool_calls && i < turn->tool_calls->len; i++) {
		const struct model_tool_call *call = static_cast<const struct model_tool_call*>(turn->tool_calls->items[i]);
		sp_val *targs = spv_copy(call->arguments);
		const char *res;

		/* Another whole-file write would defeat the purpose. */

		if (!sp_streq(call->name, "edit_file") && !sp_streq(call->name, "append_file"))
			continue;

		res = tool_routing_execute_tool(call->name, targs, executed, agent_context);

		if (!res) {
			if (!sp_err_is(&Exception))
				return false;

			res = sp_fmt("ERROR: tool '%s' failed: %s", call->name, sp_err_msg());
			sp_err_clear();
		}

		sp_strv_push(tool_log,
			     sp_fmt("%s %s\n%s", call->name,
				    sp_cpslice(sp_json_dumps_ex(targs, SP_JSON_UNICODE, -1), 0, 200),
				    sp_cpslice(res, 0, 400)));

		if (sp_startswith(res, "OK"))
			applied = true;
	}

	return applied;
}
