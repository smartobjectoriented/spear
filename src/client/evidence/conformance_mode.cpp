/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

const Set *conformance_mode_code_tools(void)
{
	static Set *set;

	if (!set)
		set = Set::of("bash", "search_corpus", "read_file", "edit_file", NULL);

	return set;
}

/**
 * @brief Gives the commands that put a file's content in front of the model.
 *
 * `find` and `ls` print paths by the dozen and show none of them.
 *
 * @return The shared set of program names.
 */

static const Set *reading_binary(void)
{
	static Set *set;

	if (!set)
		set = Set::of("cat", "head", "tail", "sed", "awk", "less", "more", "bat", "nl",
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

	return Re::search_p(ASKS, SP_RE_I, text) && Re::search_p(CODE_SUBJECT, SP_RE_I, text);
}

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

CodeReadLedger *CodeReadLedger::create()
{
	CodeReadLedger *self = SP_NEW(CodeReadLedger);

	self->tools = spv_dict();
	self->files = Set::create();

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

static Strv *read_paths(const char *name, const char *value)
{
	Strv *found = Strv::create();
	Strv *stages;
	size_t i;

	if (!sp_streq(name, "bash"))
		return Re::findall_p(SOURCE_PATH, 0, value);

	stages = Re::split_p("[|;&]+|&&", 0, value, 0);

	for (i = 0; i < stages->len; i++) {
		Strv *words = sp_split(stages->items[i], NULL);

		if (words->len &&
		    Set::has(reading_binary(), Strv::at(sp_rsplit_n(words->items[0], "/", 1), -1)))
			found->extend(Re::findall_p(SOURCE_PATH, 0, stages->items[i]));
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
 * @param name       Tool called; one outside conformance_mode_code_tools()
 *                   is ignored.
 * @param arguments  The call's arguments, a dict; NULL for none.
 * @param text       The call's result; not read.
 * @return `self`.
 */

CodeReadLedger *CodeReadLedger::observe(const char *name, const sp_val *arguments,
						 const char *text)
{
	const char *key;
	sp_val *value;

	if (!Set::has(conformance_mode_code_tools(), name))
		return this;

	spv_set_int(this->tools, name, spv_get_int(this->tools, name, 0) + 1);

	/*
	 * Only from the arguments: what the model was shown is what it asked
	 * for, and that is in the call.
	 */

	SPV_DICT_FOREACH(arguments, key, value) {
		(void)key;

		if (spv_is_str(value))
			this->files->update(
				      Set::from_strv(read_paths(name, spv_as_str(value))));
	}

	return this;
}

/**
 * @brief Tells whether any code-reading tool was called.
 *
 * @return true when a file or a call was recorded.
 */

bool CodeReadLedger::read_anything() const
{
	return Set::len(this->files) > 0 || spv_len(this->tools) > 0;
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
	Strv *left = sp_split((const char *)a, ".");
	Strv *right = sp_split((const char *)b, ".");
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

static char *listed(const Set *sections)
{
	Strv *items = Set::items(sections);
	Vec *ordered = Vec::create();
	Strv *shown = Strv::create();
	char *text;
	size_t i;

	for (i = 0; i < items->len; i++)
		ordered->push((void *)items->items[i]);

	ordered->sort(section_order, NULL);

	for (i = 0; i < ordered->len && i < 12; i++)
		shown->push(sp_cat("§", ordered->items[i], NULL));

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

char *conformance_mode_record(const char *answer, const ClauseLedger *clauses,
			      const CodeReadLedger *code, const char *standard_id,
			      const char *revision)
{
	Strv *parts = Strv::create();
	Strv *lines = Strv::create();
	Set *read = clauses->sections->copy();
	Set *cited = conformance_guard_clauses_in(answer);
	Strv *cited_items = Set::items(cited);
	Strv *read_items = Set::items(read);
	Set *cited_not_read = Set::create();
	Set *read_not_cited = Set::create();
	Strv *files = code->files->sorted();
	const char *name;
	size_t i, j;

	if (!sp_empty(standard_id))
		parts->push(standard_id);

	if (!sp_empty(revision))
		parts->push(revision);

	name = parts->len ? sp_join(" ", parts) : "the bound standard";

	for (i = 0; i < cited_items->len; i++) {
		if (!clauses->covers(cited_items->items[i]))
			Set::add(cited_not_read, cited_items->items[i]);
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
			Set::add(read_not_cited, section);
	}

	lines->push("ASSESSMENT RECORD (written by the harness from the turn's own "
			    "tool log; the model neither sees nor writes it)");
	lines->push(sp_fmt("Standard: %s", name));
	lines->push(sp_fmt("Clauses read this turn: %s (%zu)", listed(read),
				   Set::len(read)));
	lines->push(sp_fmt("Clauses cited in the answer: %s (%zu)", listed(cited),
				   Set::len(cited)));

	if (Set::len(cited_not_read))
		lines->push(sp_fmt("  cited but never read: %s — nothing in this turn "
					   "backs those citations",
					   listed(cited_not_read)));

	if (Set::len(read_not_cited))
		lines->push(sp_fmt("  read but not assessed: %s", listed(read_not_cited)));

	if (files->len) {
		char *shown = sp_join(", ", Strv::slice(files, 0, 8));

		if (files->len > 8)
			shown = sp_fmt("%s and %zu more", shown, files->len - 8);

		lines->push(sp_fmt("Source files read: %s (%zu)", shown, files->len));
	} else if (spv_len(code->tools)) {
		int64_t calls = 0;
		const char *tool;
		sp_val *count;

		SPV_DICT_FOREACH(code->tools, tool, count) {
			(void)tool;
			calls += spv_as_int(count, 0);
		}

		lines->push(sp_fmt("Source files read: none identified (%lld code-reading "
					   "calls named no source file)",
					   (long long)calls));
	} else {
		lines->push("Source files read: none");
	}

	if (!code->read_anything())
		lines->push("Verdict: none can be issued — no source file was read, "
				    "so nothing above assesses the implementation");
	else if (!Set::len(read))
		lines->push("Verdict: none can be issued — no clause of the "
				    "standard was read");
	else
		lines->push("Verdict scope: at most the clauses read, on the files "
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

char *conformance_mode_render(const char *answer, const ClauseLedger *clauses,
			      const CodeReadLedger *code, const char *standard_id,
			      const char *revision)
{
	char *body = sp_rstrip(answer ? answer : "");
	char *block = conformance_mode_record(body, clauses, code, standard_id, revision);

	if (!code->read_anything()) {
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

static Strv *sentences(const char *text);

static Set *cited_in(const char *sentence);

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

Strv *conformance_mode_unaddressed_clauses(const char *answer,
						     const Strv *carried)
{
	Strv *left = Strv::create();
	Set *placed = Set::create();
	Strv *parts, *one;
	size_t i, j;

	if (!carried || !carried->len)
		return left;

	parts = sentences(answer ? answer : "");

	for (i = 0; i < parts->len; i++) {
		if (!Re::search_p(SOURCE_PATH, 0, parts->items[i]))
			continue;

		placed->update(cited_in(parts->items[i]));
	}

	one = Set::items(placed);

	for (i = 0; i < carried->len; i++) {
		bool addressed = false;

		for (j = 0; j < one->len && !addressed; j++)
			addressed = covers(one->items[j], carried->items[i]);

		if (!addressed)
			left->push(carried->items[i]);
	}

	return left;
}

/**
 * @brief Collects the clauses a sentence cites, rule suffix kept.
 *
 * @param sentence  Sentence to read.
 * @return The citations.
 */

static Set *cited_in(const char *sentence)
{
	return Set::from_strv(Re::findall_p(CITED, 0, sentence));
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

	root = (char *)Strv::at(sp_split_n(cited, "-", 1), 0);
	kin = sp_contains(cited, "-");
	base = (char *)Strv::at(sp_split_n(carried, "-", 1), 0);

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

static Strv *sentences(const char *text)
{
	Strv *parts = Re::split_p("(?<=[.!?])\\s+|\\n+", 0, text ? text : "", 0);
	Strv *kept = Strv::create();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (!sp_empty(sp_strip(parts->items[i])))
			kept->push(parts->items[i]);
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

char *conformance_mode_clause_demand(const Strv *missing,
				     const Strv *carried)
{
	Strv *shown = Strv::create();
	size_t i;

	for (i = 0; i < missing->len && i < 10; i++)
		shown->push(sp_cat("§", missing->items[i], NULL));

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
