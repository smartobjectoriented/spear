/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A task file with lettered sections is a list, and the turn is judged by it:
 * by each section's own acceptance check when the work order supplies one, by
 * whether the files a section names were written to otherwise.
 */

#include <client/task/work_order.h>

#include <common/sp_re.h>
#include <client/models/model_backend.h>

/*
 * `## A. command_wire.h -- the subtype becomes a parameter`. Lettered on
 * purpose: "## Scope", "## Grounding" and "## Style" ask for nothing, and a
 * section that asks for nothing cannot be skipped.
 */

#define SECTION_PATTERN "^#{1,4}\\s+([A-Z])[.)]\\s+(.+?)\\s*$"

/* A file named anywhere in a section, with or without its directory. */

#define FILE_PATTERN                                                                  \
	"(?<![\\w.\\-/])/?(?:[\\w.\\-]+/)*[\\w.\\-]+"                                 \
	"\\.(?:c|h|cc|cpp|cxx|hh|hpp|py|rs|go|java|js|ts|sh|mk|cmake|rst|md)\\b"

/* The block a !read leaves in the conversation, and the marker in front of it. */

#define READ_BLOCK_PATTERN "\\[file: ([^\\]\\n]+)\\]\\n(.*)"

/*
 * `A: grep -q CmdAckKind src/command/command_wire.h` under an "## Acceptance"
 * heading: the section's letter, a colon, a shell command that exits zero
 * when the section is done.
 */

#define ACCEPTANCE_PATTERN "^\\s*([A-Z*])\\s*:\\s*(\\S.*?)\\s*$"

#define ACCEPTANCE_HEAD_PATTERN "^#{1,4}\\s+Acceptance\\s*$"

/**
 * @brief Compiles a constant pattern once and keeps it.
 *
 * @param slot     Where the compiled pattern is kept.
 * @param pattern  The pattern.
 * @param flags    SP_RE_* flags.
 * @return The compiled pattern.
 */

static const struct sp_re *cached_re(const struct sp_re **slot, const char *pattern, int flags)
{
	if (!*slot)
		*slot = sp_re_compile(pattern, flags);

	return *slot;
}

/**
 * @brief The lettered section heading pattern.
 *
 * @return The compiled pattern.
 */

static const struct sp_re *section_re(void)
{
	static const struct sp_re *re;

	return cached_re(&re, SECTION_PATTERN, SP_RE_M);
}

/**
 * @brief The last path component, as a path's base name.
 *
 * @param path  A path.
 * @return The text after the last slash, or path itself.
 */

static const char *base_name(const char *path)
{
	char *tail;

	sp_rpartition(path, "/", NULL, &tail);

	return tail;
}

/**
 * @brief The text of a content block, or "" when it carries none.
 *
 * @param block  A content block.
 * @return The block's text or tool result content.
 */

static const char *block_text(const struct content_block *block)
{
	const char *text = "";

	if (block->kind == CONTENT_BLOCK_TEXT)
		text = ((const struct text_block *)block)->text;
	else if (block->kind == CONTENT_BLOCK_TOOL_RESULT)
		text = ((const struct tool_result_block *)block)->content;

	return text ? text : "";
}

/**
 * @brief The work order this turn is working from.
 *
 * The most recent file read into the conversation wins, and it counts only if
 * it has at least two lettered sections: a file read for reference is not a
 * task list.
 *
 * @param conversation  History entries (struct conversation_message *); may be NULL.
 * @return The file's text, or "" when the turn has no work order.
 */

const char *work_order_find(const struct sp_vec *conversation)
{
	static const struct sp_re *read_re;
	size_t i, j;

	for (i = conversation ? conversation->len : 0; i-- > 0;) {
		const struct conversation_message *message =
			SP_VEC_AT(struct conversation_message, conversation, i);

		for (j = 0; message->content && j < message->content->len; j++) {
			const char *text =
				block_text(SP_VEC_AT(struct content_block, message->content, j));
			struct sp_match *found;
			const char *body;

			if (!strstr(text, "[file: "))
				continue;

			found = sp_re_search(cached_re(&read_re, READ_BLOCK_PATTERN, SP_RE_S),
					     text);
			if (!found)
				continue;

			body = sp_match_group(found, 2);
			if (sp_re_finditer(section_re(), body)->len >= 2)
				return body;
		}
	}

	return "";
}

/**
 * @brief Each lettered section, with the files it names.
 *
 * @param text  Work order; may be NULL.
 * @return A list of {"label", "title", "files"} dicts, files by base name
 *         without duplicates.
 */

sp_val *work_order_sections(const char *text)
{
	static const struct sp_re *file_re;
	sp_val *found = spv_list();
	struct sp_vec *marks;
	size_t index, k;

	text = text ? text : "";
	marks = sp_re_finditer(section_re(), text);

	for (index = 0; index < marks->len; index++) {
		const struct sp_match *mark = SP_VEC_AT(struct sp_match, marks, index);
		size_t end = index + 1 < marks->len ?
				     (size_t)sp_match_start(SP_VEC_AT(struct sp_match, marks,
								     index + 1), 0) :
				     strlen(text);
		size_t start = (size_t)sp_match_end(mark, 0);
		char *body = sp_strndup(text + start, end > start ? end - start : 0);
		struct sp_strv *names;
		sp_val *files = spv_list();

		names = sp_re_findall(cached_re(&file_re, FILE_PATTERN, 0),
				      sp_cat(sp_match_group(mark, 2), "\n", body, NULL));

		for (k = 0; k < names->len; k++) {
			const char *base = base_name(names->items[k]);

			if (!spv_contains_str(files, base))
				spv_append(files, spv_str(base));
		}

		spv_append(found, spv_dict_of("label", spv_str(sp_match_group(mark, 1)),
					      "title", spv_str(sp_match_group(mark, 2)),
					      "files", files, NULL));
	}

	return found;
}

/**
 * @brief The checks a work order supplies for its own sections.
 *
 * Read from the lines `LETTER: command` under an "Acceptance" heading.
 *
 * @param text  Work order; may be NULL.
 * @return A list of {"label", "check"} dicts, empty without such a heading.
 */

sp_val *work_order_acceptance(const char *text)
{
	static const struct sp_re *head_re, *stop_re, *acceptance_re;
	sp_val *checks = spv_list();
	struct sp_match *head, *stop;
	struct sp_vec *lines;
	const char *body;
	size_t i;

	text = text ? text : "";
	head = sp_re_search(cached_re(&head_re, ACCEPTANCE_HEAD_PATTERN, SP_RE_M | SP_RE_I),
			    text);
	if (!head)
		return checks;

	body = text + sp_match_end(head, 0);
	stop = sp_re_search(cached_re(&stop_re, "^#{1,4}\\s+\\S", SP_RE_M), body);
	if (stop)
		body = sp_strndup(body, (size_t)sp_match_start(stop, 0));

	lines = sp_re_finditer(cached_re(&acceptance_re, ACCEPTANCE_PATTERN, SP_RE_M), body);
	for (i = 0; i < lines->len; i++) {
		const struct sp_match *found = SP_VEC_AT(struct sp_match, lines, i);

		spv_append(checks, spv_dict_of("label", spv_str(sp_match_group(found, 1)),
					       "check", spv_str(sp_match_group(found, 2)),
					       NULL));
	}

	return checks;
}

/**
 * @brief Sections whose own acceptance check does not pass.
 *
 * A failing gate check makes every section unverified: the result is then the
 * gate followed by all the section checks, none of which was run.
 *
 * @param text  Work order.
 * @param run   Runs a check; an error it leaves pending is propagated.
 * @param ctx   State handed to run.
 * @return The failing checks; NULL with run's pending error.
 */

sp_val *work_order_unmet(const char *text, work_order_run_fn run, void *ctx)
{
	sp_val *checks = work_order_acceptance(text);
	sp_val *gates = spv_list();
	sp_val *sections = spv_list();
	sp_val *failing = spv_list();
	sp_val *item;

	SPV_LIST_FOREACH(checks, item) {
		if (sp_streq(spv_get_str(item, "label"), WORK_ORDER_GATE))
			spv_append(gates, item);
		else
			spv_append(sections, item);
	}

	SPV_LIST_FOREACH(gates, item) {
		bool passed = run(ctx, spv_get_str(item, "check"));

		if (sp_err())
			return NULL;

		if (!passed) {
			sp_val *gate = spv_copy(item);

			spv_set_str(gate, "label", WORK_ORDER_GATE);
			spv_append(failing, gate);
			spv_extend(failing, sections);

			return failing;
		}
	}

	SPV_LIST_FOREACH(sections, item) {
		bool passed = run(ctx, spv_get_str(item, "check"));

		if (sp_err())
			return NULL;

		if (!passed)
			spv_append(failing, item);
	}

	return failing;
}

/**
 * @brief The base names of the paths a turn changed.
 *
 * @param changed  Paths; may be NULL.
 * @return The set of base names.
 */

static struct sp_set *written_names(const struct sp_strv *changed)
{
	struct sp_set *written = sp_set_new();
	size_t i;

	for (i = 0; changed && i < changed->len; i++)
		sp_set_add(written, base_name(changed->items[i]));

	return written;
}

/**
 * @brief Whether a section names at least one of the written files.
 *
 * @param item     A section dict.
 * @param written  Base names written this turn.
 * @return True when one of its files was written.
 */

static bool section_written(const sp_val *item, const struct sp_set *written)
{
	sp_val *file;

	SPV_LIST_FOREACH(spv_get(item, "files"), file) {
		if (sp_set_has(written, spv_as_str(file)))
			return true;
	}

	return false;
}

/**
 * @brief Sections naming files, none of which this turn wrote to.
 *
 * @param text     Work order.
 * @param changed  Paths the turn changed.
 * @return The untouched sections, as work_order_sections() gives them.
 */

sp_val *work_order_unaddressed(const char *text, const struct sp_strv *changed)
{
	struct sp_set *written = written_names(changed);
	sp_val *sections = work_order_sections(text);
	sp_val *untouched = spv_list();
	sp_val *item;

	SPV_LIST_FOREACH(sections, item) {
		if (spv_truthy(spv_get(item, "files")) && !section_written(item, written))
			spv_append(untouched, item);
	}

	return untouched;
}

/**
 * @brief How a missing section or check is named in a message.
 *
 * @param item  A check, possibly with its "output", or a section.
 * @return The label with the check and its output, or with up to three files.
 */

static char *name(const sp_val *item)
{
	struct sp_strv *files;

	if (spv_truthy(spv_get(item, "check"))) {
		sp_val *printed = spv_get(item, "output");
		const char *tail = "";

		if (spv_truthy(printed))
			tail = sp_cat(" -> ", sp_cpslice(spv_to_str(printed), 0, 90), NULL);

		return sp_fmt("%s (`%s`%s)", spv_to_str(spv_get(item, "label")),
			      sp_cpslice(spv_get_str(item, "check"), 0, 70), tail);
	}

	files = spv_to_strv(spv_get(item, "files"));

	return sp_fmt("%s (%s)", spv_to_str(spv_get(item, "label")),
		      sp_join(", ", sp_strv_slice(files, 0, 3)));
}

/**
 * @brief The names of several missing items, separated by "; ".
 *
 * @param missing  Sections or checks.
 * @return The joined names.
 */

static char *names(const sp_val *missing)
{
	struct sp_strv *parts = sp_strv_new();
	sp_val *item;

	SPV_LIST_FOREACH(missing, item)
		sp_strv_push(parts, name(item));

	return sp_join("; ", parts);
}

/**
 * @brief The one message that sends a turn back to the sections it skipped.
 *
 * @param missing  Sections or checks still owed.
 * @return The message.
 */

const char *work_order_demand(const sp_val *missing)
{
	const char *verify = "";
	bool checked = false;
	sp_val *item;

	SPV_LIST_FOREACH(missing, item) {
		if (spv_truthy(spv_get(item, "check")))
			checked = true;
	}

	if (checked)
		verify = " Each one shows the command that decides it: RUN THAT COMMAND FIRST "
			 "and read its output. Part of the section may already be done -- asked "
			 "for a section it had half-written, a turn appended the same test "
			 "functions a second time and the file stopped compiling on four "
			 "redefinitions. Edit only what the check still needs.";

	return sp_cat("The work order has sections that are not done: ", names(missing), ".",
		      verify,
		      " Changing the signature until the tree compiles is section A's "
		      "work, not the task. Make the edit each one needs, with a SHORT "
		      "old_text copied verbatim from the file. If a section genuinely "
		      "needs no change, say which and why -- but do not report the task "
		      "complete while its check fails.",
		      NULL);
}

/**
 * @brief The tally from the order's own acceptance checks.
 *
 * @param checks   The order's checks, not empty.
 * @param missing  The checks that failed.
 * @return The tally, or "" when nothing is missing.
 */

static const char *record_checks(const sp_val *checks, const sp_val *missing)
{
	struct sp_set *failed = sp_set_new();
	struct sp_strv *passed = sp_strv_new();
	struct sp_strv *lines = sp_strv_new();
	struct sp_strv *unverified;
	const sp_val *gated = NULL;
	sp_val *item;

	SPV_LIST_FOREACH(missing, item)
		sp_set_add(failed, spv_to_str(spv_get(item, "label")));

	if (!sp_set_has(failed, WORK_ORDER_GATE)) {
		SPV_LIST_FOREACH(checks, item) {
			const char *label = spv_get_str(item, "label");

			if (!sp_set_has(failed, label) && !sp_streq(label, WORK_ORDER_GATE))
				sp_strv_push(passed, label);
		}
	}

	sp_strv_push(lines, "WORK ORDER TALLY (written by the harness by running the "
			    "order's own acceptance checks; the model neither sees "
			    "nor writes it)");

	if (passed->len)
		sp_strv_push(lines, sp_cat("Sections whose check passes: ",
					   sp_join(", ", passed), NULL));

	if (!spv_len(missing))
		return "";

	SPV_LIST_FOREACH(missing, item) {
		if (!gated && sp_streq(spv_get_str(item, "label"), WORK_ORDER_GATE))
			gated = item;
	}

	if (gated) {
		unverified = sp_strv_new();
		sp_strv_push(lines, sp_fmt("The order's gate check fails, so no section is "
					   "verified: `%s`",
					   sp_cpslice(spv_get_str(gated, "check"), 0, 90)));

		SPV_LIST_FOREACH(missing, item) {
			if (!sp_streq(spv_get_str(item, "label"), WORK_ORDER_GATE))
				sp_strv_push(unverified, spv_to_str(spv_get(item, "label")));
		}

		sp_strv_push(lines, sp_cat("Sections not verified: ", sp_join(", ", unverified),
					   NULL));
	} else {
		sp_strv_push(lines, sp_cat("Sections whose check fails: ", names(missing), NULL));
	}

	return sp_cat("\n\n---\n", sp_join("\n", lines), NULL);
}

/**
 * @brief The tally appended to a work-order turn.
 *
 * Built from the acceptance checks when the order supplies them and missing
 * was computed, and from the diff otherwise.
 *
 * @param text     Work order.
 * @param changed  Paths the turn changed.
 * @param missing  What work_order_unmet() returned; NULL when no check was run.
 * @return The tally, or "" when nothing is missing.
 */

const char *work_order_record(const char *text, const struct sp_strv *changed,
			      const sp_val *missing)
{
	struct sp_strv *done = sp_strv_new();
	struct sp_strv *silent = sp_strv_new();
	struct sp_strv *lines = sp_strv_new();
	sp_val *untouched = spv_list();
	struct sp_set *written;
	sp_val *listed, *item;

	if (missing) {
		sp_val *checks = work_order_acceptance(text);

		if (spv_len(checks))
			return record_checks(checks, missing);
	}

	listed = work_order_sections(text);
	if (!spv_len(listed))
		return "";

	written = written_names(changed);

	SPV_LIST_FOREACH(listed, item) {
		bool has_files = spv_truthy(spv_get(item, "files"));
		const char *label = spv_get_str(item, "label");

		if (has_files && section_written(item, written))
			sp_strv_push(done, label);
		else if (has_files)
			spv_append(untouched, item);
		else
			sp_strv_push(silent, label);
	}

	sp_strv_push(lines, "WORK ORDER TALLY (written by the harness from the diff; the "
			    "model neither sees nor writes it)");

	if (done->len)
		sp_strv_push(lines, sp_cat("Sections with a write this turn: ",
					   sp_join(", ", done), NULL));

	if (spv_len(untouched))
		sp_strv_push(lines, sp_cat("Sections whose files were never written to: ",
					   names(untouched), NULL));

	if (silent->len)
		sp_strv_push(lines, sp_cat("Sections naming no file, not tracked: ",
					   sp_join(", ", silent), NULL));

	if (!spv_len(untouched))
		return "";

	return sp_cat("\n\n---\n", sp_join("\n", lines), NULL);
}
