/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a turn asked about, and where its work is allowed to land.
 *
 * A question is not a write, a named target is not the tree, and this
 * project is not the disk. Reading a sibling target to understand a shared
 * mechanism stays free: only writing to a sibling, and searching outside the
 * project, are bounded here.
 */

#include <client/task/classification/request_scope.h>

#include <sys/stat.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>
#include <common/sp_time.h>

#include <client/task/classification/request_intent.h>

/*
 * The words a request names things with. Deliberately permissive: a token
 * only matters when it is also the distinguishing part of a file name.
 */

#define TOKEN_RE Re::compile("[A-Za-z0-9][A-Za-z0-9_.-]*[A-Za-z0-9]|[A-Za-z0-9]", 0)

/*
 * The operator widened the scope in so many words: a target family named in
 * the plural with a quantifier, "everywhere", or an explicit grant beyond the
 * named file.
 */

#define BROADENED_RE \
	Re::compile( \
		"\\b(?:all|every|each)\\s+(?:of\\s+the\\s+|the\\s+)?(?:\\w+[\\s-]){0,2}" \
		"?(?:platforms?|targets?|boards?|variants?|configurations?|configs?|mod" \
		"ules?|machines?|architectures?|archs?|files?|places?|occurrences?|inst" \
		"ances?|backends?|drivers?|flavou?rs?|builds?)\\b|\\beverywhere\\b|\\ba" \
		"cross\\s+(?:the\\s+)?(?:board|tree|codebase|repo)\\b|\\b(?:toutes?|tou" \
		"s)\\s+les\\s+\\w+|\\bpartout\\b|\\b(?:authori[sz]ed|allowed|permitted|" \
		"free|may|can)\\b(?!\\s+(?:not|never)\\b)(?:\\s+\\S+){0,3}?\\s+(?:modif" \
		"y|change|edit|touch|update|create|add|write)\\b(?:\\s+\\S+){0,4}?\\s+(" \
		"?:related|other|sibling|neighbou?ring|adjacent|any|new)\\s+(?:\\S+\\s+" \
		")?(?:modules?|files?|sources?)\\b|\\b(?:autoris[ée]e?s?|peux|pouvez)\\" \
		"b(?!\\s+pas\\b)(?:\\s+\\S+){0,3}?\\s+(?:modifier|changer|cr[ée]er|ajo" \
		"uter|toucher)\\b(?:\\s+\\S+){0,4}?\\s+(?:modules?|fichiers?)\\s+(?:voi" \
		"sins|li[ée]s|connexes|associ[ée]s)\\b", \
		SP_RE_I)

/*
 * Names that denote shared implementation by convention, not a member of a
 * target family.
 */

static Set *shared_names_cache;

#define SHARED_NAMES \
	words_of(&shared_names_cache, \
		 "common shared generic default base core include lib all util utils")

/* How many analogous entries make a family: three is a pattern somebody set up. */

#define FAMILY_MIN 3

/* Where the harness writes the tool results of a turn into its own history. */

#define HARNESS_SUFFIX Re::compile("\\n\\s*\\[Tools executed during this turn", SP_RE_S)

/* Words that name nothing, whatever a tree calls its files. */

static Set *stopwords_cache;

#define STOPWORDS \
	words_of(&stopwords_cache, \
		 "a an and are as at be by can could do does for from have how i if in " \
		 "instead is it its make me my no not of on or our please should so that " \
		 "the then this to us we what when where which why will with would yes you")

/*
 * A path the operator wrote out. Only a path with a directory counts: a bare
 * file name exists once per member of a family.
 */

#define DESIGNATED_PATH Re::compile("/?(?:[\\w.+@-]+/)+[\\w.+@-]+", 0)

static Set *write_verbs_cache;

#define WRITE_VERBS \
	words_of(&write_verbs_cache, \
		 "modify modifies modified modifying edit edits edited editing change changes " \
		 "changed changing fix fixes fixed fixing update updates updated updating patch " \
		 "patches patched patching write writes rewrite rewrites rewriting refactor " \
		 "refactors refactoring touch correct corrects corrected correcting implement " \
		 "implements implementing add adds adding extend extends extending adjust " \
		 "adjusts adjusting amend amends amending repair repairs repairing rework " \
		 "reworks reworking create creates creating rename renames renaming delete " \
		 "deletes deleting remove removes removing replace replaces replacing move " \
		 "moves moving tweak tweaks tweaking alter alters altering improve improves " \
		 "improving clean cleans cleaning complete completes completing finish finishes " \
		 "put insert inserts inserting " \
		 "modifie modifier modifiez corrige corriger corrigez ajoute ajouter ajoutez " \
		 "change changer changez édite éditer éditez complète compléter complétez " \
		 "crée créer créez supprime supprimer supprimez remplace remplacer remplacez " \
		 "touche toucher touchez écris écrire écrivez implémente implémenter " \
		 "implémentez adapte adapter adaptez modifié modifiée modifiés modifiées " \
		 "corrigé corrigée corrigés corrigées édité éditée édités éditées")

/*
 * Words that grant writing as a state, not an action. The grant holds to the
 * end of its sentence unless a contrast ends it.
 */

static Set *grant_words_cache;

#define GRANT_WORDS \
	words_of(&grant_words_cache, \
		 "authorized authorised allowed permitted writable editable " \
		 "autorise autoriser autorisez autorisé autorisée autorisés autorisées")

static Set *forbid_words_cache;

#define FORBID_WORDS \
	words_of(&forbid_words_cache, \
		 "forbidden prohibited off-limits interdit interdite interdits interdites")

/* Words after which a path is read, compared with or copied from, not changed. */

static Set *reference_words_cache;

#define REFERENCE_WORDS \
	words_of(&reference_words_cache, \
		 "see cf compare compared comparing like read reading look looking check " \
		 "checking consult mirror mirrors mirroring match matching follow following " \
		 "similar reference referencing use using based model example against versus vs " \
		 "inspired per unlike inspect inspects inspecting read-only readonly reuse " \
		 "reuses reusing reutilise réutilise réutiliser " \
		 "voir vois comme lire lis compare comparer selon modèle exemple inspecte " \
		 "inspecter inspectez consulte consulter lecture")

static Set *negations_cache;

#define NEGATIONS \
	words_of(&negations_cache, \
		 "not no never without except excluding nor don't dont doesn't won't avoid " \
		 "ne pas jamais sans sauf ni")

/* Words that end the reach of a verb: what follows is another statement. */

static Set *clause_breaks_cache;

#define CLAUSE_BREAKS \
	words_of(&clause_breaks_cache, \
		 "but so that because since when while until unless if where which whereas " \
		 "after before then also mais pour car quand si avant après puis lorsque " \
		 "puisque où dont")

/*
 * Clause breaks that make what follows hypothetical: a path there is not
 * asked for by a verb further on.
 */

static Set *conditionals_cache;

#define CONDITIONALS \
	words_of(&conditionals_cache, "if unless when whether si quand lorsque")

/* Clause breaks that also end a grant: what follows is set against it. */

static Set *contrasts_cache;

#define CONTRASTS \
	words_of(&contrasts_cache, \
		 "but whereas however otherwise mais cependant toutefois sinon")

/*
 * What a negated verb after a path may take as its object and still mean
 * that path: "x.c -- do not touch it".
 */

static Set *back_references_cache;

#define BACK_REFERENCES \
	words_of(&back_references_cache, \
		 "it them this that these those anything nothing here there its at in " \
		 "le la les y rien")

static Set *leave_words_cache;

#define LEAVE_WORDS words_of(&leave_words_cache, "leave laisse laisser laissez")

/* After a path, these words say it is to be left as it is. */

#define LEFT_ALONE \
	Re::compile( \
		"^(?:\\S+\\s+){0,2}?(?:unchanged|untouched|intact|alone|as\\s+is|tel\\s" \
		"+quel|inchangé)", \
		SP_RE_I)

/* After a path, these say it is only to be read. */

#define READ_ONLY \
	Re::compile( \
		"^[(\\[]?(?:read[-\\s]?only|reference[-\\s]only|for\\s+reference|(?:en\\" \
		"s+)?lecture\\s+seule|pour\\s+r[ée]f[ée]rence)", \
		SP_RE_I)

/* A list item, and a heading: each starts a statement of its own. */

#define ITEM Re::compile("^\\s*(?:[-*•+]|\\d+[.)])\\s", 0)
#define HEADING Re::compile("^\\s*#", 0)

/*
 * How many words a negation reaches forward to a verb: "do not ever touch",
 * but not "do not hesitate to fix".
 */

#define NEGATION_REACH 2

/*
 * What wraps a word in prose. A leading dot is kept, it is part of ./x; a
 * trailing one ends the sentence.
 */

#define WRAPPING "`'\"()[]{}<>,;:!?*"

/* Programs whose destination is the last operand. */

static Set *last_operand_writers_cache;

#define LAST_OPERAND_WRITERS words_of(&last_operand_writers_cache, "cp mv install ln rsync")

/* Programs every operand of which is a target in its own right. */

static Set *all_operand_writers_cache;

#define ALL_OPERAND_WRITERS \
	words_of(&all_operand_writers_cache, \
		 "rm rmdir touch mkdir truncate chmod chown tee unlink shred")

#define REDIRECT Re::compile("^\\d*>{1,2}\\|?(.*)$", 0)

/*
 * Bounds of every walk a safety scan performs, checked as entries arrive:
 * entries visited, and wall seconds.
 */

#define SCAN_MAX_ENTRIES 100000
#define SCAN_MAX_SECONDS 0.5

/*
 * A directory a scan could not list in full is named in a target list by
 * this marker, which is not a path.
 */

#define SCAN_CUT "\x01scan-cut\x01"

#define WORD_PATH Re::compile("[\\w./-]*/[\\w./-]+|[\\w-]+\\.[A-Za-z]\\w{0,6}", 0)

#define VARIABLE Re::compile("\\$(?:\\{(\\w+)\\}|(\\w+))", 0)
#define LITERAL_ASSIGNMENT Re::compile("^([A-Za-z_]\\w*)=([^$`]*)$", 0)

/* Commands that walk a tree: pointed outside the project, a search of another's disk. */

static Set *searchers_cache;

#define SEARCHERS \
	words_of(&searchers_cache, "find locate mlocate plocate fd fdfind tree du rg ag ack")

#define RECURSIVE_FLAG Re::compile("^-(?:[a-zA-Z]*[rR][a-zA-Z]*|-recursive)$", 0)

#define PATH_TOKEN \
	Re::compile( \
		"(?:~|\\$HOME|\\$\\{HOME\\})(?:/[^\\s'\\\";|&<>()]*)?|/[^\\s'\\\";|&<>(" \
		")]*", \
		0)

static Set *shell_keywords_cache;

#define SHELL_KEYWORDS \
	words_of(&shell_keywords_cache, "do then else elif time ! { ( exec nohup env sudo command")

/* The places a tree says how it is built, in the order they are worth reading. */

static const char *const TOP_LEVEL_BUILD[] = {
	"Makefile", "makefile", "GNUmakefile", "CMakeLists.txt", "meson.build", "build.sh",
	"Cargo.toml", "go.mod", "package.json", "pyproject.toml", "setup.py", "configure",
	"env.sh", NULL,
};

static const char *const SCRIPT_DIRS[] = { "scripts", "script", "tools", "bin", "build", NULL };

static const char *const CI_AND_DOCS[] = {
	".gitlab-ci.yml", ".github/workflows", "Jenkinsfile", ".travis.yml",
	"azure-pipelines.yml", "README.md", "README.rst", "README", "README.txt",
	"BUILDING.md", "INSTALL.md", "CONTRIBUTING.md", "doc", "docs", NULL,
};

#define ENTRY_RE \
	Re::compile("(?:^|[-_])(?:build|make|compile|test|check|run)(?:[-_.]|$)", SP_RE_I)

/* The shell's own words for "that program is not there". */

#define MISSING_RE \
	Re::compile("(?:command not found|No such file or directory|not found)\\s*$", SP_RE_M)

/**
 * @brief What a cue makes of the paths after it.
 */

enum cue {
	CUE_NEUTRAL,
	CUE_WRITE,
	CUE_REFERENCE,
	CUE_PROHIBIT,
};

/**
 * @brief Where a line of the operator's words starts, for its first word.
 */

struct line_start {
	bool start;   /**< The word opens a line. */
	bool blank;   /**< A blank line precedes it. */
	bool item;    /**< The line is a list item. */
	bool heading; /**< The line is a heading. */
};

/**
 * @brief A line start, and the index of the line's first word.
 */

struct line_record {
	size_t at;
	struct line_start start;
};

/**
 * @brief The operator's words, and where each line starts.
 */

struct lines {
	Strv *words;
	struct line_start *starts; /**< One per word, plus one past the end. */
};

/**
 * @brief One path of the operator's words and what was asked of it.
 */

struct designation {
	const char *path;
	enum cue state;
	size_t index;	  /**< Position of the path among the words. */
	bool conditional; /**< Written in a hypothetical clause. */
};

/**
 * @brief Gives a set of words, built once from a space-separated list.
 *
 * @param cache  Where the set is kept between calls.
 * @param words  The words, separated by white space.
 * @return The shared set, never modified.
 */

static const Set *words_of(Set **cache, const char *words)
{
	if (!*cache)
		*cache = Set::from_strv(sp_split(words, NULL));

	return *cache;
}

/**
 * @brief Gives the operator's words, without the tool transcript history appends.
 *
 * @param text  A stored user message; NULL reads as "".
 * @return The text up to the transcript marker.
 */

char *RequestScope::operator_text(const char *text)
{
	Match *match;

	text = sp_or(text, "");
	match = HARNESS_SUFFIX->search(text);

	return match ? sp_strndup(text, (size_t)Match::start(match, 0)) : sp_strdup(text);
}

/**
 * @brief Gives the tokens a request could be naming a target with.
 *
 * @param text  The request; NULL reads as "".
 * @return The case-folded tokens longer than one character that are not
 *         stop words.
 */

Set *RequestScope::get_anchors(const char *text)
{
	Strv *tokens = Re::findall(TOKEN_RE, RequestScope::operator_text(text));
	Set *found = Set::create();
	const char *folded;
	size_t i;

	for (i = 0; tokens && i < tokens->len; i++) {
		folded = sp_casefold(tokens->items[i]);

		if (sp_cplen(tokens->items[i]) > 1 && !Set::has(STOPWORDS, folded))
			Set::add(found, folded);
	}

	return found;
}

/**
 * @brief Tells whether the operator asked for the change on every member of a family.
 *
 * @param text  The request; NULL reads as "".
 * @return true for a quantified family ("all platforms"), "everywhere", or an
 *         explicit grant to change related files.
 */

bool RequestScope::get_broadened(const char *text)
{
	return BROADENED_RE->search(RequestScope::operator_text(text)) != NULL;
}

/**
 * @brief Takes the wrapping of prose off a word.
 *
 * @param raw  A word as written.
 * @return The word without quotes, brackets and punctuation around it.
 */

static char *bare(const char *raw)
{
	return sp_rstrip_chars(sp_lstrip_chars(raw, WRAPPING), WRAPPING ".");
}

/**
 * @brief Reads a word as a path the operator wrote.
 *
 * @param word  A word as written.
 * @return The path, "" when the word is not a path with a directory.
 */

static const char *path_word(const char *word)
{
	word = bare(word);

	if (sp_contains(word, "://") || !DESIGNATED_PATH->fullmatch(word))
		return "";

	return word;
}

/**
 * @brief Tells whether a word closes its statement.
 *
 * @param raw  A word as written.
 * @return true when it ends with ".", ";", "!" or "?" inside its closing quotes.
 */

static bool ends_statement(const char *raw)
{
	const char *word = sp_rstrip_chars(raw, "`'\")]}>*");

	return sp_endswith(word, ".") || sp_endswith(word, ";") || sp_endswith(word, "!") ||
	       sp_endswith(word, "?");
}

/**
 * @brief Gives a word as the cue lists spell it.
 *
 * @param raw  A word as written.
 * @return The bare word, case-folded, without an elided French article.
 */

static char *cue_word(const char *raw)
{
	char *word = sp_replace(sp_casefold(bare(raw)), "\xE2\x80\x99", "'");

	return Re::sub_p("^(?:n|l|d|t|j|s|m|c|qu)'", 0, "", word, 0);
}

/**
 * @brief Cuts the operator's words into words, and marks where each line starts.
 *
 * A list item's marker is not a word; an item with nothing after its marker
 * counts as the word "-".
 *
 * @param text  The request.
 * @return The words and their line starts.
 */

static struct lines split_lines(const char *text)
{
	Strv *lines = sp_splitlines(RequestScope::operator_text(text), false);
	Strv *words = Strv::create();
	Vec *records = Vec::create();
	struct line_record *record;
	Strv *found;
	Match *item;
	struct lines result;
	const char *line;
	bool blank = false;
	size_t i;

	for (i = 0; i < lines->len; i++) {
		line = lines->items[i];
		found = Re::findall_p("\\S+", 0, line);

		if (!found->len) {
			blank = true;
			continue;
		}

		item = ITEM->match(line);

		if (item) {
			found = Re::findall_p("\\S+", 0, line + Match::end(item, 0));

			if (!found->len)
				found = Strv::of("-", NULL);
		}

		record = SP_NEW(struct line_record);
		record->at = words->len;
		record->start.start = true;
		record->start.blank = blank;
		record->start.item = item != NULL;
		record->start.heading = HEADING->match(line) != NULL;
		records->push(record);
		words->extend(found);
		blank = false;
	}

	result.words = words;
	result.starts = SP_NEW_N(struct line_start, words->len + 1);

	for (i = 0; i < records->len; i++) {
		record = static_cast<struct line_record*>(records->items[i]);
		result.starts[record->at] = record->start;
	}

	return result;
}

/**
 * @brief Tells whether a word opens a new statement: a blank line, an item or a heading.
 *
 * @param lines     The operator's words.
 * @param position  Index of the word.
 * @return true when the word starts such a line.
 */

static bool opens_statement(const struct lines *lines, size_t position)
{
	const struct line_start *start = &lines->starts[position];

	return start->start && (start->blank || start->item || start->heading);
}

/**
 * @brief Gives the cue a path ahead of any takes from the rest of its clause.
 *
 * Further paths are part of the same list while only list words join them:
 * "a/x.c, a/y.c and a/z.c are authorised" designates all three, "move
 * a/x.c into a/y.c and fix it" only the last.
 *
 * @param lines  The operator's words.
 * @param index  Position of the path.
 * @return The cue.
 */

static enum cue trailing_cue(const struct lines *lines, size_t index)
{
	const Strv *words = lines->words;
	static const Set *list_words;
	ssize_t negated = -1;
	bool listing = true;
	const char *raw, *word, *following;
	size_t position;

	if (!list_words)
		list_words = Set::of("", ",", "&", "and", "or", "et", "ou", "as", "well", NULL);

	for (position = index + 1; position < words->len; position++) {
		if (opens_statement(lines, position))
			return CUE_NEUTRAL;

		raw = words->items[position];
		word = cue_word(raw);

		if (negated >= 0 && (ssize_t)position - negated > NEGATION_REACH)
			return CUE_NEUTRAL;

		if (Set::has(WRITE_VERBS, word) || Set::has(GRANT_WORDS, word)) {
			if (negated < 0)
				return CUE_WRITE;

			/*
			 * "x.c: do not touch it" forbids x.c; "x.c, without
			 * changing what the model reads" forbids something else,
			 * named after the verb.
			 */

			following = position + 1 < words->len && !ends_statement(raw) ?
					    cue_word(words->items[position + 1]) : "";

			return sp_empty(following) || Set::has(BACK_REFERENCES, following) ?
				       CUE_PROHIBIT : CUE_NEUTRAL;
		}

		if (Set::has(FORBID_WORDS, word))
			return CUE_PROHIBIT;

		if (*path_word(raw)) {
			if (!listing)
				return CUE_NEUTRAL;
		} else if (Set::has(NEGATIONS, word) && !sp_endswith(raw, ",")) {
			negated = (ssize_t)position;
		} else if (Set::has(REFERENCE_WORDS, word) || Set::has(CLAUSE_BREAKS, word)) {
			return CUE_NEUTRAL;
		}

		listing = listing && (*path_word(raw) || Set::has(list_words, word));

		/*
		 * A comma after the path's own words closes its clause; a comma
		 * on the path itself still binds it to what follows.
		 */

		if (ends_statement(raw) || (sp_endswith(raw, ",") && !*path_word(raw)))
			return CUE_NEUTRAL;
	}

	return CUE_NEUTRAL;
}

/**
 * @brief Gives every path in the operator's words with what was asked of it, in order.
 *
 * Read left to right: a write verb makes the paths after it targets, a
 * reference word makes them things to read, a negation before a verb (or
 * directly before the path) makes them things not to touch. A clause break
 * or the end of a sentence clears the cue. A path ahead of any cue takes the
 * first cue after it in its clause.
 *
 * A blank line or a heading starts afresh. A list item is a statement of its
 * own that takes the cue its list was introduced with.
 *
 * @param text  The request.
 * @return Vector of `struct designation *`.
 */

static Vec *designations(const char *text)
{
	struct lines lines = split_lines(text);
	const Strv *words = lines.words;
	Vec *found = Vec::create();
	enum cue cue = CUE_NEUTRAL, lead = CUE_NEUTRAL, state;
	ssize_t negated = -1;
	bool grant = false, listing = false, conditional = false;
	const struct line_start *start;
	struct designation *designation;
	const char *raw, *path, *word, *rest;
	size_t index;

	for (index = 0; index < words->len; index++) {
		raw = words->items[index];
		start = &lines.starts[index];

		if (start->start) {
			/*
			 * The cue a list's items take is the one its
			 * introduction ended with: the last line before the
			 * first item.
			 */

			if (start->item && !listing)
				lead = cue;

			listing = start->item;

			if (start->item) {
				cue = lead;
				negated = -1;
				grant = lead != CUE_NEUTRAL;
			} else if (start->blank || start->heading) {
				cue = CUE_NEUTRAL;
				negated = -1;
				grant = false;
			}

			conditional = conditional && !(start->item || start->blank || start->heading);
		}

		path = path_word(raw);
		word = cue_word(raw);

		if (*path) {
			state = negated >= 0 && (ssize_t)index - negated == 1 ? CUE_PROHIBIT : cue;
			rest = sp_join(" ", Strv::slice(words, (int64_t)index + 1,
							  (int64_t)index + 4));

			if (LEFT_ALONE->match(rest))
				state = CUE_PROHIBIT;
			else if (state == CUE_WRITE && READ_ONLY->match(rest))
				state = CUE_REFERENCE;

			designation = SP_NEW(struct designation);
			designation->path = path;
			designation->state = state;
			designation->index = index;
			designation->conditional = conditional;
			found->push(designation);
		} else if (Set::has(NEGATIONS, word) && !sp_endswith(raw, ",")) {
			negated = (ssize_t)index;
			cue = cue != CUE_PROHIBIT ? CUE_NEUTRAL : cue;
			grant = grant && cue == CUE_PROHIBIT;
		} else if (Set::has(WRITE_VERBS, word) || Set::has(GRANT_WORDS, word)) {
			cue = negated >= 0 && (ssize_t)index - negated <= NEGATION_REACH ?
				      CUE_PROHIBIT : CUE_WRITE;
			grant = Set::has(GRANT_WORDS, word);
			negated = -1;
		} else if (Set::has(FORBID_WORDS, word)) {
			cue = CUE_PROHIBIT;
			negated = -1;
			grant = true;
		} else if (Set::has(REFERENCE_WORDS, word)) {
			cue = CUE_REFERENCE;
			negated = -1;
			grant = false;
		} else if (Set::has(LEAVE_WORDS, word)) {
			cue = CUE_PROHIBIT;
			negated = -1;
			grant = false;
		} else if (Set::has(CONTRASTS, word) || Set::has(CONDITIONALS, word) ||
			   (Set::has(CLAUSE_BREAKS, word) && !grant)) {
			cue = CUE_NEUTRAL;
			negated = -1;
			grant = false;
		}

		if (Set::has(CONDITIONALS, word))
			conditional = true;
		else if (Set::has(CLAUSE_BREAKS, word) || Set::has(WRITE_VERBS, word))
			conditional = false;

		if (negated >= 0 && (ssize_t)index - negated > NEGATION_REACH)
			negated = -1;

		if (ends_statement(raw)) {
			cue = CUE_NEUTRAL;
			negated = -1;
			grant = false;
			conditional = false;
		}
	}

	for (index = 0; index < found->len; index++) {
		designation = static_cast<struct designation*>(found->items[index]);

		if (designation->state == CUE_NEUTRAL && !designation->conditional &&
		    !ends_statement(words->items[designation->index]))
			designation->state = trailing_cue(&lines, designation->index);
	}

	return found;
}

/**
 * @brief Gives the canonical form of a path, or its normal form when that fails.
 *
 * @param path  Any path.
 * @return The path with its links resolved as far as it exists.
 */

static char *realpath_of(const char *path)
{
	char *real = sp_path_realpath(path);

	if (!real) {
		sp_err_clear();
		real = sp_path_normpath(path);
	}

	return real;
}

/**
 * @brief Gives the one name a path has in the project.
 *
 * The directories are resolved, so `./a/../b/x` and an absolute spelling
 * meet; the file itself is not, so a link names nothing. A path outside the
 * project or a word with shell syntax in it (glob, variable, home) names
 * nothing either.
 *
 * @param root    Project root.
 * @param path    Path, absolute or relative to the root.
 * @param follow  Resolve the file too: what a prohibition names is the file
 *                behind every spelling of it, links included.
 * @return The canonical path, "" when it has none.
 */

static const char *canonical(const char *root, const char *path, bool follow)
{
	const char *base, *full, *key;

	if (sp_empty(root) || sp_empty(path) || strpbrk(path, "*?[]$~{}"))
		return "";

	base = realpath_of(root);
	full = sp_path_normpath(sp_path_isabs(path) ? path : sp_path_join(root, path, NULL));

	if (follow)
		key = realpath_of(full);
	else if (sp_fs_is_link(full))
		return "";
	else
		key = sp_path_join(realpath_of(sp_path_dirname(full)), sp_path_basename(full),
				   NULL);

	if (!sp_startswith(key, sp_cat(sp_rstrip_chars(base, "/"), "/", NULL)))
		return "";

	return key;
}

/**
 * @brief Gives the paths the operator wrote out, sorted by what was asked of them.
 *
 * Only a path with a directory counts. A path both asked for and forbidden is
 * forbidden; a path only read, compared or quoted as an example is in
 * neither set. Directories are resolved on disk to name each path once.
 *
 * @param text        The request; NULL reads as "".
 * @param root        Project root the paths are read against.
 * @param writes      Receives the canonical paths to change.
 * @param prohibited  Receives the canonical paths not to touch.
 */

void RequestScope::designated_paths(const char *text, const char *root, Set **writes,
				    Set **prohibited)
{
	Vec *found = designations(text);
	Set *asked = Set::create();
	Set *forbidden = Set::create();
	Strv *keys;
	struct designation *designation;
	const char *key;
	size_t i;

	for (i = 0; i < found->len; i++) {
		designation = static_cast<struct designation*>(found->items[i]);

		if (designation->state == CUE_WRITE)
			Set::add(asked, canonical(root, designation->path, false));
		else if (designation->state == CUE_PROHIBIT)
			Set::add(forbidden, canonical(root, designation->path, true));
	}

	/* A path asked for and forbidden is forbidden, whichever spelling it had. */

	*writes = Set::create();
	keys = Set::items(asked);

	for (i = 0; i < keys->len; i++) {
		key = keys->items[i];

		if (*key && !Set::has(forbidden, canonical(root, key, true)))
			Set::add(*writes, key);
	}

	Set::del(forbidden, "");
	*prohibited = forbidden;
}

/**
 * @brief Creates an empty scope.
 *
 * @return A scope with "" strings, empty collections and `broadened` false.
 */

RequestScope *RequestScope::create()
{
	RequestScope *self = SP_NEW(RequestScope);

	self->root = "";
	self->text = "";
	self->anchors = Set::create();
	self->broadened = false;
	self->extra_roots = Strv::create();
	self->referents = Set::create();
	self->designated = Set::create();
	self->prohibited = Set::create();

	return self;
}

/**
 * @brief Gives the scope of the current turn.
 *
 * A follow-up that only says "yes, do it" names nothing: what it agrees to
 * was named by the turn before, so that turn's words are read too. Any other
 * turn stands on its own words.
 *
 * @param current      The operator's current request.
 * @param previous     The operator's previous request; NULL or "" for none.
 * @param root         Project root; NULL reads as "".
 * @param extra_roots  Further trees of the project; NULL for none.
 * @param referents    The workspace's name and the declared project ids;
 *                     NULL for none.
 * @return The scope.
 */

RequestScope *RequestScope::of(const char *current, const char *previous, const char *root,
				       const Strv *extra_roots,
				       const Strv *referents)
{
	RequestScope *self = RequestScope::create();
	const char *words;
	size_t i;

	current = RequestScope::operator_text(current);
	words = current;

	if (!sp_empty(previous) && request_intent_follow_up(current))
		words = sp_cat(RequestScope::operator_text(previous), "\n", current, NULL);

	self->root = sp_or(root, "");
	self->text = words;
	self->anchors = RequestScope::get_anchors(words);
	self->broadened = RequestScope::get_broadened(words);
	RequestScope::designated_paths(words, self->root, &self->designated, &self->prohibited);

	if (extra_roots)
		self->extra_roots = extra_roots->copy();

	for (i = 0; referents && i < referents->len; i++)
		Set::add(self->referents, sp_casefold(referents->items[i]));

	return self;
}

/**
 * @brief Gives every tree the project is made of.
 *
 * @return `root` then `extra_roots`, without the empty ones.
 */

Strv *RequestScope::roots() const
{
	Strv *roots = Strv::create();
	size_t i;

	if (!sp_empty(this->root))
		roots->push(this->root);

	for (i = 0; this->extra_roots && i < this->extra_roots->len; i++) {
		if (!sp_empty(this->extra_roots->items[i]))
			roots->push(this->extra_roots->items[i]);
	}

	return roots;
}

/**
 * @brief Splits a directory entry's name into its stem and its extension.
 *
 * The extension starts at the first dot; a name that starts with a dot has
 * none.
 *
 * @param name  Entry name.
 * @param stem  Receives the stem.
 * @param ext   Receives the extension, dot included, or "".
 */

static void split_name(const char *name, const char **stem, const char **ext)
{
	const char *dot = strchr(name, '.');

	if (!dot || dot == name) {
		*stem = name;
		*ext = "";
	} else {
		*stem = sp_strndup(name, (size_t)(dot - name));
		*ext = dot;
	}
}

/**
 * @brief Lists a directory without its hidden entries.
 *
 * @param directory  Directory to list.
 * @return Vector of `Dirent *`, empty when it cannot be listed.
 */

static Vec *entries(const char *directory)
{
	Vec *listed = sp_fs_scandir(directory);
	Vec *kept = Vec::create();
	Dirent *entry;
	size_t i;

	if (!listed) {
		sp_err_clear();

		return kept;
	}

	for (i = 0; i < listed->len; i++) {
		entry = static_cast<Dirent*>(listed->items[i]);

		if (!sp_startswith(entry->name, "."))
			kept->push(entry);
	}

	return kept;
}

/**
 * @brief Gives the part of a name that differs within a family.
 *
 * @param name  Entry name.
 * @param head  Case-folded text before the member.
 * @param tail  Case-folded text after the member.
 * @return The case-folded member, "" when the name is not of that shape.
 */

static const char *member_of(const char *name, const char *head, const char *tail)
{
	size_t len, head_len = strlen(head), tail_len = strlen(tail);

	name = sp_casefold(name);
	len = strlen(name);

	if (len <= head_len + tail_len || !sp_startswith(name, head) || !sp_endswith(name, tail))
		return "";

	return sp_strndup(name + head_len, len - head_len - tail_len);
}

/**
 * @brief Tells whether `candidate` is `sibling` with `anchor` swapped out.
 *
 * alpha.cfg -> beta.cfg gives ("", ".cfg"); a_guest.cfg -> b_x_guest.cfg
 * gives ("", "_guest.cfg"); net-x.mk -> app.mk gives nothing, the rest of the
 * name differing too.
 *
 * @param sibling    Name bearing the anchor.
 * @param anchor     Case-folded anchor.
 * @param candidate  Name being judged.
 * @param head       Receives the case-folded text before the member.
 * @param tail       Receives the case-folded text after the member.
 * @return true when the candidate is another member of the family.
 */

static bool affix(const char *sibling, const char *anchor, const char *candidate,
		  const char **head, const char **tail)
{
	const char *folded = sp_casefold(sibling);
	const char *member;
	ssize_t at = sp_find(folded, anchor);

	if (at < 0)
		return false;

	/*
	 * Head and tail are cut from the folded name the anchor was found in:
	 * folding can change the length of what precedes it ("ß" is "ss").
	 */

	*head = sp_strndup(folded, (size_t)at);
	*tail = sp_strdup(folded + at + strlen(anchor));
	member = member_of(candidate, *head, *tail);

	/*
	 * The member must be a name in its own right, and not the anchor
	 * wearing a suffix: "alpha_guest" is a variant of "alpha".
	 */

	if (!*member || sp_contains(member, anchor) ||
	    !Re::fullmatch_p("[a-z0-9][a-z0-9_-]*", 0, member))
		return false;

	return true;
}

/**
 * @brief Gives the names of the visible entries of a directory.
 *
 * @param path  Directory.
 * @return The names, empty when it cannot be listed.
 */

static Set *children(const char *path)
{
	Vec *listed = entries(path);
	Set *names = Set::create();
	size_t i;

	for (i = 0; i < listed->len; i++)
		Set::add(names, ((Dirent *)listed->items[i])->name);

	return names;
}

/**
 * @brief Tells whether two directories hold the same kind of thing.
 *
 * Two members of one family are laid out alike, each carrying the same
 * handful of files. Two directories that share only sub-directories are not:
 * targets share files.
 *
 * @param first   One directory.
 * @param second  The other.
 * @return true when they share a file and at least half of their names.
 */

static bool alike(const char *first, const char *second)
{
	Set *a = children(first), *b = children(second);
	Set *shared;
	Strv *names;
	bool has_file = false;
	size_t i;

	if (!Set::len(a) || !Set::len(b))
		return false;

	shared = a->intersection(b);
	names = Set::items(shared);

	for (i = 0; i < names->len && !has_file; i++)
		has_file = sp_fs_is_file(sp_path_join(first, names->items[i], NULL));

	if (!has_file)
		return false;

	return Set::len(shared) * 2 >= Set::len(a->union_(b));
}

/**
 * @brief Gives the entries of a directory that are of the same kind as a component.
 *
 * @param directory         Directory holding the component.
 * @param component         Name being judged.
 * @param ext               Its extension.
 * @param candidate_is_dir  Whether it is, or would be, a directory.
 * @return Vector of `Dirent *`: the other entries with the same
 *         extension and the same kind.
 */

static Vec *analogous_entries(const char *directory, const char *component,
					const char *ext, bool candidate_is_dir)
{
	Vec *listed = entries(directory);
	Vec *analogous = Vec::create();
	Dirent *entry;
	const char *stem, *entry_ext;
	size_t i;

	for (i = 0; i < listed->len; i++) {
		entry = static_cast<Dirent*>(listed->items[i]);
		split_name(entry->name, &stem, &entry_ext);

		if (!sp_streq(entry->name, component) &&
		    entry->get_is_dir(true) == candidate_is_dir && sp_streq(entry_ext, ext))
			analogous->push(entry);
	}

	return analogous;
}

/**
 * @brief Gives the distinct segments of a stem, sorted.
 *
 * @param stem  Case-folded stem.
 * @return The pieces between "_", "." and "-".
 */

static Strv *segments_of(const char *stem)
{
	return (Set::from_strv(Re::split_p("[_.-]", 0, stem, 0)))->sorted();
}

/**
 * @brief Finds the anchor-bearing entry `component` is an analogue of.
 *
 * `places` are words that name where the target is rather than which file
 * it is: the project and the directories on the target's own path. Such a
 * word does not make a file of the same stem the named target; naming that
 * file in full does.
 *
 * @param directory  Directory holding the component.
 * @param component  Name being judged.
 * @param scope      Scope of the turn.
 * @param places     Case-folded words that name a place.
 * @param neighbour  Receives the anchor-bearing entry's name.
 * @param anchor_out Receives the anchor.
 * @return true when the component is another member of an anchor's family.
 */

static bool sibling_of(const char *directory, const char *component,
		       const RequestScope *scope, const Set *places,
		       const char **neighbour, const char **anchor_out)
{
	const char *stem, *ext, *path, *entry_stem, *entry_ext, *head, *tail, *anchor;
	Vec *analogous;
	Set *segments, *members;
	Strv *anchors;
	Dirent *entry, *item;
	bool candidate_is_dir;
	size_t i, j, k;

	split_name(component, &stem, &ext);

	if (Set::has(SHARED_NAMES, sp_casefold(stem)))
		return false;

	path = sp_path_join(directory, component, NULL);
	candidate_is_dir = sp_fs_is_dir(path) || (!sp_fs_exists(path) && !*ext);
	analogous = analogous_entries(directory, component, ext, candidate_is_dir);

	if (analogous->len + 1 < FAMILY_MIN)
		return false;

	for (i = 0; i < analogous->len; i++) {
		entry = static_cast<Dirent*>(analogous->items[i]);
		split_name(entry->name, &entry_stem, &entry_ext);
		entry_stem = sp_casefold(entry_stem);

		/* Only a whole segment of the neighbour's name is an anchor. */

		segments = Set::from_strv(Re::split_p("[_.-]", 0, entry_stem, 0));
		Set::add(segments, entry_stem);
		anchors = scope->anchors->intersection(segments)->sorted();

		for (j = 0; j < anchors->len; j++) {
			anchor = anchors->items[j];

			if (Set::has(places, anchor) && !entry->get_is_dir(true) &&
			    !Set::has(scope->anchors, sp_casefold(entry->name)))
				continue;

			if (!affix(entry->name, anchor, component, &head, &tail))
				continue;

			/*
			 * A request that names two members of a family spans
			 * the family, unless the operator wrote out the paths
			 * to change.
			 */

			members = Set::create();

			for (k = 0; k < analogous->len; k++) {
				item = static_cast<Dirent*>(analogous->items[k]);
				Set::add(members, member_of(item->name, head, tail));
			}

			Set::add(members, member_of(component, head, tail));

			if (!Set::len(scope->designated) &&
			    Set::len(scope->anchors->intersection(members)) > 1)
				continue;

			/*
			 * Directories are a family only when they hold the same
			 * kind of content: two layers are not two targets.
			 */

			if (candidate_is_dir && !alike(entry->path, path))
				continue;

			*neighbour = entry->name;
			*anchor_out = anchor;

			return true;
		}
	}

	return false;
}

/**
 * @brief Finds the designated entry `component` is an analogue of.
 *
 * Once the operator wrote out the files to change, a family that holds one
 * of them is judged against it, not against the words of the request.
 *
 * @param directory  Directory holding the component.
 * @param component  Name being judged.
 * @param scope      Scope of the turn.
 * @param named_out  Receives the designated entry's name.
 * @return true when the component is another member of a designated file's family.
 */

static bool designated_sibling(const char *directory, const char *component,
			       const RequestScope *scope, const char **named_out)
{
	const char *prefix = sp_cat(sp_rstrip_chars(directory, "/"), "/", NULL);
	const char *stem, *ext, *path, *entry_stem, *entry_ext, *head, *tail, *segment;
	Strv *keys, *segments;
	Set *named = Set::create();
	Vec *analogous;
	Dirent *entry;
	bool candidate_is_dir;
	size_t i, j;

	keys = Set::items(scope->designated);

	for (i = 0; i < keys->len; i++) {
		if (sp_startswith(keys->items[i], prefix))
			Set::add(named, Strv::at(sp_split(keys->items[i] + strlen(prefix), "/"),
						     0));
	}

	if (!Set::len(named) || Set::has(named, component))
		return false;

	split_name(component, &stem, &ext);

	if (Set::has(SHARED_NAMES, sp_casefold(stem)))
		return false;

	path = sp_path_join(directory, component, NULL);
	candidate_is_dir = sp_fs_is_dir(path) || (!sp_fs_exists(path) && !*ext);
	analogous = analogous_entries(directory, component, ext, candidate_is_dir);

	if (analogous->len + 1 < FAMILY_MIN)
		return false;

	for (i = 0; i < analogous->len; i++) {
		entry = static_cast<Dirent*>(analogous->items[i]);

		if (!Set::has(named, entry->name))
			continue;

		split_name(entry->name, &entry_stem, &entry_ext);
		segments = segments_of(sp_casefold(entry_stem));

		for (j = 0; j < segments->len; j++) {
			segment = segments->items[j];

			if (!*segment || !affix(entry->name, segment, component, &head, &tail))
				continue;

			/*
			 * Files sharing only an extension are a directory, not
			 * a family. Directories are a family when laid out
			 * alike.
			 */

			if (candidate_is_dir) {
				if (!alike(entry->path, path))
					continue;
			} else if (!*head && sp_streq(tail, sp_casefold(ext))) {
				continue;
			}

			*named_out = entry->name;

			return true;
		}
	}

	return false;
}

/**
 * @brief Says why a write to `target` is outside what the turn asked for.
 *
 * A file whose name is another member of the family an anchor, or a
 * designated path, belongs to is refused, unless the operator widened the
 * request. A shared file passes. The caller lets a refused write through when
 * it states a scope_reason.
 *
 * @param scope   Scope of the turn; NULL refuses nothing.
 * @param target  Path about to be written, absolute or relative to the root.
 * @return The reason, "" when the write is in scope.
 */

const char *RequestScope::sibling_write_refusal(const RequestScope *scope,
						const char *target)
{
	const char *root, *path, *resolved, *relative, *directory, *component;
	const char *found, *neighbour, *anchor;
	Strv *parts;
	Set *places;
	size_t i;

	if (!scope || scope->broadened || !Set::len(scope->anchors) || sp_empty(target))
		return "";

	if (Set::has(scope->designated, canonical(scope->root, target, false)))
		return "";

	root = sp_or(sp_empty(scope->root) ? NULL : scope->root, ".");
	path = sp_path_isabs(target) ? target : sp_path_div(root, target, NULL);
	resolved = sp_path_resolve(path, false);
	directory = resolved ? sp_path_resolve(root, false) : NULL;
	relative = directory ? sp_path_relative_to(resolved, directory) : NULL;

	if (!relative) {
		sp_err_clear();

		return "";
	}

	parts = sp_path_parts(relative);
	places = scope->referents->copy();

	for (i = 0; i + 1 < parts->len; i++)
		Set::add(places, sp_casefold(parts->items[i]));

	for (i = 0; i < parts->len; i++) {
		component = parts->items[i];

		if (designated_sibling(directory, component, scope, &found))
			return sp_fmt("the operator named '%s' to change, and '%s' is another member "
				      "of its family. Naming one file is not permission to change its "
				      "siblings: keep the change on the files named. If this file "
				      "genuinely has to change for them to work -- a shared source "
				      "that would otherwise leave the tree inconsistent or "
				      "unbuildable -- call again with scope_reason saying exactly why. "
				      "If the user wants it changed too, that is theirs to ask for: "
				      "name it in your answer instead.",
				      found, relative);

		if (sibling_of(directory, component, scope, places, &neighbour, &anchor))
			return sp_fmt("the request is about '%s', and '%s' belongs to another member "
				      "of the same family ('%s' is the analogue of '%s'). A similar "
				      "line in a sibling is not a reason to change it: keep the change "
				      "on '%s'. If this file genuinely has to change for '%s' to work "
				      "-- a shared source that would otherwise leave the tree "
				      "inconsistent or unbuildable -- call again with scope_reason "
				      "saying exactly why. If the user wants every target changed, "
				      "that is theirs to ask for: name the other files in your answer "
				      "instead.",
				      anchor, relative, component, neighbour, anchor, anchor);

		directory = sp_path_join(directory, component, NULL);
	}

	return "";
}

/**
 * @brief Says why `target` is one the operator said not to change.
 *
 * Not lifted by a widened request nor by a scope_reason.
 *
 * @param scope   Scope of the turn; NULL refuses nothing.
 * @param target  Path about to be written.
 * @return The reason, "" when the path was not forbidden.
 */

const char *RequestScope::prohibited_write_refusal(const RequestScope *scope,
						   const char *target)
{
	if (!scope || !Set::len(scope->prohibited) || sp_empty(target))
		return "";

	if (!Set::has(scope->prohibited, canonical(scope->root, target, true)))
		return "";

	return sp_fmt("the operator said not to change '%s' in this request. Leave it as it is, "
		      "and say in your answer what would have to change there and why.",
		      target);
}

/**
 * @brief Gives the words that open a compound command.
 *
 * The program of a stage is the word after them ("do", "then", "sudo", ...).
 *
 * @return The shared set, never modified.
 */

const Set *RequestScope::shell_keywords()
{
	return SHELL_KEYWORDS;
}

/**
 * @brief Tells whether a word of a command starts with "-".
 *
 * @param arg  A word.
 * @return true for an option.
 */

static bool is_option(const char *arg)
{
	return sp_startswith(arg, "-");
}

/**
 * @brief Gives the operands of a stage: its words after the program, options left out.
 *
 * @param argv  The words of the stage.
 * @return The operands, in order.
 */

static Strv *operands_of(const Strv *argv)
{
	Strv *operands = Strv::create();
	size_t i;

	for (i = 1; i < argv->len; i++) {
		if (!is_option(argv->items[i]))
			operands->push(argv->items[i]);
	}

	return operands;
}

/**
 * @brief Gives the paths one shell stage writes, as far as its words say.
 *
 * Redirections, the destination of cp/mv/install/ln/rsync, the operands of
 * rm/touch/mkdir/tee and the like, sed -i and dd of=. Devices are left out.
 *
 * @param argv  The words of the stage, program first; never empty.
 * @return The destinations, in the order found.
 */

Strv *RequestScope::shell_destinations(const Strv *argv)
{
	const char *binary = sp_path_name(argv->items[0]);
	Strv *operands = operands_of(argv);
	Strv *found = Strv::create();
	Strv *kept = Strv::create();
	Match *match;
	const char *target, *arg;
	bool in_place = false;
	size_t i;

	for (i = 0; i < argv->len; i++) {
		match = REDIRECT->match(argv->items[i]);

		if (match && i) {
			target = Match::group(match, 1);

			if (sp_empty(target))
				target = i + 1 < argv->len ? argv->items[i + 1] : "";

			if (*target && !sp_startswith(target, "&"))
				found->push(target);
		}
	}

	for (i = 1; i < argv->len; i++)
		in_place = in_place || sp_startswith(argv->items[i], "-i") ||
			   sp_streq(argv->items[i], "--in-place");

	if (Set::has(LAST_OPERAND_WRITERS, binary) && operands->len >= 2) {
		found->push(Strv::at(operands, -1));

		/* A move also writes its source away. */

		if (sp_streq(binary, "mv"))
			found->extend(Strv::slice(operands, 0, -1));
	} else if (Set::has(ALL_OPERAND_WRITERS, binary)) {
		found->extend(sp_streq(binary, "chmod") || sp_streq(binary, "chown") ?
					      Strv::slice(operands, 1, INT64_MAX) : operands);
	} else if (sp_streq(binary, "sed") && in_place) {
		found->extend(Strv::slice(operands, 1, INT64_MAX));
	} else if (sp_streq(binary, "dd")) {
		for (i = 1; i < argv->len; i++) {
			arg = argv->items[i];

			if (sp_startswith(arg, "of="))
				found->push(arg + 3);
		}
	}

	for (i = 0; i < found->len; i++) {
		if (*found->items[i] && !sp_startswith(found->items[i], "/dev/"))
			kept->push(found->items[i]);
	}

	return kept;
}

/**
 * @brief Gives the options that hand an interpreter its program inline.
 *
 * @param name   Program name.
 * @param known  Receives whether the program is such an interpreter.
 * @return The options; an empty set when the program always takes its code
 *         inline (awk).
 */

static const Set *inline_code(const char *name, bool *known)
{
	static Map *table;

	if (!table) {
		Map *made = Map::create();

		made->set("python", Set::of("-c", NULL));
		made->set("python3", Set::of("-c", NULL));
		made->set("perl", Set::of("-e", "-i", "-pi", "-pie", "-ne", NULL));
		made->set("ruby", Set::of("-e", NULL));
		made->set("node", Set::of("-e", NULL));
		made->set("sh", Set::of("-c", NULL));
		made->set("bash", Set::of("-c", NULL));
		made->set("zsh", Set::of("-c", NULL));
		made->set("awk", Set::create());
		made->set("gawk", Set::create());
		table = made;
	}

	*known = table->has(name);

	return static_cast<const Set*>(table->get(name));
}

/**
 * @brief Tells whether a stage is an interpreter handed its program inline.
 *
 * What it writes is not visible to any parser here.
 *
 * @param argv  The words of the stage.
 * @return true for such a stage.
 */

static bool opaque(const Strv *argv)
{
	const char *name = sp_path_name(argv->items[0]);
	const char *binary = sp_rstrip_chars(name, "0123456789.");
	const Set *flags;
	bool known;
	size_t i;

	if (!*binary)
		binary = name;

	flags = inline_code(name, &known);

	if (!known)
		flags = inline_code(binary, &known);

	if (!known)
		return false;

	if (!Set::len(flags))
		return true;

	for (i = 1; i < argv->len; i++) {
		if (Set::has(flags, argv->items[i]) ||
		    (sp_streq(binary, "perl") && sp_startswith(argv->items[i], "-i")))
			return true;
	}

	return false;
}

/**
 * @brief Gives a word as the project paths it denotes: globs expanded, or itself.
 *
 * @param scope  Scope of the turn.
 * @param token  A word of the command.
 * @return At most 200 matches, sorted, or the word itself when nothing
 *         matches; NULL with KeyboardInterrupt pending.
 */

static Strv *expand_in(const RequestScope *scope, const char *token)
{
	const char *base, *pattern;
	Strv *matches;

	if (!strpbrk(token, "*?["))
		return Strv::of(token, NULL);

	base = sp_empty(scope->root) ? "." : scope->root;
	pattern = sp_startswith(token, "/") ? token : sp_path_join(base, token, NULL);
	matches = sp_glob(pattern, false);

	if (!matches) {
		if (sp_err_is(&KeyboardInterrupt))
			return NULL;

		sp_err_clear();
		matches = Strv::create();
	}

	matches->sort();
	matches = Strv::slice(matches, 0, 200);

	return matches->len ? matches : Strv::of(token, NULL);
}

/**
 * @brief Gives the target-list marker of a cut scan.
 *
 * @param directory  The directory the scan could not finish.
 * @return The marker.
 */

static char *make_scan_cut(const char *directory)
{
	return sp_cat(SCAN_CUT, directory, NULL);
}

/**
 * @brief Gives the directory a target list names as a cut scan.
 *
 * A scan that could not list a directory in full names it in the list
 * RequestScope::shell_write_targets() returns, by a marker that is not a path.
 *
 * @param target  One item of a target list; may be NULL.
 * @return The directory; NULL when the item is an ordinary path.
 */

const char *RequestScope::scan_cut(const char *target)
{
	if (target && sp_startswith(target, SCAN_CUT))
		return target + strlen(SCAN_CUT);

	return NULL;
}

/**
 * @brief Says why a command whose writes cannot be named is refused.
 *
 * @param target  One item of a target list; may be NULL.
 * @return The reason, "" when the item is an ordinary path.
 */

const char *RequestScope::scan_cut_refusal(const char *target)
{
	const char *directory = RequestScope::scan_cut(target);

	if (!directory)
		return "";

	return sp_fmt("the command's writes could not be checked: %s holds too many entries to "
		      "tell what this command writes, so it is refused. Name a narrower directory.",
		      directory);
}

/**
 * @brief Tells whether a path is one of the roots or under one.
 *
 * @param path   Path.
 * @param roots  Roots to test.
 * @return true when the path is inside a root.
 */

static bool inside(const char *path, const Strv *roots)
{
	const char *root;
	size_t i;

	for (i = 0; i < roots->len; i++) {
		root = roots->items[i];

		if (sp_streq(path, root) ||
		    sp_startswith(path, sp_cat(sp_rstrip_chars(root, "/"), "/", NULL)))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether a name matches one of the -name patterns of the command.
 *
 * @param name      Entry name.
 * @param patterns  The patterns; none means every name.
 * @return true when the entry is one a find over it could hand on.
 */

static bool matches_patterns(const char *name, const Strv *patterns)
{
	size_t i;

	if (!patterns->len)
		return true;

	for (i = 0; i < patterns->len; i++) {
		if (sp_fnmatch(name, patterns->items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Gives the entries under a directory a find over it could hand to a writer.
 *
 * At any depth, as find walks. The traversal is bounded by entries and by
 * time; a tree too large to list, or one that cannot be listed at all, is
 * returned cut: judged on a partial list, a write the scan never reached
 * would pass.
 *
 * @param scope     Scope of the turn.
 * @param path      Directory named by the command.
 * @param patterns  The command's -name / -iname patterns.
 * @return The entries; or one cut marker; empty when the path is not a
 *         directory.
 */

static Strv *children_matching(const RequestScope *scope, const char *path,
					 const Strv *patterns)
{
	const char *full, *target, *directory, *name;
	Strv *found, *pending, *subdirectories, *files, *roots, *real_roots;
	Vec *listed;
	Dirent *entry;
	struct sp_stat st;
	double deadline;
	int64_t visited = 0;
	size_t i;

	full = sp_path_isabs(path) ? path :
		sp_path_join(sp_empty(scope->root) ? "." : scope->root, path, NULL);

	/*
	 * A starting link is opened only where the scan is allowed to look:
	 * its canonical destination must sit in an authorised root, and must
	 * be openable. Anything uncertain about it is a cut, never a quiet
	 * empty listing. Nothing under the root descends a link.
	 */

	if (sp_fs_is_link(full)) {
		target = sp_path_realpath(full);

		if (!target) {
			sp_err_clear();

			return Strv::of(make_scan_cut(full), NULL);
		}

		roots = scope->roots();
		real_roots = Strv::create();

		for (i = 0; i < roots->len; i++)
			real_roots->push(realpath_of(roots->items[i]));

		if (!inside(target, real_roots))
			return Strv::of(make_scan_cut(full), NULL);

		if (sp_fs_stat(target, &st) < 0) {
			sp_err_clear();

			return Strv::of(make_scan_cut(full), NULL);
		}

		if (!S_ISDIR(st.mode))
			return Strv::create();
	} else {
		if (sp_fs_stat(full, &st) < 0) {
			bool absent = sp_err_is(&FileNotFoundError);

			sp_err_clear();

			return absent ? Strv::create() : Strv::of(make_scan_cut(full), NULL);
		}

		if (!S_ISDIR(st.mode))
			return Strv::create();
	}

	found = Strv::create();
	deadline = sp_time_monotonic() + SCAN_MAX_SECONDS;
	pending = Strv::of(full, NULL);

	while (pending->len) {
		/* Checked before each directory is opened: empty ones count too. */

		if (sp_time_monotonic() > deadline)
			return Strv::of(make_scan_cut(full), NULL);

		directory = pending->pop(-1);
		subdirectories = Strv::create();
		files = Strv::create();
		listed = sp_fs_scandir(directory);

		if (!listed) {
			sp_err_clear();

			return Strv::of(make_scan_cut(full), NULL);
		}

		for (i = 0; i < listed->len; i++) {
			entry = static_cast<Dirent*>(listed->items[i]);
			visited++;

			if (visited > SCAN_MAX_ENTRIES || sp_time_monotonic() > deadline)
				return Strv::of(make_scan_cut(full), NULL);

			/*
			 * Hidden directories are neither entered nor matched;
			 * hidden files stay matchable.
			 */

			if (entry->is_dir) {
				if (!sp_startswith(entry->name, "."))
					subdirectories->push(entry->name);
			} else {
				files->push(entry->name);
			}
		}

		for (i = 0; i < files->len; i++) {
			name = files->items[i];

			if (matches_patterns(name, patterns))
				found->push(sp_path_join(directory, name, NULL));
		}

		for (i = 0; i < subdirectories->len; i++) {
			name = subdirectories->items[i];

			if (matches_patterns(name, patterns))
				found->push(sp_path_join(directory, name, NULL));

			pending->push(sp_path_join(directory, name, NULL));
		}
	}

	/* A walk that ended past the deadline took longer than a gate may spend. */

	if (sp_time_monotonic() > deadline)
		return Strv::of(make_scan_cut(full), NULL);

	return found;
}

/**
 * @brief Tells whether a name is one of the programs that write their operands.
 *
 * @param name     Program name.
 * @param editors  Also count sed and perl.
 * @return true for such a program.
 */

static bool writer_name(const char *name, bool editors)
{
	return Set::has(ALL_OPERAND_WRITERS, name) || Set::has(LAST_OPERAND_WRITERS, name) ||
	       (editors && (sp_streq(name, "sed") || sp_streq(name, "perl")));
}

/**
 * @brief Tells whether a stage is a writer whose files arrive from stdin or from find.
 *
 * @param argv  The words of the stage.
 * @return true for xargs or a find -exec / -execdir feeding a writer.
 */

static bool writes_fed(const Strv *argv)
{
	bool editor = false, in_place = false, writer = false;
	const char *name;
	size_t i;

	if (!sp_streq(sp_path_name(argv->items[0]), "xargs") &&
	    !argv->contains("-exec") && !argv->contains("-execdir"))
		return false;

	for (i = 1; i < argv->len; i++) {
		name = sp_path_name(argv->items[i]);
		editor = editor || writer_name(name, true);
		writer = writer || writer_name(name, false);
		in_place = in_place || sp_startswith(argv->items[i], "-i");
	}

	return editor && (in_place || writer);
}

/**
 * @brief Tells whether some destination of a stage holds a given text.
 *
 * @param destinations  The stage's destinations.
 * @param needle        Text looked for.
 * @return true when one of them contains it.
 */

static bool any_contains(const Strv *destinations, const char *needle)
{
	size_t i;

	for (i = 0; i < destinations->len; i++) {
		if (sp_contains(destinations->items[i], needle))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether a stage writes to a destination only known at run time.
 *
 * An opaque writer, a destination holding `$` or `{}`, or a fed writer that
 * names no file of its own. The walked or mentioned list then stands in for
 * what it could touch.
 *
 * @param argv          The words of the stage.
 * @param destinations  Its destinations; NULL to derive them.
 * @return true for such a stage.
 */

static bool runtime_destination(const Strv *argv, const Strv *destinations)
{
	if (!destinations)
		destinations = RequestScope::shell_destinations(argv);

	return opaque(argv) || any_contains(destinations, "$") ||
	       any_contains(destinations, "{}") || (writes_fed(argv) && !destinations->len);
}

/**
 * @brief Tells whether a stage's targets include the walked list.
 *
 * Only a stage that both writes to a run-time destination and is fed lets
 * the walk reach a verdict, so it is the only reason to run the walk. Mirrors
 * that branch of RequestScope::shell_write_targets(): change one, change both.
 *
 * @param argv  The words of the stage.
 * @return true when the walk's result is consumed.
 */

static bool walked_consumed(const Strv *argv)
{
	Strv *destinations = RequestScope::shell_destinations(argv);

	if (!writes_fed(argv) && !any_contains(destinations, "{}"))
		return false;

	return runtime_destination(argv, destinations);
}

/**
 * @brief Expands the home directory at the start of a word and normalises it.
 *
 * @param token  A word of the command.
 * @return The normalised path, "${HOME}", "$HOME" or "~" replaced by the home
 *         directory.
 */

static char *expand(const char *token)
{
	static const char *const prefixes[] = { "${HOME}", "$HOME", "~", NULL };
	const char *home = sp_path_home();
	size_t i;

	for (i = 0; prefixes[i]; i++) {
		if (sp_startswith(token, prefixes[i]))
			return sp_path_normpath(sp_cat(home, token + strlen(prefixes[i]), NULL));
	}

	return sp_path_normpath(token);
}

/**
 * @brief Gives the directory each stage runs in: `start`, moved by every `cd`.
 *
 * @param stages  Vector of `Strv *`, one per stage.
 * @param start   Where the command starts.
 * @return One directory per stage.
 */

static Strv *stage_directories(const Vec *stages, const char *start)
{
	Strv *directories = Strv::create();
	const char *directory = start, *name;
	const Strv *argv;
	size_t i;

	for (i = 0; i < stages->len; i++) {
		argv = static_cast<const Strv*>(stages->items[i]);
		directories->push(directory);
		name = sp_path_name(argv->items[0]);

		if ((sp_streq(name, "cd") || sp_streq(name, "pushd")) && argv->len > 1 &&
		    !sp_contains(argv->items[1], "$") && !sp_streq(argv->items[1], "-"))
			directory = sp_path_normpath(sp_path_join(directory, expand(argv->items[1]),
								  NULL));
	}

	return directories;
}

/**
 * @brief Reads a path operand as the stage running in `directory` means it.
 *
 * A redirection written against its file (`>>x`) and dd's `of=x` keep their
 * prefix. A word that is not a path (inline code, quoted text) is left as it
 * is.
 *
 * @param directory  Where the stage runs.
 * @param token      A word of the stage.
 * @return The word, made absolute where it is a relative path.
 */

static char *at(const char *directory, const char *token)
{
	Match *redirect = REDIRECT->match(token);
	const char *target;

	if (redirect) {
		target = Match::group(redirect, 1);

		if (sp_empty(target) || sp_startswith(target, "&"))
			return sp_strdup(token);

		return sp_cat(sp_strndup(token, strlen(token) - strlen(target)),
			      at(directory, target), NULL);
	}

	if (sp_startswith(token, "of="))
		return sp_cat("of=", at(directory, token + 3), NULL);

	if (!*token || strchr("/$~-><", token[0]) || Re::search_p("[\\s'\"()=;]", 0, token))
		return sp_strdup(token);

	return sp_path_join(directory, token, NULL);
}

/**
 * @brief Gives the value of a variable reference, or the reference itself.
 *
 * @param m    A `$NAME` or `${NAME}` reference.
 * @param ctx  The literal assignments seen so far, a `Map *` of strings.
 * @return The value when the variable was assigned literally, else the reference.
 */

static char *substitute(const Match *m, void *ctx)
{
	const char *name = Match::group(m, 1) ? Match::group(m, 1) : Match::group(m, 2);
	const char *value = static_cast<const char*>((static_cast<const Map*>(ctx))->get(name));

	return sp_strdup(value ? value : Match::group(m, 0));
}

/**
 * @brief Gives each stage with the variables assigned literally before it substituted.
 *
 * `F=board/x; echo P >> $F` writes board/x. A value the command computes is
 * left as `$F`, which counts as a destination known only at run time.
 *
 * @param stages  Vector of `Strv *`.
 * @return A new vector of `Strv *`.
 */

static Vec *with_assignments(const Vec *stages)
{
	Map *values = Map::create();
	Vec *found = Vec::create();
	const Strv *original;
	Strv *argv;
	Match *assignment;
	size_t i, j, first;

	for (i = 0; i < stages->len; i++) {
		original = static_cast<const Strv*>(stages->items[i]);
		argv = Strv::create();

		for (j = 0; j < original->len; j++)
			argv->push(Re::sub_fn(VARIABLE, substitute, values,
							original->items[j], 0));

		first = sp_streq(argv->items[0], "export") || sp_streq(argv->items[0], "local") ||
			sp_streq(argv->items[0], "readonly") ? 1 : 0;

		for (j = first; j < argv->len; j++) {
			assignment = LITERAL_ASSIGNMENT->match(argv->items[j]);

			if (!assignment)
				break;

			values->set(Match::group(assignment, 1),
				   (void *)Match::group(assignment, 2));
		}

		found->push(argv);
	}

	return found;
}

/**
 * @brief Gives what `cp src dir/` writes: dir/src's name, not the directory.
 *
 * @param argv  The words of the stage.
 * @return The entries written into the destination directory.
 */

static Strv *copied_into(const Strv *argv)
{
	const char *name = sp_path_name(argv->items[0]);
	Strv *found = Strv::create();
	Strv *operands;
	const char *destination;
	size_t i;

	if (!sp_streq(name, "cp") && !sp_streq(name, "mv") && !sp_streq(name, "install"))
		return found;

	operands = operands_of(argv);

	if (operands->len < 2)
		return found;

	destination = Strv::at(operands, -1);

	if (!sp_endswith(destination, "/") && !sp_fs_is_dir(destination))
		return found;

	for (i = 0; i + 1 < operands->len; i++)
		found->push(sp_path_join(destination,
						 sp_path_basename(sp_rstrip_chars(operands->items[i],
										  "/")),
						 NULL));

	return found;
}

/**
 * @brief Separates an unquoted `>` from the word before it.
 *
 * Left joined, `echo P>>t` hands over `P>>t` as one word and the file it
 * writes is never seen. A word of digits before it is the descriptor (`2>x`).
 *
 * @param stage  One stage of a command.
 * @return The stage with a space before each such `>`.
 */

static char *detach_redirections(const char *stage)
{
	Buf *out = Buf::create();
	Buf *word = Buf::create();
	uint32_t quote = 0, last = 0, cp;
	const char *p = stage;

	while (*p) {
		cp = sp_utf8_next(&p);

		if (quote) {
			quote = cp == quote ? 0 : quote;
		} else if (cp == '\'' || cp == '"') {
			quote = cp;
		} else if (cp == '>' && word->len && !(last < 0x80 && strchr(">&|<", (int)last)) &&
			   !sp_isdigit(word->str())) {
			out->addn(word->data, word->len);
			out->addc(' ');
			word = Buf::create();
		}

		if (sp_cp_isspace(cp) && !quote) {
			out->addn(word->data, word->len);
			out->addcp(cp);
			word = Buf::create();
		} else {
			word->addcp(cp);
			last = cp;
		}
	}

	out->addn(word->data, word->len);

	return out->len ? sp_strdup(out->str()) : sp_strdup("");
}

/**
 * @brief Cuts a command into its stages, each as its words.
 *
 * find's `-exec ... \;` terminator is not a command separator. The words
 * that open a compound command are dropped from the front of each stage.
 *
 * @param command  The shell command.
 * @return Vector of `Strv *`, never empty ones.
 */

static Vec *split_stages(const char *command)
{
	Vec *stages = Vec::create();
	Strv *pieces, *argv;
	const char *stage;
	size_t i, skip;

	command = sp_replace(sp_replace(command, "\\;", "+"), "';'", "+");
	pieces = Re::split_p("&&|\\|\\||[;|\\n]", 0, command, 0);

	for (i = 0; i < pieces->len; i++) {
		stage = detach_redirections(pieces->items[i]);
		argv = sp_shlex_split(stage);

		if (!argv) {
			sp_err_clear();
			argv = sp_split(stage, NULL);
		}

		for (skip = 0; skip < argv->len && Set::has(SHELL_KEYWORDS, argv->items[skip]);
		     skip++)
			;

		argv = Strv::slice(argv, (int64_t)skip, INT64_MAX);

		if (argv->len)
			stages->push(argv);
	}

	return stages;
}

/**
 * @brief Tells whether a word is a -name or -iname option of find.
 *
 * @param arg  A word.
 * @return true for either.
 */

static bool name_option(const char *arg)
{
	return sp_streq(arg, "-name") || sp_streq(arg, "-iname");
}

/**
 * @brief Tells whether a program only changes the directory its stage runs in.
 *
 * @param argv  The words of the stage.
 * @return true for cd and pushd.
 */

static bool changes_directory(const Strv *argv)
{
	const char *name = sp_path_name(argv->items[0]);

	return sp_streq(name, "cd") || sp_streq(name, "pushd");
}

/**
 * @brief Gives every path a shell command may write.
 *
 * What RequestScope::shell_destinations() finds in each stage, plus what cp
 * writes into a directory. An interpreter given its program inline, or a
 * destination only decided at run time (`$f`, find -exec, xargs), counts
 * every path the command names, and for a writer fed by a walk every entry
 * under the directories named. That walk is bounded: a directory it could not
 * finish is in the list as a cut (RequestScope::scan_cut()).
 *
 * A relative operand is taken from the directory its stage runs in.
 *
 * @param command  The shell command; NULL or "" gives an empty list.
 * @param scope    Scope of the turn; never NULL.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The targets, each once, in the order found; NULL with a pending
 *         error.
 * @exception KeyboardInterrupt when SIGINT arrived while a glob was expanded.
 */

Strv *RequestScope::shell_write_targets(const char *command,
						  const RequestScope *scope,
						  const char *cwd)
{
	Vec *words, *stages;
	Strv *patterns, *directories, *mentioned, *walked, *targets, *expanded;
	Strv *destinations, *argv, *stage, *found;
	const char *start;
	bool needs_walk = false, fed;
	size_t i, j, k;

	if (sp_empty(command))
		return Strv::create();

	words = with_assignments(split_stages(command));
	patterns = Strv::create();

	for (i = 0; i < words->len; i++) {
		argv = static_cast<Strv*>(words->items[i]);

		for (j = 0; j + 1 < argv->len; j++) {
			if (name_option(argv->items[j]))
				patterns->push(argv->items[j + 1]);
		}
	}

	start = !sp_empty(cwd) ? cwd : !sp_empty(scope->root) ? scope->root : ".";
	directories = stage_directories(words, start);
	stages = Vec::create();

	for (i = 0; i < words->len; i++) {
		argv = static_cast<Strv*>(words->items[i]);
		stage = Strv::of(argv->items[0], NULL);

		for (j = 1; j < argv->len; j++)
			stage->push(name_option(argv->items[j - 1]) ?
					    argv->items[j] :
					    at(directories->items[i], argv->items[j]));

		stages->push(stage);
	}

	/*
	 * What the whole command names, globs expanded in the project: the
	 * candidates when a write's destination is only known at run time. A
	 * directory a stage only enters is where it runs, not a file it names.
	 */

	mentioned = Strv::create();

	for (i = 0; i < stages->len; i++) {
		stage = static_cast<Strv*>(stages->items[i]);

		if (changes_directory(stage))
			continue;

		for (j = 1; j < stage->len; j++) {
			expanded = expand_in(scope, stage->items[j]);

			if (!expanded)
				return NULL;

			mentioned->extend(expanded);
		}
	}

	/*
	 * The walk is the expensive step a command pays before it is
	 * authorised, so it runs only when some stage consumes its result.
	 */

	for (i = 0; i < stages->len && !needs_walk; i++)
		needs_walk = walked_consumed(static_cast<const Strv*>(stages->items[i]));

	walked = mentioned;

	if (needs_walk) {
		walked = mentioned->copy();

		for (i = 0; i < mentioned->len; i++)
			walked->extend(children_matching(scope, mentioned->items[i],
								 patterns));
	}

	targets = Strv::create();

	for (i = 0; i < stages->len; i++) {
		stage = static_cast<Strv*>(stages->items[i]);
		destinations = RequestScope::shell_destinations(stage);

		for (j = 0; j < destinations->len; j++) {
			expanded = expand_in(scope, destinations->items[j]);

			if (!expanded)
				return NULL;

			targets->extend(expanded);
		}

		targets->extend(copied_into(stage));
		fed = writes_fed(stage) || any_contains(destinations, "{}");

		if (runtime_destination(stage, destinations)) {
			targets->extend(fed ? walked : mentioned);
			found = Re::findall(WORD_PATH,
					      sp_join(" ", Strv::slice(stage, 1, INT64_MAX)));

			for (k = 0; found && k < found->len; k++)
				targets->push(found->items[k]);
		}
	}

	return Strv::unique(targets);
}

/**
 * @brief Tells whether a target is scratch space: /tmp, or a directory mktemp made.
 *
 * @param target   A destination or a cd operand.
 * @param scratch  Names of the variables assigned a scratch path.
 * @return true for scratch.
 */

static bool at_scratch(const char *target, const Strv *scratch)
{
	size_t i;

	if (sp_startswith(target, "/tmp/"))
		return true;

	for (i = 0; i < scratch->len; i++) {
		if (Re::search_p(sp_fmt("(?:^|/)[\"']?\\$\\{?%s\\b", scratch->items[i]), 0,
				   target))
			return true;
	}

	return false;
}

/**
 * @brief Gives the files a `patch` run changes, read from its diff.
 *
 * @param argv       The words of the stage.
 * @param directory  Where the stage runs.
 * @return The files; "$" when the diff or the files cannot be read; none
 *         for a dry run.
 */

static Strv *patched_files(const Strv *argv, const char *directory)
{
	const char *source = "", *arg, *value, *name, *previous, *line;
	Strv *named = Strv::create();
	Strv *found, *lines, *parts;
	int64_t strip = 0;
	char *text;
	size_t index = 1, i;

	if (argv->contains("--dry-run"))
		return Strv::create();

	while (index < argv->len) {
		arg = argv->items[index];
		value = index + 1 < argv->len ? argv->items[index + 1] : "";

		if (sp_streq(arg, "-d") || sp_streq(arg, "--directory")) {
			directory = at(directory, value);
			index += 2;
			continue;
		}

		if (sp_streq(arg, "-i") || sp_streq(arg, "--input") || sp_streq(arg, "<")) {
			source = value;
			index += 2;
			continue;
		}

		if (sp_startswith(arg, "--input=")) {
			source = strchr(arg, '=') + 1;
		} else if (sp_startswith(arg, "--directory=")) {
			directory = at(directory, strchr(arg, '=') + 1);
		} else if (Re::fullmatch_p("-p\\d+", 0, arg)) {
			strip = sp_to_int(arg + 2);
		} else if ((sp_streq(arg, "-p") || sp_streq(arg, "--strip")) && sp_isdigit(value)) {
			strip = sp_to_int(value);
			index += 2;
			continue;
		} else if (!is_option(arg)) {
			named->push(arg);
		}

		index++;
	}

	if (named->len)
		return Strv::of(at(directory, named->items[0]), NULL);

	if (!*source || sp_contains(source, "$"))
		return Strv::of("$", NULL);

	text = sp_fs_read_text_limit(at(directory, source), 4000000, SP_DECODE_REPLACE);

	if (!text) {
		sp_err_clear();

		return Strv::of("$", NULL);
	}

	lines = sp_splitlines(text, false);
	found = Strv::create();

	for (i = 0; i < lines->len; i++) {
		previous = i ? lines->items[i - 1] : "";
		line = lines->items[i];

		if (!sp_startswith(line, "+++ ") || !sp_startswith(previous, "--- "))
			continue;

		name = sp_strip(Strv::at(sp_split(line + 4, "\t"), 0));

		if (sp_streq(name, "/dev/null"))
			name = sp_strip(Strv::at(sp_split(previous + 4, "\t"), 0));

		parts = Strv::slice(sp_split(name, "/"), strip, INT64_MAX);

		if (parts->len)
			found->push(at(directory, sp_join("/", parts)));
	}

	return found;
}

/**
 * @brief Gives the files a shell command writes by name.
 *
 * A redirection, tee, truncate, dd of=, the destination of cp, install, ln
 * and rsync, and the files a patch run changes. Scratch files are left out.
 * A destination only decided at run time is "$" in the result.
 *
 * @param command  The shell command; NULL or "" gives an empty list.
 * @param scope    Scope of the turn; never NULL.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The targets, each once, in the order found.
 */

Strv *RequestScope::shell_overwrite_targets(const char *command,
						      const RequestScope *scope,
						      const char *cwd)
{
	static const Set *not_overwriting;
	Vec *words;
	Strv *directories, *found, *scratch, *operands, *named, *kept, *argv;
	const char *start, *binary, *directory, *destination, *target;
	const char *entered = "known";
	size_t i, j;

	if (sp_empty(command))
		return Strv::create();

	if (!not_overwriting)
		not_overwriting = Set::of("rm", "rmdir", "unlink", "touch", "mkdir", "chmod",
					    "chown", "shred", "mv", NULL);

	words = with_assignments(split_stages(command));
	start = !sp_empty(cwd) ? cwd : !sp_empty(scope->root) ? scope->root : ".";
	directories = stage_directories(words, start);
	found = Strv::create();

	/* Scratch is no start file: /tmp, and a directory mktemp made. */

	scratch = Re::findall_p("\\b([A-Za-z_]\\w*)=[\"']?(?:\\$\\(mktemp\\b|/tmp/)", 0,
				  command);

	/*
	 * Where a `cd` to a name read at run time leads is not known here: a
	 * patch run after it changes files that cannot be named.
	 */

	for (i = 0; i < words->len; i++) {
		argv = static_cast<Strv*>(words->items[i]);
		directory = directories->items[i];
		binary = sp_path_name(argv->items[0]);
		operands = operands_of(argv);

		if ((sp_streq(binary, "cd") || sp_streq(binary, "pushd")) && operands->len &&
		    Re::search_p("[$`]", 0, operands->items[0]))
			entered = at_scratch(operands->items[0], scratch) ? "scratch" : "unknown";

		named = Set::has(not_overwriting, binary) ? Strv::create() :
			RequestScope::shell_destinations(argv);

		if ((sp_streq(binary, "cp") || sp_streq(binary, "install") ||
		     sp_streq(binary, "ln") || sp_streq(binary, "rsync")) && operands->len >= 2) {
			destination = at(directory, Strv::at(operands, -1));

			if (sp_fs_is_dir(destination)) {
				kept = Strv::create();

				for (j = 0; j < named->len; j++) {
					if (!sp_streq(named->items[j], Strv::at(operands, -1)))
						kept->push(named->items[j]);
				}

				named = kept;

				for (j = 0; j + 1 < operands->len; j++)
					found->push(sp_path_join(destination,
						     sp_path_basename(sp_rstrip_chars(operands->items[j],
										      "/")),
						     NULL));
			}
		}

		for (j = 0; j < named->len; j++) {
			target = named->items[j];

			if (at_scratch(target, scratch))
				continue;

			found->push(sp_contains(target, "$") || sp_contains(target, "`") ?
						    "$" : at(directory, target));
		}

		if (sp_streq(binary, "patch") && sp_streq(entered, "unknown"))
			found->push("$");
		else if (sp_streq(binary, "patch") && sp_streq(entered, "known") &&
			 !sp_startswith(directory, "/tmp"))
			found->extend(patched_files(argv, directory));
	}

	return Strv::unique(found);
}

/**
 * @brief Gives the paths a command removes by name.
 *
 * The operands of rm, rmdir and unlink, and the start points of a find that
 * deletes.
 *
 * @param command  The shell command; NULL or "" gives an empty list.
 * @param scope    Scope of the turn; never NULL.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The targets, each once, in the order found.
 */

Strv *RequestScope::shell_removal_targets(const char *command,
						    const RequestScope *scope,
						    const char *cwd)
{
	Vec *words;
	Strv *directories, *found, *argv;
	const char *start, *name, *directory, *arg;
	bool deletes;
	size_t i, j;

	if (sp_empty(command))
		return Strv::create();

	words = with_assignments(split_stages(command));
	start = !sp_empty(cwd) ? cwd : !sp_empty(scope->root) ? scope->root : ".";
	directories = stage_directories(words, start);
	found = Strv::create();

	for (i = 0; i < words->len; i++) {
		argv = static_cast<Strv*>(words->items[i]);
		directory = directories->items[i];
		name = sp_path_name(argv->items[0]);

		if (sp_streq(name, "rm") || sp_streq(name, "rmdir") || sp_streq(name, "unlink")) {
			for (j = 1; j < argv->len; j++) {
				if (!is_option(argv->items[j]))
					found->push(at(directory, argv->items[j]));
			}

			continue;
		}

		if (!sp_streq(name, "find"))
			continue;

		deletes = argv->contains("-delete");

		for (j = 0; j < argv->len && !deletes; j++)
			deletes = sp_streq(argv->items[j], "-exec") && j + 1 < argv->len &&
				  (sp_streq(argv->items[j + 1], "rm") ||
				   sp_streq(argv->items[j + 1], "rmdir"));

		if (!deletes)
			continue;

		for (j = 1; j < argv->len; j++) {
			arg = argv->items[j];

			if (sp_startswith(arg, "-") || sp_startswith(arg, "(") ||
			    sp_startswith(arg, "!"))
				break;

			found->push(at(directory, arg));
		}
	}

	return Strv::unique(found);
}

/**
 * @brief Says why this command writes outside the requested target.
 *
 * The judgement of RequestScope::prohibited_write_refusal() and
 * RequestScope::sibling_write_refusal(), applied to every path the command
 * writes. A scan that could not be finished refuses the command whatever the
 * scope.
 *
 * @param command  The shell command; NULL or "" refuses nothing.
 * @param scope    Scope of the turn; NULL refuses nothing.
 * @param cwd      Where the command starts; NULL for the project root.
 * @return The reason, "" when the command stays in scope; NULL with a
 *         pending error.
 * @exception KeyboardInterrupt as RequestScope::shell_write_targets().
 */

const char *RequestScope::shell_write_refusal(const char *command,
					      const RequestScope *scope, const char *cwd)
{
	bool judged = scope && !scope->broadened && Set::len(scope->anchors);
	Strv *targets;
	const char *refusal;
	ssize_t cut;
	size_t i;

	if (!scope || sp_empty(command))
		return "";

	targets = RequestScope::shell_write_targets(command, scope, cwd);

	if (!targets)
		return NULL;

	/*
	 * An unfinished scan refuses the command whoever's scope it is: the
	 * writes cannot be named, so they cannot be judged. The check stands
	 * before every judgement a broadened or anchorless scope may skip.
	 */

	for (i = 0; i < targets->len; i++) {
		refusal = RequestScope::scan_cut_refusal(targets->items[i]);

		if (*refusal)
			return refusal;
	}

	if (!judged && !Set::len(scope->prohibited))
		return "";

	for (i = 0; i < targets->len; i++) {
		refusal = RequestScope::prohibited_write_refusal(scope, targets->items[i]);

		if (*refusal)
			return sp_cat(refusal, " A shell command is not a way around this.", NULL);
	}

	if (!judged)
		return "";

	for (i = 0; i < targets->len; i++) {
		refusal = RequestScope::sibling_write_refusal(scope, targets->items[i]);

		if (!*refusal)
			continue;

		cut = sp_find(refusal, " If this file genuinely");

		if (cut >= 0)
			refusal = sp_strndup(refusal, (size_t)cut);

		return sp_cat(refusal,
			      " A shell command is not a way around this: make the change with "
			      "edit_file, on the requested target, or give scope_reason there.",
			      NULL);
	}

	return "";
}

/**
 * @brief Tells whether the operator wrote this path in the request.
 *
 * @param path  A path, as written in the command or expanded.
 * @param text  The operator's words.
 * @return true when the path, or its spelling with "~" for the home
 *         directory, appears in the words, case ignored.
 */

static bool named_by_operator(const char *path, const char *text)
{
	const char *folded = sp_casefold(sp_or(text, ""));

	return !sp_empty(path) &&
	       (sp_contains(folded, sp_casefold(path)) ||
		sp_contains(folded, sp_casefold(sp_replace(path, sp_path_home(), "~"))));
}

/**
 * @brief Says why this command leaves the project it runs in.
 *
 * Refused, unless the operator named the path this turn: a search rooted
 * outside the project, a machine-wide search like locate, and any path in the
 * operator's home directory outside the project. System paths read by name
 * pass.
 *
 * @param command  The shell command; NULL or "" refuses nothing.
 * @param scope    Scope of the turn; NULL refuses nothing.
 * @return The reason, "" when the command stays in the project.
 */

const char *RequestScope::outside_project_refusal(const char *command,
						  const RequestScope *scope)
{
	static const Set *recursive_capable, *locators;
	Strv *roots, *scope_roots, *home_root, *argv, *path_root;
	Vec *stages;
	const char *home, *binary, *token, *path;
	bool searching, above_project, in_home;
	size_t i, j, k;

	if (!scope || sp_empty(command))
		return "";

	scope_roots = scope->roots();

	if (!scope_roots->len)
		return "";

	if (!recursive_capable)
		recursive_capable = Set::of("grep", "egrep", "fgrep", "ls", NULL);

	if (!locators)
		locators = Set::of("locate", "mlocate", "plocate", NULL);

	roots = Strv::create();

	for (i = 0; i < scope_roots->len; i++)
		roots->push(sp_path_normpath(scope_roots->items[i]));

	roots->push("/workspace");
	home = sp_path_home();
	home_root = Strv::of(home, NULL);
	stages = split_stages(command);

	for (i = 0; i < stages->len; i++) {
		argv = static_cast<Strv*>(stages->items[i]);
		binary = sp_path_name(argv->items[0]);
		searching = Set::has(SEARCHERS, binary);

		if (!searching && Set::has(recursive_capable, binary)) {
			for (j = 1; j < argv->len && !searching; j++)
				searching = RECURSIVE_FLAG->match(argv->items[j]) != NULL;
		}

		if (Set::has(locators, binary))
			return sp_fmt("'%s' searches the whole machine, not this project. %s", binary,
				      RequestScope::discovery_hint(scope));

		for (j = 1; j < argv->len; j++) {
			token = argv->items[j];

			if (!PATH_TOKEN->fullmatch(token))
				continue;

			path = expand(token);

			if (inside(path, roots) || named_by_operator(token, scope->text) ||
			    named_by_operator(path, scope->text))
				continue;

			path_root = Strv::of(path, NULL);
			above_project = false;

			for (k = 0; k < roots->len && !above_project; k++)
				above_project = inside(roots->items[k], path_root);

			in_home = inside(path, home_root);

			if (searching && (above_project || in_home ||
					  (!sp_startswith(path, "/usr/include") &&
					   !sp_startswith(path, "/usr/share/doc"))))
				return sp_fmt("'%s' is outside the project, and a search there looks "
					      "through other people's trees for this one's answers. %s",
					      token, RequestScope::discovery_hint(scope));

			if (in_home)
				return sp_fmt("'%s' is in another tree than this project (%s). What is "
					      "there describes that project, not this one. %s",
					      token, roots->items[0], RequestScope::discovery_hint(scope));
		}
	}

	return "";
}

/**
 * @brief Orders two directory entries by name.
 *
 * @param a    A `Dirent *`.
 * @param b    Another.
 * @param ctx  Unused.
 * @return Negative, zero or positive as for strcmp() on the names.
 */

static int by_name(const void *a, const void *b, void *ctx)
{
	return strcmp(((const Dirent *)a)->name, ((const Dirent *)b)->name);
}

/**
 * @brief Adds a path to the entry points found, once and within the limit.
 *
 * @param found     The entry points so far.
 * @param relative  Path relative to the root.
 * @param limit     Most entries kept.
 */

static void add_entrypoint(Strv *found, const char *relative, int64_t limit)
{
	if (!found->contains(relative) && (int64_t)found->len < limit)
		found->push(relative);
}

/**
 * @brief Lists the project-local files that say how this tree is built.
 *
 * Reads only the root and the conventional first-level script directories;
 * never walks, never leaves the root. Order: top-level build files, script
 * entry points, CI, docs.
 *
 * @param root   Project root; NULL or "" reads as ".".
 * @param limit  Most entries returned; REQUEST_SCOPE_DISCOVER_LIMIT by default.
 * @return The paths, relative to the root.
 */

Strv *RequestScope::discover_build_entrypoints(const char *root, int64_t limit)
{
	const char *base = sp_empty(root) ? "." : root;
	Strv *found = Strv::create();
	Vec *listed;
	Dirent *entry;
	size_t i, j;

	for (i = 0; TOP_LEVEL_BUILD[i]; i++) {
		if (sp_fs_is_file(sp_path_join(base, TOP_LEVEL_BUILD[i], NULL)))
			add_entrypoint(found, TOP_LEVEL_BUILD[i], limit);
	}

	for (i = 0; SCRIPT_DIRS[i]; i++) {
		listed = entries(sp_path_join(base, SCRIPT_DIRS[i], NULL));
		listed->sort(by_name, NULL);

		for (j = 0; j < listed->len; j++) {
			entry = static_cast<Dirent*>(listed->items[j]);

			if (entry->get_is_file(true) && ENTRY_RE->search(entry->name) &&
			    (sp_endswith(entry->name, ".sh") || sp_endswith(entry->name, ".py") ||
			     sp_endswith(entry->name, ".mk") || sp_fs_access(entry->path, X_OK)))
				add_entrypoint(found, sp_fmt("%s/%s", SCRIPT_DIRS[i], entry->name),
					       limit);
		}
	}

	for (i = 0; CI_AND_DOCS[i]; i++) {
		if (sp_fs_exists(sp_path_join(base, CI_AND_DOCS[i], NULL)))
			add_entrypoint(found, CI_AND_DOCS[i], limit);
	}

	return found;
}

/**
 * @brief Gives the bounded order to find this project's commands in.
 *
 * @param scope  Scope of the turn; NULL lists no file found.
 * @return The advice, ending with the build entry points found in the root.
 */

const char *RequestScope::discovery_hint(const RequestScope *scope)
{
	const char *root = scope ? scope->root : "";
	Strv *found = !sp_empty(root) ?
		RequestScope::discover_build_entrypoints(root, REQUEST_SCOPE_DISCOVER_LIMIT) :
		Strv::create();
	const char *listed = found->len ?
		sp_cat(" Found in this project: ", sp_join(", ", found), ".", NULL) : "";

	return sp_fmt("Do not guess another command and do not search outside the project. Find "
		      "its own: `git rev-parse --show-toplevel`, then the top level, scripts/, "
		      "README/docs and CI configuration, and choose the command from what they "
		      "say.%s",
		      listed);
}

/**
 * @brief Gives the first program a command runs, past cd, export and the like.
 *
 * @param command  The shell command; NULL reads as "".
 * @return The program as written, "" when there is none.
 */

static const char *first_program(const char *command)
{
	static const Set *preludes;
	Vec *stages = split_stages(sp_or(command, ""));
	const Strv *argv;
	size_t i;

	if (!preludes)
		preludes = Set::of("cd", "export", "set", "source", ".", NULL);

	for (i = 0; i < stages->len; i++) {
		argv = static_cast<const Strv*>(stages->items[i]);

		if (!Set::has(preludes, argv->items[0]))
			return argv->items[0];
	}

	return "";
}

/**
 * @brief Says what to do when the command a turn guessed does not exist.
 *
 * Exit 127 is the shell's "no such program" and 126 a script path that is
 * not there; another failure counts only when the output says the program
 * itself was not found.
 *
 * @param command    The shell command that ran.
 * @param output     Its standard output and error; NULL reads as "".
 * @param exit_code  Its exit status as an int value; NULL when it has none.
 * @param scope      Scope of the turn; may be NULL.
 * @return A line naming the missing program followed by
 *         RequestScope::discovery_hint(), "" for any other failure.
 */

const char *RequestScope::missing_command_hint(const char *command, const char *output,
					       const sp_val *exit_code,
					       const RequestScope *scope)
{
	bool has_code = spv_is_int(exit_code);
	int64_t code = spv_as_int(exit_code, 0);
	bool missing;

	output = sp_or(output, "");
	missing = has_code && (code == 126 || code == 127);

	if (!missing)
		missing = has_code && code != 0 && MISSING_RE->search(output) &&
			  sp_contains(output, first_program(command));

	if (!missing)
		return "";

	return sp_fmt("\n'%s' does not exist here. %s", first_program(command),
		      RequestScope::discovery_hint(scope));
}
