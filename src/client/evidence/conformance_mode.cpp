/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A turn that asks whether code conforms is shaped, not merely filtered.
 *
 * Recognises a conformance turn from the question, keeps a ledger of the
 * source files read, and appends an assessment record built only from the
 * turn's own ledgers: what was and was not looked at.
 */

#include <client/evidence/conformance_mode.h>

#include <stdlib.h>

#include <common/sp_re.h>

/* What the question has to ask, and what it has to ask it about. */

#define ASKS                                                                              \
	"\\b(?:validat(?:e|es|ed|ion)|verif(?:y|ies|ied|ication)|compliant|"             \
	"compliance|conform(?:s|ant|ance|e|ité)?|audit(?:s|ed)?|"                         \
	"check(?:s|ed)?\\s+(?:that|whether|if|against)|valide[rz]?|vérifie[rz]?)"         \
	"\\b"
#define CODE_SUBJECT                                                                      \
	"\\b(?:implementation|implémentation|code(?:base)?|sources?|converter|"           \
	"controllee|controller|encoder|decoder|driver|firmware|function|"                 \
	"cmdWire\\w*|ctl\\w+)\\b"

/*
 * A source file named in a command, a path argument or a result, taken whole
 * from its first segment: an absolute path, or one with a dot in a directory
 * name, must not be picked up from its middle.
 */

#define SOURCE_PATH                                                                       \
	"(?<![\\w.\\-/])/?(?:[\\w.\\-]+/)*[\\w.\\-]+\\.(?:c|h|cc|cpp|cxx|hh|hpp|py|rs|go|" \
	"java|js|ts|sh|mk|cmake|dts|dtsi|s|S)\\b"

/*
 * A clause as the standard writes it, keeping the rule suffix, so one rule of
 * a section is told from another. The marker is required, so a version
 * number or a date cannot pass for a citation.
 */

#define CITED "(?:§|\\bRule\\s+|\\bObservation\\s+)(\\d+(?:\\.\\d+)*(?:-\\d+)?)"

/**
 * @brief Gives the tools that read the tree.
 *
 * @return The shared set ("bash", "search_corpus", "read_file", "edit_file"),
 *         never modified.
 */

const struct sp_set *conformance_mode_code_tools(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("bash", "search_corpus", "read_file", "edit_file", NULL);

	return set;
}

/**
 * @brief Gives the commands that put a file's content in front of the model.
 *
 * `find` and `ls` print paths by the dozen and show none of them.
 *
 * @return The shared set of program names.
 */

static const struct sp_set *reading_binary(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("cat", "head", "tail", "sed", "awk", "less", "more", "bat", "nl",
				"od", "hexdump", "xxd", "strings", "grep", "rg", "egrep", "fgrep",
				"diff", NULL);

	return set;
}

/**
 * @brief Tells whether the question asks whether some code conforms.
 *
 * It has to ask (validate, verify, compliant, audit, check that...) and to
 * ask it about code (implementation, encoder, driver, function...).
 *
 * @param question  The user's question; NULL reads as "".
 * @return true when both are found.
 */

bool conformance_mode_is_conformance_turn(const char *question)
{
	const char *text = question ? question : "";

	return sp_re_search_p(ASKS, SP_RE_I, text) && sp_re_search_p(CODE_SUBJECT, SP_RE_I, text);
}

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct code_read_ledger *code_read_ledger_new(void)
{
	struct code_read_ledger *self = SP_NEW(struct code_read_ledger);

	self->tools = spv_dict();
	self->files = sp_set_new();

	return self;
}

/**
 * @brief Lists the source files one call put in front of the model.
 *
 * A pipeline reads whatever its stages read and a `find` reads nothing, so a
 * shell command is judged per stage.
 *
 * @param name   Tool called.
 * @param value  One string argument of the call.
 * @return The paths found.
 */

static struct sp_strv *read_paths(const char *name, const char *value)
{
	struct sp_strv *found = sp_strv_new();
	struct sp_strv *stages;
	size_t i;

	if (!sp_streq(name, "bash"))
		return sp_re_findall_p(SOURCE_PATH, 0, value);

	stages = sp_re_split_p("[|;&]+|&&", 0, value, 0);

	for (i = 0; i < stages->len; i++) {
		struct sp_strv *words = sp_split(stages->items[i], NULL);

		if (words->len &&
		    sp_set_has(reading_binary(), sp_strv_at(sp_rsplit_n(words->items[0], "/", 1), -1)))
			sp_strv_extend(found, sp_re_findall_p(SOURCE_PATH, 0, stages->items[i]));
	}

	return found;
}

/**
 * @brief Reads one tool call.
 *
 * Paths are taken from the arguments only: a result is where a listing
 * prints the tree, and taking paths from there would credit the turn with
 * reading every file it had listed. A shell command is judged per stage, so
 * only stages that print a file's content are credited.
 *
 * @param self       Ledger to extend.
 * @param name       Tool called; one outside conformance_mode_code_tools()
 *                   is ignored.
 * @param arguments  The call's arguments, a dict; NULL for none.
 * @param text       The call's result; not read.
 * @return `self`.
 */

struct code_read_ledger *code_read_ledger_observe(struct code_read_ledger *self,
						  const char *name, const sp_val *arguments,
						  const char *text)
{
	const char *key;
	sp_val *value;

	if (!sp_set_has(conformance_mode_code_tools(), name))
		return self;

	spv_set_int(self->tools, name, spv_get_int(self->tools, name, 0) + 1);

	/*
	 * Only from the arguments: what the model was shown is what it asked
	 * for, and that is in the call.
	 */

	SPV_DICT_FOREACH(arguments, key, value) {
		(void)key;

		if (spv_is_str(value))
			sp_set_update(self->files,
				      sp_set_from_strv(read_paths(name, spv_as_str(value))));
	}

	return self;
}

/**
 * @brief Tells whether any code-reading tool was called.
 *
 * @param self  Ledger to ask.
 * @return true when a file or a call was recorded.
 */

bool code_read_ledger_read_anything(const struct code_read_ledger *self)
{
	return sp_set_len(self->files) > 0 || spv_len(self->tools) > 0;
}

/**
 * @brief Orders two dotted section numbers part by part, as numbers.
 *
 * @param a    One section, a const char *
 * @param b    The other.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison of the lists of parts.
 */

static int section_order(const void *a, const void *b, void *ctx)
{
	struct sp_strv *left = sp_split((const char *)a, ".");
	struct sp_strv *right = sp_split((const char *)b, ".");
	size_t i;

	for (i = 0; i < left->len && i < right->len; i++) {
		long long l = strtoll(left->items[i], NULL, 10);
		long long r = strtoll(right->items[i], NULL, 10);

		if (l != r)
			return l < r ? -1 : 1;
	}

	return left->len < right->len ? -1 : left->len > right->len ? 1 : 0;
}

/**
 * @brief Lists sections in numeric order, the first twelve by name.
 *
 * @param sections  The sections.
 * @return "§a, §b and N more", or "none".
 */

static char *listed(const struct sp_set *sections)
{
	struct sp_strv *items = sp_set_items(sections);
	struct sp_vec *ordered = sp_vec_new();
	struct sp_strv *shown = sp_strv_new();
	char *text;
	size_t i;

	for (i = 0; i < items->len; i++)
		sp_vec_push(ordered, (void *)items->items[i]);

	sp_vec_sort(ordered, section_order, NULL);

	for (i = 0; i < ordered->len && i < 12; i++)
		sp_strv_push(shown, sp_cat("§", ordered->items[i], NULL));

	text = sp_join(", ", shown);

	if (ordered->len > 12)
		text = sp_fmt("%s and %zu more", text, ordered->len - 12);

	return const_cast<char*>(sp_empty(text) ? "none" : text);
}

/**
 * @brief Writes the assessment record: what was read, what was cited, what was not.
 *
 * @param answer       The answer, searched for the clauses it cites; NULL
 *                     reads as "".
 * @param clauses      Clauses read this turn.
 * @param code         Source files read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @return The record, several lines without a final newline.
 */

char *conformance_mode_record(const char *answer, const struct clause_ledger *clauses,
			      const struct code_read_ledger *code, const char *standard_id,
			      const char *revision)
{
	struct sp_strv *parts = sp_strv_new();
	struct sp_strv *lines = sp_strv_new();
	struct sp_set *read = sp_set_copy(clauses->sections);
	struct sp_set *cited = conformance_guard_clauses_in(answer);
	struct sp_strv *cited_items = sp_set_items(cited);
	struct sp_strv *read_items = sp_set_items(read);
	struct sp_set *cited_not_read = sp_set_new();
	struct sp_set *read_not_cited = sp_set_new();
	struct sp_strv *files = sp_set_sorted(code->files);
	const char *name;
	size_t i, j;

	if (!sp_empty(standard_id))
		sp_strv_push(parts, standard_id);

	if (!sp_empty(revision))
		sp_strv_push(parts, revision);

	name = parts->len ? sp_join(" ", parts) : "the bound standard";

	for (i = 0; i < cited_items->len; i++) {
		if (!clause_ledger_covers(clauses, cited_items->items[i]))
			sp_set_add(cited_not_read, cited_items->items[i]);
	}

	for (i = 0; i < read_items->len; i++) {
		const char *section = read_items->items[i];
		bool assessed = false;

		for (j = 0; j < cited_items->len && !assessed; j++) {
			const char *c = cited_items->items[j];

			assessed = sp_streq(section, c) || sp_startswith(section, sp_cat(c, ".", NULL)) ||
				   sp_startswith(c, sp_cat(section, ".", NULL));
		}

		if (!assessed)
			sp_set_add(read_not_cited, section);
	}

	sp_strv_push(lines, "ASSESSMENT RECORD (written by the harness from the turn's own "
			    "tool log; the model neither sees nor writes it)");
	sp_strv_push(lines, sp_fmt("Standard: %s", name));
	sp_strv_push(lines, sp_fmt("Clauses read this turn: %s (%zu)", listed(read),
				   sp_set_len(read)));
	sp_strv_push(lines, sp_fmt("Clauses cited in the answer: %s (%zu)", listed(cited),
				   sp_set_len(cited)));

	if (sp_set_len(cited_not_read))
		sp_strv_push(lines, sp_fmt("  cited but never read: %s — nothing in this turn "
					   "backs those citations",
					   listed(cited_not_read)));

	if (sp_set_len(read_not_cited))
		sp_strv_push(lines, sp_fmt("  read but not assessed: %s", listed(read_not_cited)));

	if (files->len) {
		char *shown = sp_join(", ", sp_strv_slice(files, 0, 8));

		if (files->len > 8)
			shown = sp_fmt("%s and %zu more", shown, files->len - 8);

		sp_strv_push(lines, sp_fmt("Source files read: %s (%zu)", shown, files->len));
	} else if (spv_len(code->tools)) {
		int64_t calls = 0;
		const char *tool;
		sp_val *count;

		SPV_DICT_FOREACH(code->tools, tool, count) {
			(void)tool;
			calls += spv_as_int(count, 0);
		}

		sp_strv_push(lines, sp_fmt("Source files read: none identified (%lld code-reading "
					   "calls named no source file)",
					   (long long)calls));
	} else {
		sp_strv_push(lines, "Source files read: none");
	}

	if (!code_read_ledger_read_anything(code))
		sp_strv_push(lines, "Verdict: none can be issued — no source file was read, "
				    "so nothing above assesses the implementation");
	else if (!sp_set_len(read))
		sp_strv_push(lines, "Verdict: none can be issued — no clause of the "
				    "standard was read");
	else
		sp_strv_push(lines, "Verdict scope: at most the clauses read, on the files "
				    "read; nothing about the implementation as a whole");

	return sp_join("\n", lines);
}

/**
 * @brief Writes the answer the reader sees on a conformance turn.
 *
 * The answer, a rule, then the record. A turn that read no source file says
 * so above everything else, because everything else looks like an assessment
 * and is not one.
 *
 * @param answer       The model's answer; NULL reads as "".
 * @param clauses      Clauses read this turn.
 * @param code         Source files read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @return The rendered answer.
 */

char *conformance_mode_render(const char *answer, const struct clause_ledger *clauses,
			      const struct code_read_ledger *code, const char *standard_id,
			      const char *revision)
{
	char *body = sp_rstrip(answer ? answer : "");
	char *block = conformance_mode_record(body, clauses, code, standard_id, revision);

	if (!code_read_ledger_read_anything(code)) {
		/*
		 * Above everything else, because everything else looks like
		 * an assessment and is not one.
		 */

		const char *head = "No source file was read this turn: nothing in this answer "
				   "assesses the implementation.";

		return *body ? sp_fmt("%s\n\n%s\n\n---\n%s", head, body, block) :
			       sp_fmt("%s\n\n---\n%s", head, block);
	}

	return *body ? sp_fmt("%s\n\n---\n%s", body, block) : sp_fmt("---\n%s", block);
}

static struct sp_strv *sentences(const char *text);

static struct sp_set *cited_in(const char *sentence);

static bool covers(const char *cited, const char *carried);

/**
 * @brief Lists the clauses this session established that the answer never accounts for.
 *
 * Naming a clause is not addressing it. A clause counts as addressed when
 * the sentence that names it also says where: a source file, with or without
 * a line. A citation reaches downwards and upwards through the dots of a
 * section number and never sideways across the dash of a rule: 8.4.1.1-2 and
 * 8.4.1.1-3 are two different obligations.
 *
 * @param answer   Everything the turn said; NULL reads as "".
 * @param carried  Clauses carried into the turn, rule suffix included; NULL
 *                 for none.
 * @return The carried clauses left unaddressed, in their order.
 */

struct sp_strv *conformance_mode_unaddressed_clauses(const char *answer,
						     const struct sp_strv *carried)
{
	struct sp_strv *left = sp_strv_new();
	struct sp_set *placed = sp_set_new();
	struct sp_strv *parts, *one;
	size_t i, j;

	if (!carried || !carried->len)
		return left;

	parts = sentences(answer ? answer : "");

	for (i = 0; i < parts->len; i++) {
		if (!sp_re_search_p(SOURCE_PATH, 0, parts->items[i]))
			continue;

		sp_set_update(placed, cited_in(parts->items[i]));
	}

	one = sp_set_items(placed);

	for (i = 0; i < carried->len; i++) {
		bool addressed = false;

		for (j = 0; j < one->len && !addressed; j++)
			addressed = covers(one->items[j], carried->items[i]);

		if (!addressed)
			sp_strv_push(left, carried->items[i]);
	}

	return left;
}

/**
 * @brief Collects the clauses a sentence cites, rule suffix kept.
 *
 * @param sentence  Sentence to read.
 * @return The citations.
 */

static struct sp_set *cited_in(const char *sentence)
{
	return sp_set_from_strv(sp_re_findall_p(CITED, 0, sentence));
}

/**
 * @brief Tells whether a citation accounts for a carried clause.
 *
 * Sections nest with dots and a citation of a section accounts for
 * everything inside it. Rules hang off a section with a dash and are
 * siblings: satisfying one says nothing about another. So a citation reaches
 * downwards and upwards through the dots, and never sideways across the
 * dash.
 *
 * @param cited    The citation.
 * @param carried  The carried clause.
 * @return true when it is accounted for.
 */

static bool covers(const char *cited, const char *carried)
{
	char *root, *base;
	bool kin;

	if (sp_streq(cited, carried))
		return true;

	root = (char *)sp_strv_at(sp_split_n(cited, "-", 1), 0);
	kin = sp_contains(cited, "-");
	base = (char *)sp_strv_at(sp_split_n(carried, "-", 1), 0);

	/* Two different rules of the same section. */

	if (kin && sp_contains(carried, "-"))
		return false;

	/* A rule accounts for its own section and for any section above it. */

	if (kin)
		return sp_streq(carried, root) || sp_startswith(root, sp_cat(carried, ".", NULL));

	return sp_streq(cited, base) || sp_startswith(cited, sp_cat(base, ".", NULL)) ||
	       sp_startswith(base, sp_cat(cited, ".", NULL));
}

/**
 * @brief Splits a text into its non-blank sentences.
 *
 * @param text  Text to split; NULL reads as "".
 * @return The parts between sentence ends and line breaks, blank ones dropped.
 */

static struct sp_strv *sentences(const char *text)
{
	struct sp_strv *parts = sp_re_split_p("(?<=[.!?])\\s+|\\n+", 0, text ? text : "", 0);
	struct sp_strv *kept = sp_strv_new();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (!sp_empty(sp_strip(parts->items[i])))
			sp_strv_push(kept, parts->items[i]);
	}

	return kept;
}

/**
 * @brief Writes the one message that sends a turn back to the rules it skipped.
 *
 * @param missing  Clauses left unaddressed; the first ten are listed.
 * @param carried  Clauses carried into the turn.
 * @return The message.
 */

char *conformance_mode_clause_demand(const struct sp_strv *missing,
				     const struct sp_strv *carried)
{
	struct sp_strv *shown = sp_strv_new();
	size_t i;

	for (i = 0; i < missing->len && i < 10; i++)
		sp_strv_push(shown, sp_cat("§", missing->items[i], NULL));

	return sp_fmt("This session established %zu clauses and your answer accounts for %lld of "
		      "them. Not addressed: %s.\n\nFor each one, either make the code satisfy it "
		      "and say which file and line now does, or say plainly that it is already "
		      "satisfied and where, or that you are not implementing it and why. Do not "
		      "restate the rule without saying what the code does about it. Work through "
		      "them one at a time, editing as you go.\n\nThe clauses are already "
		      "established and listed above. Do not retrieve them again -- read the code "
		      "and change it.",
		      carried->len, (long long)carried->len - (long long)missing->len,
		      sp_join(", ", shown));
}
