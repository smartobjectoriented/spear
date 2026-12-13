/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only deterministic PDF ingestion into a canonical standard corpus.
 *
 * A document pass finds the page furniture and the front matter, a page pass
 * groups lines into blocks and measures their columns, and a document-order
 * pass decides which blocks are genuine clause headings from the number's
 * syntax, the hierarchy it would continue and the layout around it.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <client/standard/standard_ingest.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <client/standard/standard_crossrefs.h>
#include <client/standard/standard_layout.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>

SP_EXC_DEFINE(StandardIngestionError, RuntimeError);

/*
 * The same as STANDARD_INGEST_NUMBERED, for documents whose clauses carry a
 * part letter (A2.2.5, D24.2.40). Which of the two a document uses is decided
 * once, for the whole document, and only then does a letter make a line a
 * candidate: a digits-only document must not read "B2 Reserved" in a table
 * as a clause.
 */

#define LETTERED "^([A-Z]\\d+(?:\\.\\d+)*)\\s+(\\S.*)$"
#define LETTERED_HEADING "^[A-Z]\\d{1,2}(?:\\.\\d{1,3}){1,3} {2,}\\S"
#define DIGITS_HEADING "^\\d{1,2}(?:\\.\\d{1,2}){1,3} {2,}\\S"

/*
 * A lettered document repeats its current section at the top of every page,
 * set with one space where the heading itself has several. Read as a
 * heading, it would send the section back at every page turn.
 */

#define RUNNING_HEADER "^[A-Z]\\d+(?:\\.\\d+)* \\S"

/*
 * How many lettered multi-level headings make a document lettered, and by
 * how much they must outnumber digit-only ones.
 */

#define LETTERED_MIN 20
#define LETTERED_RATIO 2

#define CROSS_REFERENCE "\\b(?:see|refer(?:red)?\\s+to)\\s+(?:section\\s+)?(\\d+(?:\\.\\d+)+)\\b"
#define TABLE_RE "^\\s*(?:table|tab\\.)\\s+[A-Za-z0-9.-]+\\b"
#define FIGURE_RE "^\\s*(?:figure|fig\\.)\\s+[A-Za-z0-9.-]+\\b"

/* A caption names the table; a sentence merely refers to it. */

#define CAPTION_SEPARATOR "^\\s*[:–—]"
#define MAX_CAPTION_CHARS 120

/*
 * A standard that labels its own normative statements is better evidence
 * about them than any keyword count; the keywords are the fallback.
 */

#define NORMATIVE_LABEL                                                                   \
	"^\\s*(rule|requirement|recommendation|suggestion|permission|observation"          \
	"|definition)\\s+[A-Za-z0-9][A-Za-z0-9.\\-]*\\s*:"

/* Quoting a keyword mentions it; it does not impose it. */

#define QUOTED_SPAN "[\"“][^\"“”]{0,120}[\"”]"
#define DEFINED_AS "\\bis defined as\\b|\\bshall mean\\b"

/*
 * A definition names a term and then says what it means. Ordinary prose uses
 * the noun or takes a clause, and opens with a pronoun rather than the term.
 */

#define DEFINITION_TERM                                                                   \
	"(?:^|(?<=[.;]\\s))\\s*"                                                          \
	"(?!(?:this|that|these|those|it|its|which|there|they|we|you|he|she)\\b)"         \
	"[^.;:]{1,60}?\\s+means\\s+(?!that\\b|of\\b|to\\b|for\\b|by\\b)\\S"

/* The same labels, unanchored, so a unit that merged several can be spotted. */

#define LABEL_MARKER                                                                      \
	"\\b(?:rule|requirement|recommendation|suggestion|permission|observation"         \
	"|definition)\\s+[A-Za-z0-9][A-Za-z0-9.\\-]*\\s*:"

/*
 * A clause component is at most two digits and never zero-padded, which
 * separates a clause number from a binary literal, a code or a measurement.
 * A lettered document's alphabetical lists run past 99, so there a
 * component may take a third digit.
 */

#define CLAUSE_COMPONENT "0|[1-9][0-9]?"
#define LETTERED_COMPONENT "0|[1-9][0-9]{0,2}"
#define MAX_CLAUSE_DEPTH 4
#define MAX_HEADING_CHARS 120
#define MAX_SIBLING_STEP 3

/*
 * A gap this wide separates a heading from the block above it. The first
 * line of a page is treated as fully separated.
 */

#define ISOLATED_GAP 2

/*
 * A heading sets its title beside its number; a table sets a cell under a
 * column header, far to the right. The dividing distance is measured from
 * how wide the document's lines are.
 */

#define HEADING_GAP_WIDTH_SHARE 0.25
#define HEADING_GAP_FLOOR 12
#define LINE_WIDTH_QUANTILE 0.95

/* Cells are separated by a run of at least three spaces. */

#define COLUMN_GAP " {3,}"
#define DOT_LEADER "\\.{4,}"
#define PAGE_TARGET "(?:\\.{4,}|\\s{2,})\\s*(\\d{1,4})$"

/* A contents entry names a clause and the page it opens on, which outranks any heuristic. */

#define CONTENTS_TARGET "^(\\d+(?:\\.\\d+)*)\\s+.*?(?:\\.{2,}|\\s{2,})\\s*(\\d{1,4})\\s*$"
#define FRONT_MATTER_TITLE                                                              \
	"^(?:table of contents|contents|list of tables|list of figures"                  \
	"|list of abbreviations|list of acronyms|index)\\s*$"
#define DIGITS "\\d+"

/* Furniture must repeat across at least this share of the pages, about once per page. */

#define FURNITURE_PAGE_SHARE 0.5
#define FURNITURE_MIN_PAGES 3
#define FURNITURE_MAX_CHARS 200
#define FURNITURE_MAX_PER_PAGE 1.5

/* Front matter must be mostly page-target entries, not merely contain a few. */

#define FRONT_MATTER_MIN_ENTRIES 5
#define FRONT_MATTER_CONTINUATION_ENTRIES 3
#define FRONT_MATTER_SHARE 0.5

#define RESYNC "clause number does not continue the previous heading"

/** Clause-number pattern of the document being extracted on this thread. */

static thread_local const char *scheme = STANDARD_INGEST_NUMBERED;

/**
 * @brief Makes a pattern the clause numbering of the document being extracted.
 *
 * @param pattern  STANDARD_INGEST_NUMBERED or LETTERED.
 * @return The scheme in force before, for scheme_exit().
 */

static const char *scheme_enter(const char *pattern)
{
	const char *previous = scheme;

	scheme = pattern;

	return previous;
}

/**
 * @brief Restores the clause numbering in force before scheme_enter().
 *
 * @param previous  What scheme_enter() returned.
 */

static void scheme_exit(const char *previous)
{
	scheme = previous;
}

/**
 * @brief Gives the clause-number pattern of the document being extracted.
 *
 * @return The pattern text.
 */

static const char *numbered(void)
{
	return scheme;
}

/**
 * @brief Tells whether the document being extracted is numbered with part letters.
 *
 * @return true for the lettered scheme.
 */

static bool scheme_is_lettered(void)
{
	return strcmp(scheme, LETTERED) == 0;
}

/**
 * @brief Runs an extractor program and returns what it printed.
 *
 * @param command  Program and arguments.
 * @return Its standard output; NULL with a pending error.
 * @exception StandardIngestionError when the program cannot run, times out
 *            or fails.
 */

static char *run(const struct sp_strv *command)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *completed;

	opts.stdout_mode = SP_PROC_PIPE;
	opts.stderr_mode = SP_PROC_PIPE;
	opts.text = true;
	opts.timeout = 600;
	opts.raise_timeout = true;
	completed = sp_proc_run(command, &opts);
	if (!completed) {
		if (sp_err_is(&OSError) || sp_err_is(&TimeoutExpired)) {
			char *message = sp_strdup(sp_err_msg());

			sp_err_clear();
			return static_cast<char*>(sp_raise(&StandardIngestionError, "PDF extraction unavailable: %s",
					message));
		}

		return NULL;
	}

	if (completed->returncode != 0) {
		const char *err = completed->err ? completed->err : "";
		struct sp_strv *detail = sp_splitlines(sp_strip(err), false);

		return static_cast<char*>(sp_raise(&StandardIngestionError, "malformed or unsupported PDF: %s",
				detail->len ? sp_cpslice(detail->items[detail->len - 1], 0, 240)
					    : "extractor failed"));
	}

	return completed->out;
}

/**
 * @brief Extracts the layout-preserving text of every page of a PDF.
 *
 * Runs the pdfinfo and pdftotext programs. The page list always has as many
 * entries as the PDF's metadata announces: missing boundaries are filled with
 * empty pages and extra ones dropped, each with a warning.
 *
 * @param path      PDF to read; a leading "~" is expanded.
 * @param pages     Receives the text of each page.
 * @param warnings  Receives the extraction warnings, one per anomaly and per
 *                  page without text.
 * @return 0, or -1 with a pending error.
 * @exception StandardIngestionError when the path is not a regular local
 *            file, the extractor is unavailable or fails, the page count is
 *            unknown or no page holds text.
 */

int standard_ingest_extract_pdf_pages(const char *path, struct sp_strv **pages_out,
				      struct sp_strv **warnings_out)
{
	char *source = sp_path_expanduser(path);
	char *info, *text;
	struct sp_match *match;
	int64_t page_count = 0;
	struct sp_strv *pages, *warnings = sp_strv_new();
	bool any = false;

	if (!sp_fs_is_file(source) || sp_fs_is_link(source))
		return SP_RAISE_INT(&StandardIngestionError,
				    "PDF path must name a regular local file");

	info = run(sp_strv_of("pdfinfo", source, NULL));
	if (!info)
		return -1;

	match = sp_re_search_p("^Pages:\\s+(\\d+)\\s*$", SP_RE_M, info);
	if (!match || !sp_parse_int(sp_match_group(match, 1), &page_count) || page_count < 1)
		return SP_RAISE_INT(&StandardIngestionError, "PDF page count is unavailable");

	text = run(sp_strv_of("pdftotext", "-layout", "-enc", "UTF-8", source, "-", NULL));
	if (!text)
		return -1;

	pages = sp_split(text, "\f");
	if (pages->len && sp_empty(sp_strip(pages->items[pages->len - 1])))
		sp_strv_pop(pages, -1);

	if ((int64_t)pages->len < page_count) {
		while ((int64_t)pages->len < page_count)
			sp_strv_push(pages, "");
		sp_strv_push(warnings,
			     "extractor returned fewer page boundaries than PDF metadata");
	} else if ((int64_t)pages->len > page_count) {
		pages = sp_strv_slice(pages, 0, page_count);
		sp_strv_push(warnings, "extractor returned extra page boundaries; extras ignored");
	}

	for (size_t i = 0; i < pages->len; i++) {
		if (sp_empty(sp_strip(pages->items[i])))
			sp_strv_push(warnings,
				     sp_fmt("page %zu yielded no extractable text", i + 1));
		else
			any = true;
	}

	if (!any)
		return SP_RAISE_INT(&StandardIngestionError,
				    "PDF contains no extractable text; OCR is not enabled");

	*pages_out = pages;
	*warnings_out = warnings;

	return 0;
}

/* Clause numbers */

/** The components of a clause number; n is 0 when the number cannot be a clause. */

struct clause {
	int n;
	int64_t v[MAX_CLAUSE_DEPTH];
};

/**
 * @brief Gives the components of a clause number, or none when it cannot be a clause.
 *
 * A part letter is folded into the first component (A2 -> 102, D24 -> 424),
 * so lettered clauses order and nest like digit-only ones and a new part is
 * never read as the next sibling.
 *
 * @param number  Clause number; NULL reads as "".
 * @return The components; n is 0 when the number cannot be a clause.
 */

static struct clause clause_parts(const char *number)
{
	struct clause out = { 0 };
	int64_t letter = 0;
	struct sp_strv *parts;
	const char *component;

	if (!number)
		number = "";

	if (*number && sp_isalpha(sp_cpslice(number, 0, 1))) {
		if (!('A' <= number[0] && number[0] <= 'Z'))
			return out;

		letter = number[0] - 'A' + 1;
		number++;
	}

	parts = sp_split(number, ".");
	if (parts->len < 1 || parts->len > MAX_CLAUSE_DEPTH)
		return out;

	component = letter ? LETTERED_COMPONENT : CLAUSE_COMPONENT;
	for (size_t i = 0; i < parts->len; i++) {
		if (!sp_re_fullmatch_p(component, 0, parts->items[i]))
			return out;
	}

	for (size_t i = 0; i < parts->len; i++)
		out.v[i] = sp_to_int(parts->items[i]);

	/*
	 * The first component is the chapter, which stays under 100 even here; it
	 * has to, for the part letter folded into it to keep parts apart.
	 */

	if (letter && out.v[0] >= 100)
		return out;

	out.v[0] += letter * 100;
	out.n = (int)parts->len;

	return out;
}

/**
 * @brief Compares two clause numbers component by component.
 *
 * @param a  First clause.
 * @param b  Second clause.
 * @return Negative, zero or positive; a prefix sorts first.
 */

static int clause_cmp(const struct clause *a, const struct clause *b)
{
	for (int i = 0; i < a->n && i < b->n; i++) {
		if (a->v[i] != b->v[i])
			return a->v[i] < b->v[i] ? -1 : 1;
	}

	return (a->n > b->n) - (a->n < b->n);
}

/**
 * @brief Tells whether the first components of two clauses agree.
 *
 * @param a  First clause.
 * @param b  Second clause.
 * @param k  How many components to compare.
 * @return true when the first k components are equal.
 */

static bool prefix_eq(const struct clause *a, const struct clause *b, int k)
{
	for (int i = 0; i < k; i++) {
		if (a->v[i] != b->v[i])
			return false;
	}

	return true;
}

/**
 * @brief Tells whether a candidate plausibly follows a clause in one clause tree.
 *
 * @param previous   Clause read last; n is 0 when there is none.
 * @param candidate  Clause being judged.
 * @return true when it opens a first child or a near next sibling.
 */

static bool continues(const struct clause *previous, const struct clause *candidate)
{
	if (previous->n == 0)
		return false;

	if (candidate->n == previous->n + 1 && prefix_eq(candidate, previous, previous->n) &&
	    candidate->v[candidate->n - 1] <= 1)
		return true;

	for (int depth = 1; depth <= previous->n; depth++) {
		int64_t step;

		if (candidate->n != depth || !prefix_eq(candidate, previous, depth - 1))
			continue;

		step = candidate->v[depth - 1] - previous->v[depth - 1];
		if (0 < step && step <= MAX_SIBLING_STEP)
			return true;
	}

	return false;
}

/* Lines and blocks */

/** One non-blank line of a page. */

struct line {
	int64_t page;
	const char *text;
	int64_t blank_before;	/**< blank lines above, i.e. how far the gap opened */
	int64_t ordinal;	/**< position among the page's non-blank lines */
	int64_t total;		/**< number of non-blank lines on the page */
};

/**
 * @brief Splits every page into its non-blank lines, with their spacing.
 *
 * @param pages  Text of each page.
 * @return One struct sp_vec * of struct line * per page.
 */

static struct sp_vec *page_lines_of(const struct sp_strv *pages)
{
	struct sp_vec *result = sp_vec_new();

	for (size_t number = 0; number < pages->len; number++) {
		struct sp_strv *raw = sp_splitlines(pages->items[number], false);
		struct sp_strv *stripped = sp_strv_new();
		struct sp_vec *lines = sp_vec_new();
		size_t total = 0, ordinal = 0;

		for (size_t i = 0; i < raw->len; i++) {
			char *s = sp_strip(raw->items[i]);

			sp_strv_push(stripped, s);
			if (*s)
				total++;
		}

		for (size_t index = 0; index < stripped->len; index++) {
			struct line *line;
			int64_t blank = 0;

			if (!*stripped->items[index])
				continue;

			for (size_t probe = index; probe-- > 0 && !*stripped->items[probe];)
				blank++;

			line = SP_NEW(struct line);
			line->page = (int64_t)number + 1;
			line->text = stripped->items[index];
			line->blank_before = index ? blank : ISOLATED_GAP;
			line->ordinal = (int64_t)ordinal++;
			line->total = (int64_t)total;
			sp_vec_push(lines, line);
		}

		sp_vec_push(result, lines);
	}

	return result;
}

/**
 * @brief Gives how far right a clause title may sit before it is a column, not a title.
 *
 * @param page_lines  Lines of every page.
 * @return The limit, in characters.
 */

static int64_t heading_gap_limit(const struct sp_vec *page_lines)
{
	size_t n = 0, k = 0, index;
	int64_t *lengths, width;

	for (size_t p = 0; p < page_lines->len; p++)
		n += ((struct sp_vec *)page_lines->items[p])->len;

	if (n == 0)
		return HEADING_GAP_FLOOR;

	lengths = SP_NEW_N(int64_t, n);
	for (size_t p = 0; p < page_lines->len; p++) {
		const struct sp_vec *lines = static_cast<const struct sp_vec*>(page_lines->items[p]);

		for (size_t i = 0; i < lines->len; i++)
			lengths[k++] = (int64_t)sp_cplen(((struct line *)lines->items[i])->text);
	}

	for (size_t i = 1; i < n; i++) {
		int64_t v = lengths[i];
		size_t j = i;

		while (j > 0 && lengths[j - 1] > v) {
			lengths[j] = lengths[j - 1];
			j--;
		}
		lengths[j] = v;
	}

	index = (size_t)((double)n * LINE_WIDTH_QUANTILE);
	if (index > n - 1)
		index = n - 1;

	width = lengths[index];
	if ((int64_t)(HEADING_GAP_WIDTH_SHARE * (double)width) > HEADING_GAP_FLOOR)
		return (int64_t)(HEADING_GAP_WIDTH_SHARE * (double)width);

	return HEADING_GAP_FLOOR;
}

/**
 * @brief Collapses white space and page numbers so a running footer matches itself.
 *
 * @param text  Line text.
 * @return The signature.
 */

static char *signature(const char *text)
{
	return sp_re_sub_p(DIGITS, 0, "#", sp_join(" ", sp_split(text, NULL)), 0);
}

/**
 * @brief Finds the short lines that repeat in the margins of most pages.
 *
 * @param page_lines  Lines of every page.
 * @return The signatures of page furniture.
 */

static struct sp_set *furniture_signatures(const struct sp_vec *page_lines)
{
	size_t page_count = page_lines->len;
	struct sp_map *pages_seen = sp_map_new();	/* signature -> struct sp_set * of pages */
	struct sp_map *occurrences = sp_map_new();	/* signature -> int64_t * */
	struct sp_set *found = sp_set_new();
	double threshold;
	const char *key;
	void *value;

	if (page_count < FURNITURE_MIN_PAGES)
		return found;

	threshold = fmax(FURNITURE_MIN_PAGES, ceil(FURNITURE_PAGE_SHARE * (double)page_count));

	for (size_t p = 0; p < page_lines->len; p++) {
		const struct sp_vec *lines = static_cast<const struct sp_vec*>(page_lines->items[p]);

		for (size_t i = 0; i < lines->len; i++) {
			const struct line *line = static_cast<const struct line*>(lines->items[i]);
			int64_t *count;
			char *sig;

			if (sp_cplen(line->text) > FURNITURE_MAX_CHARS)
				continue;

			sig = signature(line->text);
			sp_set_add(static_cast<struct sp_set*>(sp_map_setdefault(pages_seen, sig, sp_set_new())),
				   sp_int_str(line->page));
			count = static_cast<int64_t*>(sp_map_setdefault(occurrences, sig, SP_NEW(int64_t)));
			(*count)++;
		}
	}

	SP_MAP_FOREACH(pages_seen, key, value) {
		size_t seen = sp_set_len(static_cast<const struct sp_set*>(value));
		int64_t count = *(int64_t *)sp_map_get(occurrences, key);

		if ((double)seen >= threshold &&
		    (double)count <= FURNITURE_MAX_PER_PAGE * (double)seen)
			sp_set_add(found, key);
	}

	return found;
}

/**
 * @brief Tells whether a line is a contents entry: a title trailing off to a page number.
 *
 * @param text  Line text.
 * @return true for a contents entry.
 */

static bool is_page_target(const char *text)
{
	return sp_re_search_p(PAGE_TARGET, 0, text) != NULL;
}

/** What the front-matter pass measured on one page. */

struct page_entry {
	bool present;
	int64_t targets;
	int64_t total;
	bool titled;
};

/**
 * @brief Finds the pages whose body is a contents or list-of table, not prose.
 *
 * @param page_lines  Lines of every page.
 * @param furniture   Signatures of page furniture.
 * @return One flag per page number, index 0 unused.
 */

static bool *front_matter_pages(const struct sp_vec *page_lines, const struct sp_set *furniture)
{
	size_t n = page_lines->len;
	struct page_entry *entries = SP_NEW_N(struct page_entry, n + 2);
	bool *front = SP_NEW_N(bool, n + 2);
	bool *seed = SP_NEW_N(bool, n + 2);

	for (size_t p = 0; p < n; p++) {
		const struct sp_vec *lines = static_cast<const struct sp_vec*>(page_lines->items[p]);
		struct sp_vec *body = sp_vec_new();
		struct page_entry *entry;
		int64_t page;

		for (size_t i = 0; i < lines->len; i++) {
			const struct line *line = static_cast<const struct line*>(lines->items[i]);

			if (!sp_set_has(furniture, signature(line->text)))
				sp_vec_push(body, (void *)line);
		}

		if (!body->len)
			continue;

		page = ((struct line *)body->items[0])->page;
		entry = &entries[page];
		entry->present = true;
		entry->targets = 0;
		entry->titled = false;
		for (size_t i = 0; i < body->len; i++) {
			const struct line *line = static_cast<const struct line*>(body->items[i]);

			if (is_page_target(line->text))
				entry->targets++;

			if (i < 3 && sp_re_match_p(FRONT_MATTER_TITLE, SP_RE_I, line->text))
				entry->titled = true;
		}
		entry->total = (int64_t)body->len;
	}

	for (size_t page = 1; page <= n; page++) {
		const struct page_entry *entry = &entries[page];
		bool dense;

		if (!entry->present)
			continue;

		dense = entry->targets >= FRONT_MATTER_MIN_ENTRIES &&
			(double)entry->targets >= FRONT_MATTER_SHARE * (double)entry->total;
		if (entry->titled || dense)
			front[page] = seed[page] = true;
	}

	/* A contents table usually runs on; keep following pages while they stay dense. */

	for (size_t page = 1; page <= n; page++) {
		if (!seed[page])
			continue;

		for (size_t follower = page + 1; follower <= n && entries[follower].present;
		     follower++) {
			const struct page_entry *entry = &entries[follower];

			if (entry->targets < FRONT_MATTER_CONTINUATION_ENTRIES ||
			    (double)entry->targets < FRONT_MATTER_SHARE * (double)entry->total)
				break;

			front[follower] = true;
		}
	}

	return front;
}

/** A run of lines that becomes one canonical unit, or a heading. */

struct block {
	int64_t page;
	struct sp_vec *lines;	/**< struct line * */
	int64_t blank_before;
	bool is_furniture;
	bool after_annex;
	const char *text;
	int64_t cells;
	enum standard_layout_kind layout_kind;
	const char *section;	/**< NULL when the block opens no clause */
	struct sp_strv *warnings;
};

/**
 * @brief Allocates a block over some lines.
 *
 * @param page          Page of the block.
 * @param lines         Its lines (struct line *).
 * @param blank_before  Blank lines above it.
 * @param is_furniture  Whether it is page furniture.
 * @return The block, not yet finished.
 */

static struct block *block_new(int64_t page, struct sp_vec *lines, int64_t blank_before,
			       bool is_furniture)
{
	struct block *self = SP_NEW(struct block);

	self->page = page;
	self->lines = lines;
	self->blank_before = blank_before;
	self->is_furniture = is_furniture;
	self->text = "";
	self->cells = 1;
	self->layout_kind = STANDARD_LAYOUT_KIND_PROSE;
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Computes a block's text and the most cells any of its lines holds.
 *
 * @param self  Block.
 * @return The block.
 */

static struct block *block_finish(struct block *self)
{
	struct sp_strv *parts = sp_strv_new();

	self->cells = 0;
	for (size_t i = 0; i < self->lines->len; i++) {
		const struct line *line = static_cast<const struct line*>(self->lines->items[i]);
		int64_t cells = (int64_t)sp_re_split_p(COLUMN_GAP, 0, line->text, 0)->len;

		sp_strv_push(parts, line->text);
		if (cells > self->cells)
			self->cells = cells;
	}

	self->text = sp_join(" ", parts);

	return self;
}

/**
 * @brief Builds a new block over part of a block's lines, keeping page and furniture.
 *
 * @param self   Block.
 * @param start  First line.
 * @param stop   Line just past the last; SP_END for the rest.
 * @return The new, finished block.
 */

static struct block *block_slice(const struct block *self, int64_t start, int64_t stop)
{
	struct block *part = block_new(self->page, sp_vec_slice(self->lines, start, stop),
				       start == 0 ? self->blank_before : 0, self->is_furniture);

	part->after_annex = self->after_annex;
	part->layout_kind = self->layout_kind;

	return block_finish(part);
}

/**
 * @brief Groups a page's lines into blocks, splitting on blanks and on candidates.
 *
 * @param lines      Lines of the page (struct line *).
 * @param furniture  Signatures of page furniture.
 * @param running    "page:ordinal" of the running headers, furniture told
 *                   apart by position rather than by repetition.
 * @return The blocks (struct block *).
 */

static struct sp_vec *blocks_of(const struct sp_vec *lines, const struct sp_set *furniture,
				const struct sp_set *running)
{
	struct sp_vec *result = sp_vec_new();
	struct block *current = NULL;

	for (size_t i = 0; i < lines->len; i++) {
		struct line *line = static_cast<struct line*>(lines->items[i]);
		bool is_furniture = sp_set_has(furniture, signature(line->text)) ||
				    sp_set_has(running, sp_fmt("%lld:%lld", (long long)line->page,
							       (long long)line->ordinal));
		bool opens = line->blank_before > 0 || is_furniture ||
			     (current && current->is_furniture) ||
			     sp_re_match_p(numbered(), 0, line->text) ||
			     sp_re_match_p(TABLE_RE, SP_RE_I, line->text) ||
			     sp_re_match_p(FIGURE_RE, SP_RE_I, line->text) ||
			     sp_re_match_p(STANDARD_INGEST_ANNEX, SP_RE_I, line->text);

		if (!current || opens) {
			struct sp_vec *own = sp_vec_new();

			if (current)
				sp_vec_push(result, block_finish(current));

			sp_vec_push(own, line);
			current = block_new(line->page, own, line->blank_before, is_furniture);
		} else {
			sp_vec_push(current->lines, line);
		}
	}

	if (current)
		sp_vec_push(result, block_finish(current));

	return result;
}

/* Classification */

/**
 * @brief Tells whether a text ends with one of the given characters, trailing
 *        white space ignored.
 *
 * @param text   Text.
 * @param chars  Characters that may end it.
 * @return true when it does.
 */

static bool ends_with_any(const char *text, const char *chars)
{
	char *trimmed = sp_rstrip(text);
	size_t len = strlen(trimmed);

	return len > 0 && strchr(chars, trimmed[len - 1]) != NULL;
}

/**
 * @brief Tells whether a block is laid out like an isolated heading rather than a body line.
 *
 * A clause number that does not continue the hierarchy needs the page to
 * argue for it: standing alone, titled, and not one more row of a table
 * already running down the page.
 *
 * @param block      Block whose text matches the clause-number pattern.
 * @param neighbour  Last block before it that is not furniture, or NULL.
 * @return true when the layout supports a heading.
 */

static bool heading_layout_evidence(const struct block *block, const struct block *neighbour)
{
	const char *title = sp_match_group(sp_re_match_p(numbered(), 0, block->text), 2);
	char *first = sp_cpslice(title ? title : "", 0, 1);

	return block->blank_before > 0 && block->lines->len == 1 &&
	       sp_cplen(block->text) <= MAX_HEADING_CHARS && block->cells <= 2 &&
	       sp_isupper(first) && !ends_with_any(block->text, ".;,:") &&
	       (!neighbour || neighbour->layout_kind != STANDARD_LAYOUT_KIND_COLUMNAR ||
		block->blank_before >= ISOLATED_GAP);
}

/**
 * @brief Tells whether an annex line opens on its own titled line, not mid-sentence.
 *
 * @param block  Block opening with the annex line.
 * @return true when it is set like a heading.
 */

static bool annex_heading(const struct block *block)
{
	return block->blank_before > 0 && block->cells <= 2 &&
	       sp_cplen(block->text) <= MAX_HEADING_CHARS &&
	       !sp_re_search_p(DOT_LEADER, 0, block->text);
}

/**
 * @brief Counts the spaces between a clause number and its title, i.e. how it was set.
 *
 * @param text  Line text.
 * @return The gap in characters; 1000000 when the line has no clause number.
 */

static int64_t title_gap(const char *text)
{
	char *stripped = sp_strip(text);
	struct sp_match *match = sp_re_match_p(numbered(), 0, stripped);

	if (!match)
		return 1000000;

	return (int64_t)sp_cplen(sp_slice(stripped, 0, sp_match_start(match, 2))) -
	       (int64_t)sp_cplen(sp_match_group(match, 1));
}

/**
 * @brief Accepts a block as a clause heading, or leaves it as body.
 *
 * @param block      Block to judge; may receive a warning.
 * @param previous   Clause read last; n is 0 when there is none.
 * @param neighbour  Last block before it that is not furniture, or NULL.
 * @param gap_limit  Widest title gap a heading may have.
 * @param number     Receives the clause number when accepted.
 * @param parts      Receives its components when accepted.
 * @return true when the block is a heading.
 */

static bool classify_heading(struct block *block, const struct clause *previous,
			     const struct block *neighbour, int64_t gap_limit,
			     const char **number, struct clause *parts)
{
	struct sp_match *match = sp_re_match_p(numbered(), 0, block->text);
	struct clause found;

	if (!match)
		return false;

	*number = sp_match_group(match, 1);
	found = clause_parts(*number);
	if (found.n == 0)
		return false;

	/*
	 * A lettered document's sections have at least two levels (A1.1); a lone
	 * letter-and-number is a name, the instruction sets, or a chapter whose
	 * number every section under it carries anyway.
	 */

	if (scheme_is_lettered() && found.n < 2)
		return false;

	if (block->cells >= 3 || sp_re_search_p(DOT_LEADER, 0, block->text))
		return false;

	/* The title sits under a column header rather than beside its number. */

	if (title_gap(block->text) > gap_limit)
		return false;

	/*
	 * Two cells is ambiguous between a heading and a row; a number that
	 * continues the clause tree settles it.
	 */

	if (continues(previous, &found)) {
		*parts = found;
		return true;
	}

	if (block->layout_kind == STANDARD_LAYOUT_KIND_COLUMNAR)
		return false;

	if (heading_layout_evidence(block, neighbour)) {
		sp_strv_push(block->warnings, RESYNC);
		*parts = found;
		return true;
	}

	return false;
}

/**
 * @brief Reads the clause and page of a contents entry.
 *
 * @param text  Line text.
 * @param page  Receives the page the entry names.
 * @return The clause number; NULL when the line is not a contents entry.
 */

static const char *contents_target(const char *text, int64_t *page)
{
	struct sp_match *match = sp_re_match_p(CONTENTS_TARGET, 0, text);

	if (!match || clause_parts(sp_match_group(match, 1)).n == 0)
		return NULL;

	*page = sp_to_int(sp_match_group(match, 2));

	return sp_match_group(match, 1);
}

/**
 * @brief Gives the most frequent value of a tally, the first counted on a tie.
 *
 * @param keys    Values in first-counted order.
 * @param counts  Count of each value.
 * @param n       Number of values.
 * @param out     Receives the value.
 * @return false when the tally is empty.
 */

static bool most_common(const int64_t *keys, const int64_t *counts, size_t n, int64_t *out)
{
	size_t best = 0;

	if (n == 0)
		return false;

	for (size_t i = 1; i < n; i++) {
		if (counts[i] > counts[best])
			best = i;
	}

	*out = keys[best];

	return true;
}

/**
 * @brief Adds one occurrence of a value to a tally kept in first-counted order.
 *
 * @param keys    Values counted so far.
 * @param counts  Their counts.
 * @param n       Number of values, updated.
 * @param value   Value to count.
 */

static void tally(int64_t *keys, int64_t *counts, size_t *n, int64_t value)
{
	for (size_t i = 0; i < *n; i++) {
		if (keys[i] == value) {
			counts[i]++;
			return;
		}
	}

	keys[*n] = value;
	counts[*n] = 1;
	(*n)++;
}

/**
 * @brief Measures how far the printed page numbers sit from the extracted ones.
 *
 * @param headings  Heading blocks (struct block *).
 * @param targets   Clause -> printed page (int64_t *) from the contents table.
 * @param offset    Receives the most common offset.
 * @return false when no singly claimed heading is in the contents.
 */

static bool printed_page_offset(const struct sp_vec *headings, const struct sp_map *targets,
				int64_t *offset)
{
	struct sp_map *claims = sp_map_new();	/* section -> int64_t * */
	int64_t *keys = SP_NEW_N(int64_t, headings->len + 1);
	int64_t *counts = SP_NEW_N(int64_t, headings->len + 1);
	size_t n = 0;

	for (size_t i = 0; i < headings->len; i++) {
		const struct block *block = static_cast<const struct block*>(headings->items[i]);
		int64_t *count = static_cast<int64_t*>(sp_map_setdefault(claims, block->section, SP_NEW(int64_t)));

		(*count)++;
	}

	for (size_t i = 0; i < headings->len; i++) {
		const struct block *block = static_cast<const struct block*>(headings->items[i]);
		int64_t *target = static_cast<int64_t*>(sp_map_get(targets, block->section));

		if (*(int64_t *)sp_map_get(claims, block->section) == 1 && target)
			tally(keys, counts, &n, block->page - *target);
	}

	return most_common(keys, counts, n, offset);
}

/** How strongly a heading reading holds its clause number; lower wins. */

struct rank {
	int64_t v[5];
};

/**
 * @brief Compares two ranks lexicographically.
 *
 * @param a  First rank.
 * @param b  Second rank.
 * @return Negative, zero or positive.
 */

static int rank_cmp(const struct rank *a, const struct rank *b)
{
	for (int i = 0; i < 5; i++) {
		if (a->v[i] != b->v[i])
			return a->v[i] < b->v[i] ? -1 : 1;
	}

	return 0;
}

/** A clause number and the heading reading that holds it. */

struct claim {
	struct block *block;
	struct rank score;
};

/**
 * @brief Keeps one reading per clause number; later re-openings are table columns.
 *
 * A body clause outranks one read after an annex began, because an annex
 * renumbers in its own namespace. Then comes the page the contents table
 * gives for that clause, the document speaking for itself. Only when it is
 * silent do the heuristics decide: the reading that continued the hierarchy,
 * then the one set like a heading rather than a column, and finally the
 * earlier reading.
 *
 * @param headings  Heading blocks in document order; losers become prose.
 * @param targets   Clause -> printed page (int64_t *) from the contents table.
 */

static void drop_reopened_clauses(const struct sp_vec *headings, const struct sp_map *targets)
{
	int64_t offset = 0;
	bool have_offset = printed_page_offset(headings, targets, &offset);
	struct sp_map *claimed = sp_map_new();	/* section -> struct claim * */

	for (size_t order = 0; order < headings->len; order++) {
		struct block *block = static_cast<struct block*>(headings->items[order]);
		int64_t *target = static_cast<int64_t*>(sp_map_get(targets, block->section ? block->section : ""));
		struct claim *held = static_cast<struct claim*>(sp_map_get(claimed, block->section));
		struct rank score;
		struct block *loser;

		score.v[0] = block->after_annex ? 1 : 0;
		score.v[1] = (!target || !have_offset) ? 0
						       : (block->page == *target + offset ? 0 : 1);
		score.v[2] = sp_strv_contains(block->warnings, RESYNC) ? 1 : 0;
		score.v[3] = title_gap(block->text);
		score.v[4] = (int64_t)order;

		if (!held) {
			struct claim *claim = SP_NEW(struct claim);

			claim->block = block;
			claim->score = score;
			sp_map_set(claimed, block->section, claim);
			continue;
		}

		loser = rank_cmp(&score, &held->score) >= 0 ? block : held->block;
		if (loser == held->block) {
			struct claim *claim = SP_NEW(struct claim);

			claim->block = block;
			claim->score = score;
			sp_map_set(claimed, block->section, claim);
		}

		loser->layout_kind = STANDARD_LAYOUT_KIND_PROSE;
		loser->section = NULL;
		sp_strv_push(loser->warnings, "clause number was already opened earlier");
	}
}

/**
 * @brief Tells whether a line captions a table or figure rather than discussing one.
 *
 * @param text       Line text.
 * @param reference  TABLE_RE or FIGURE_RE.
 * @return true for a caption.
 */

static bool is_caption(const char *text, const char *reference)
{
	struct sp_match *match = sp_re_match_p(reference, SP_RE_I, text);
	char *stripped;

	if (!match)
		return false;

	if (sp_re_match_p(CAPTION_SEPARATOR, 0, text + sp_match_end(match, 0)))
		return true;

	stripped = sp_strip(text);

	return sp_cplen(stripped) <= MAX_CAPTION_CHARS && !sp_endswith(stripped, ".");
}

/**
 * @brief Flags column-shaped blocks from layout alone, before any clause is read.
 *
 * Three or more cells is a table row on its own evidence. Two cells is only
 * a row while a table caption is open and nothing has broken the run.
 *
 * @param blocks  Blocks of one page (struct block *).
 */

static void mark_columns(struct sp_vec *blocks)
{
	bool table_run = false;

	for (size_t i = 0; i < blocks->len; i++) {
		struct block *block = static_cast<struct block*>(blocks->items[i]);

		if (block->is_furniture)
			continue;

		/*
		 * A gap this wide ends the table; rows are set tight against each
		 * other, so whatever follows starts something new.
		 */

		if (block->blank_before >= ISOLATED_GAP && block->cells < 3)
			table_run = false;

		if (is_caption(block->text, TABLE_RE)) {
			table_run = true;
			continue;
		}

		if (block->cells >= 3 || (table_run && block->cells == 2)) {
			block->layout_kind = STANDARD_LAYOUT_KIND_COLUMNAR;
			table_run = true;
		} else if (block->cells == 1) {
			table_run = false;
		}
	}
}

/**
 * @brief Gives the content type a normative label stands for.
 *
 * @param label  The label word, case folded.
 * @return The content type; UNKNOWN for a word that is not a label.
 */

static enum standard_content_type label_content_type(const char *label)
{
	if (sp_streq(label, "rule") || sp_streq(label, "requirement"))
		return STANDARD_CONTENT_TYPE_REQUIREMENT;

	if (sp_streq(label, "recommendation") || sp_streq(label, "suggestion"))
		return STANDARD_CONTENT_TYPE_RECOMMENDATION;

	if (sp_streq(label, "definition"))
		return STANDARD_CONTENT_TYPE_DEFINITION;

	if (sp_streq(label, "permission") || sp_streq(label, "observation"))
		return STANDARD_CONTENT_TYPE_INFORMATIVE;

	return STANDARD_CONTENT_TYPE_UNKNOWN;
}

/**
 * @brief Finds the normative keyword a text uses, quoted mentions aside.
 *
 * @param text  Unit text.
 * @return SHALL, SHOULD, MUST or MAY, the first found in that order; NONE.
 */

static enum standard_modality modality_of(const char *text)
{
	static const struct {
		const char *pattern;
		enum standard_modality value;
	} words[] = {
		{ "\\bshall\\b", STANDARD_MODALITY_SHALL },
		{ "\\bshould\\b", STANDARD_MODALITY_SHOULD },
		{ "\\bmust\\b", STANDARD_MODALITY_MUST },
		{ "\\bmay\\b", STANDARD_MODALITY_MAY },
	};
	char *unquoted = sp_re_sub_p(QUOTED_SPAN, 0, " ", text, 0);

	for (size_t i = 0; i < SP_ARRAY_LEN(words); i++) {
		if (sp_re_search_p(words[i].pattern, SP_RE_I, unquoted))
			return words[i].value;
	}

	return STANDARD_MODALITY_NONE;
}

/**
 * @brief Decides what a unit is from its text and the keyword it uses.
 *
 * @param text        Unit text.
 * @param modality    Keyword the text uses.
 * @param structured  Receives whether the unit needs structured review.
 * @return The content type.
 */

static enum standard_content_type content_type_of(const char *text,
						  enum standard_modality modality,
						  bool *structured)
{
	struct sp_match *label;

	*structured = false;
	if (is_caption(text, TABLE_RE)) {
		*structured = true;
		return STANDARD_CONTENT_TYPE_TABLE;
	}

	if (is_caption(text, FIGURE_RE)) {
		*structured = true;
		return STANDARD_CONTENT_TYPE_FIGURE;
	}

	/* The document says what this paragraph is; believe it over the keywords. */

	label = sp_re_match_p(NORMATIVE_LABEL, SP_RE_I, text);
	if (label)
		return label_content_type(sp_casefold(sp_match_group(label, 1)));

	if (sp_re_search_p("\\bformula\\b|^\\s*equation\\s+", SP_RE_I, text)) {
		*structured = true;
		return STANDARD_CONTENT_TYPE_FORMULA;
	}

	if (modality == STANDARD_MODALITY_SHALL || modality == STANDARD_MODALITY_MUST)
		return STANDARD_CONTENT_TYPE_REQUIREMENT;

	if (modality == STANDARD_MODALITY_SHOULD)
		return STANDARD_CONTENT_TYPE_RECOMMENDATION;

	if (sp_re_search_p(DEFINED_AS, SP_RE_I, text) ||
	    sp_re_search_p(DEFINITION_TERM, SP_RE_I, text))
		return STANDARD_CONTENT_TYPE_DEFINITION;

	if (sp_re_search_p("\\bexample\\b", SP_RE_I, text))
		return STANDARD_CONTENT_TYPE_EXAMPLE;

	if (sp_re_search_p("\\binformative\\b", SP_RE_I, text))
		return STANDARD_CONTENT_TYPE_INFORMATIVE;

	return STANDARD_CONTENT_TYPE_UNKNOWN;
}

/**
 * @brief Decides once, for the whole document, whether clauses carry a part letter.
 *
 * @param page_lines  Lines of every page.
 * @return LETTERED or STANDARD_INGEST_NUMBERED.
 */

static const char *numbering_scheme(const struct sp_vec *page_lines)
{
	int64_t lettered = 0, digits = 0;

	for (size_t p = 0; p < page_lines->len; p++) {
		const struct sp_vec *lines = static_cast<const struct sp_vec*>(page_lines->items[p]);

		for (size_t i = 0; i < lines->len; i++) {
			const char *text = ((struct line *)lines->items[i])->text;

			if (sp_re_match_p(LETTERED_HEADING, 0, text))
				lettered++;
			else if (sp_re_match_p(DIGITS_HEADING, 0, text))
				digits++;
		}
	}

	if (lettered >= LETTERED_MIN && lettered > LETTERED_RATIO * digits)
		return LETTERED;

	return STANDARD_INGEST_NUMBERED;
}

/**
 * @brief Finds the running header of each page of a lettered document, and the
 *        part title printed above it.
 *
 * @param page_lines  Lines of every page.
 * @return "page:ordinal" of each.
 */

static struct sp_set *running_headers(const struct sp_vec *page_lines)
{
	struct sp_set *found = sp_set_new();

	for (size_t p = 0; p < page_lines->len; p++) {
		const struct sp_vec *lines = static_cast<const struct sp_vec*>(page_lines->items[p]);

		for (size_t i = 0; i < lines->len && i < 3; i++) {
			const struct line *line = static_cast<const struct line*>(lines->items[i]);

			if (sp_re_match_p(RUNNING_HEADER, 0, line->text)) {
				sp_set_add(found, sp_fmt("%lld:%lld", (long long)line->page,
							 (long long)line->ordinal));
				if (line->ordinal == 1)
					sp_set_add(found, sp_fmt("%lld:0", (long long)line->page));

				break;
			}
		}
	}

	return found;
}

/** A block ready to become a unit, with what the page pass found about it. */

struct prepared {
	struct block *block;
	bool is_front;
	bool is_toc;
	bool resets;	/**< an annex opened just before it */
};

/**
 * @brief Segments the lines of every page into canonical units, the numbering
 *        scheme already decided.
 *
 * @param page_lines         Lines of every page.
 * @param standard_id        Standard being ingested.
 * @param revision           Revision of that standard.
 * @param pdf_sha256         Hash of the source PDF.
 * @param extractor_version  Version recorded in each unit.
 * @param progress           Progress callback, or NULL.
 * @param progress_ctx       Context of the callback.
 * @param running            "page:ordinal" of the running headers.
 * @return The units (struct standard_document_unit *); NULL with a pending error.
 * @exception StandardSchemaError when a unit cannot be built.
 */

static struct sp_vec *canonical_units_of(const struct sp_vec *page_lines, const char *standard_id,
					 const char *revision, const char *pdf_sha256,
					 const char *extractor_version,
					 standard_progress_fn progress, void *progress_ctx,
					 const struct sp_set *running)
{
	int64_t gap_limit = heading_gap_limit(page_lines);
	struct sp_set *furniture = furniture_signatures(page_lines);
	bool *front_matter = front_matter_pages(page_lines, furniture);
	struct sp_vec *prepared = sp_vec_new(), *headings = sp_vec_new(), *units = sp_vec_new();
	struct sp_map *contents_targets = sp_map_new();	/* clause -> int64_t * */
	struct clause previous = { 0 };
	bool after_annex = false;
	const char *current_section = NULL, *parent_source_id = NULL;
	struct sp_map *heading_levels = sp_map_new();	/* level -> heading text */
	int64_t position = 0;
	const struct block *previous_body = NULL;

	for (size_t page_index = 0; page_index < page_lines->len; page_index++) {
		struct sp_vec *blocks, *pending;
		const struct block *neighbour = NULL;
		bool current_section_reset = false;

		standard_progress_report(progress, progress_ctx, "structuring pages",
					 spv_int((int64_t)page_index + 1),
					 spv_int((int64_t)page_lines->len));
		blocks = blocks_of(static_cast<const struct sp_vec*>(page_lines->items[page_index]), furniture, running);
		mark_columns(blocks);
		pending = sp_vec_copy(blocks);

		while (pending->len) {
			struct block *block = static_cast<struct block*>(sp_vec_pop(pending, 0));
			bool is_front, is_toc;
			struct prepared *item;

			block->after_annex = after_annex;
			is_front = block->page < (int64_t)page_lines->len + 2 &&
				   front_matter[block->page];
			is_toc = is_front && is_page_target(block->text);

			if (block->is_furniture) {
				block->layout_kind = STANDARD_LAYOUT_KIND_FURNITURE;
			} else if (is_toc) {
				block->layout_kind = STANDARD_LAYOUT_KIND_TOC_ENTRY;
			} else if (is_front) {
				/* front matter keeps its layout */
			} else if (sp_re_match_p(STANDARD_INGEST_ANNEX, SP_RE_I, block->text) &&
				   annex_heading(block->lines->len > 1 ? block_slice(block, 0, 1)
								       : block)) {
				/*
				 * An annex restarts numbering in a namespace of its own.
				 * Forget the clause we were in rather than invent a heading
				 * for it, and stop filing what follows under the last body
				 * clause.
				 */

				previous.n = 0;
				current_section_reset = true;
				after_annex = true;
				sp_strv_push(block->warnings,
					     "annex or appendix heading resets clause numbering");
			} else {
				/*
				 * A heading and the paragraph under it often arrive with no
				 * blank line between them. Judge the opening line on its
				 * own, and give the heading its own canonical unit.
				 */

				struct block *probe =
					block->lines->len > 1 ? block_slice(block, 0, 1) : block;
				const char *number = NULL;
				struct clause parts;
				bool heading = classify_heading(probe, &previous, neighbour,
								gap_limit, &number, &parts);

				if (heading && probe != block) {
					sp_vec_insert(pending, 0, block_slice(block, 1, SP_END));
					block = probe;
				}

				if (heading) {
					block->section = number;
					previous = parts;
					block->layout_kind = STANDARD_LAYOUT_KIND_HEADING;
					sp_vec_push(headings, block);
				}
			}

			if (is_toc) {
				int64_t page = 0;
				const char *target = contents_target(block->text, &page);

				if (target && !sp_map_has(contents_targets, target)) {
					int64_t *value = SP_NEW(int64_t);

					*value = page;
					sp_map_set(contents_targets, target, value);
				}
			}

			item = SP_NEW(struct prepared);
			item->block = block;
			item->is_front = is_front;
			item->is_toc = is_toc;
			item->resets = current_section_reset;
			sp_vec_push(prepared, item);
			current_section_reset = false;

			if (!block->is_furniture)
				neighbour = block;
		}
	}

	drop_reopened_clauses(headings, contents_targets);

	for (size_t i = 0; i < prepared->len; i++) {
		const struct prepared *item = static_cast<const struct prepared*>(prepared->items[i]);
		struct block *block = item->block;
		struct standard_document_unit *unit;
		bool is_heading, excluded, structured, continuation;
		const char *section;
		struct sp_strv *heading_path = sp_strv_new(), *warnings;
		enum standard_modality modality;
		enum standard_content_type content_type;
		char *source_id;

		position++;

		if (item->resets) {
			current_section = NULL;
			heading_levels = sp_map_new();
			parent_source_id = NULL;
		}

		is_heading = block->layout_kind == STANDARD_LAYOUT_KIND_HEADING;
		excluded = block->is_furniture || item->is_toc;

		if (is_heading) {
			int64_t level;
			struct sp_map *kept = sp_map_new();
			const char *key;
			void *value;

			current_section = block->section;
			level = (int64_t)sp_count(current_section, ".") + 1;
			sp_map_set(heading_levels, sp_int_str(level), (void *)block->text);
			SP_MAP_FOREACH(heading_levels, key, value) {
				if (sp_to_int(key) <= level)
					sp_map_set(kept, key, value);
			}
			heading_levels = kept;
		}

		section = (excluded || item->is_front) ? NULL : current_section;
		if (!(excluded || item->is_front)) {
			for (int64_t level = 1; level <= MAX_CLAUSE_DEPTH + 1; level++) {
				const char *text = static_cast<const char*>(sp_map_get(heading_levels, sp_int_str(level)));

				if (text)
					sp_strv_push(heading_path, text);
			}
		}

		modality = modality_of(block->text);

		/*
		 * Content type says what a unit is; modality records the words it
		 * uses. Front matter may still say "shall", which is worth keeping.
		 */

		if (block->is_furniture) {
			content_type = STANDARD_CONTENT_TYPE_PAGE_FURNITURE;
			structured = false;
		} else if (item->is_front) {
			content_type = STANDARD_CONTENT_TYPE_FRONT_MATTER;
			structured = false;
		} else {
			content_type = content_type_of(block->text, modality, &structured);
		}

		if (block->layout_kind == STANDARD_LAYOUT_KIND_COLUMNAR)
			structured = true;

		continuation = block->layout_kind == STANDARD_LAYOUT_KIND_COLUMNAR &&
			       previous_body && previous_body->page == block->page - 1 &&
			       previous_body->layout_kind == STANDARD_LAYOUT_KIND_COLUMNAR;
		source_id = standard_schema_make_source_id(standard_id, revision, block->page,
							   section, position, block->text);
		if (!source_id)
			return NULL;

		warnings = sp_strv_copy(block->warnings);
		if (structured)
			sp_strv_push(warnings, "complex visual structure requires human review");
		if (sp_re_findall_p(LABEL_MARKER, SP_RE_I, block->text)->len > 1)
			sp_strv_push(warnings, STANDARD_INGEST_COARSE_UNIT_WARNING);

		unit = standard_document_unit_new();
		unit->source_id = source_id;
		unit->standard_id = standard_id;
		unit->revision = revision;
		unit->section = section;
		unit->page = block->page;
		unit->heading_path = heading_path;
		unit->content_type = content_type;
		unit->modality = modality;
		unit->text = block->text;
		unit->parent_source_id = (is_heading || excluded) ? NULL : parent_source_id;
		unit->cross_references = sp_strv_new();
		if (!excluded)
			unit->cross_references = sp_strv_unique(
				sp_re_findall_p(CROSS_REFERENCE, SP_RE_I, block->text));
		unit->source_pdf_sha256 = pdf_sha256;
		unit->source_content_sha256 = standard_schema_source_content_sha256(block->text);
		unit->extractor_version = extractor_version;
		unit->warnings = warnings;
		unit->needs_review = structured;
		unit->needs_structured_review = structured;
		unit->schema_version = STANDARD_SCHEMA_STANDARD_UNIT_SCHEMA_VERSION;
		unit->layout_kind = block->layout_kind;
		unit->retrievable = !excluded;
		unit->is_front_matter = item->is_front;
		unit->is_toc_entry = item->is_toc;
		unit->possible_table_continuation = continuation;
		unit->unit_position = position;
		if (standard_document_unit_post_init(unit) < 0)
			return NULL;

		sp_vec_push(units, unit);

		if (is_heading)
			parent_source_id = source_id;

		if (!block->is_furniture)
			previous_body = block;
	}

	return units;
}

/**
 * @brief Segments page texts into the canonical units of a corpus.
 *
 * The numbering scheme, digits only or a part letter first, is decided once
 * for the whole document before any heading is read.
 *
 * @param pages              Text of each page, in order.
 * @param standard_id        Standard being ingested.
 * @param revision           Revision of that standard.
 * @param pdf_sha256         Hash of the source PDF.
 * @param extractor_version  Version recorded in each unit; NULL means
 *                           STANDARD_INGEST_EXTRACTOR_VERSION.
 * @param progress           Progress callback, or NULL.
 * @param progress_ctx       Context of the callback.
 * @return The units in reading order (struct standard_document_unit *); NULL
 *         with a pending error on failure.
 * @exception StandardSchemaError when a unit cannot be built, e.g. on a
 *            malformed PDF hash.
 */

struct sp_vec *standard_ingest_canonical_units(const struct sp_strv *pages,
					       const char *standard_id, const char *revision,
					       const char *pdf_sha256,
					       const char *extractor_version,
					       standard_progress_fn progress, void *progress_ctx)
{
	struct sp_vec *page_lines = page_lines_of(pages);
	const char *chosen = numbering_scheme(page_lines);
	const char *saved = scheme_enter(chosen);
	struct sp_vec *units;

	units = canonical_units_of(page_lines, standard_id, revision, pdf_sha256,
				   extractor_version ? extractor_version
						     : STANDARD_INGEST_EXTRACTOR_VERSION,
				   progress, progress_ctx,
				   strcmp(chosen, LETTERED) == 0 ? running_headers(page_lines)
								 : sp_set_new());
	scheme_exit(saved);

	return units;
}

/**
 * @brief Orders units by reading position.
 *
 * @param a    First unit.
 * @param b    Second unit.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_position(const void *a, const void *b, void *ctx)
{
	const struct standard_document_unit *x = static_cast<const struct standard_document_unit*>(a), *y = static_cast<const struct standard_document_unit*>(b);

	return (x->unit_position > y->unit_position) - (x->unit_position < y->unit_position);
}

/**
 * @brief Orders units by page, then source id.
 *
 * @param a    First unit.
 * @param b    Second unit.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_page_id(const void *a, const void *b, void *ctx)
{
	const struct standard_document_unit *x = static_cast<const struct standard_document_unit*>(a), *y = static_cast<const struct standard_document_unit*>(b);

	if (x->page != y->page)
		return x->page < y->page ? -1 : 1;

	return strcmp(x->source_id, y->source_id);
}

/**
 * @brief Tallies a name into a dict of counts.
 *
 * @param counts  Dict of int.
 * @param name    Name to count.
 */

static void count_name(sp_val *counts, const char *name)
{
	spv_set_int(counts, name, spv_get_int(counts, name, 0) + 1);
}

/**
 * @brief Gives a dict of counts with its keys in code-point order.
 *
 * @param counts  Dict of int.
 * @return The sorted copy.
 */

static sp_val *sorted_counts(const sp_val *counts)
{
	struct sp_strv *keys = spv_keys(counts);
	sp_val *out = spv_dict();

	sp_strv_sort(keys);
	for (size_t i = 0; i < keys->len; i++)
		spv_set(out, keys->items[i], spv_get(counts, keys->items[i]));

	return out;
}

/**
 * @brief Aggregates metadata-only evidence about how a corpus was segmented.
 *
 * Order-dependent measures need reading order. A schema-2 unit records its
 * position; for an older corpus only page-then-id order is available, so
 * those measures are approximate and reading_order_recoverable is false.
 *
 * @param units  Units of one corpus (struct standard_document_unit *).
 * @return A dict of counts and versions, from "extractor_version" to
 *         "content_type_counts"; heading_units is None when reading order is
 *         not recoverable.
 */

sp_val *standard_ingest_extraction_diagnostics(const struct sp_vec *units)
{
	bool ordered_known = units->len > 0;
	struct sp_vec *ordered = sp_vec_copy(units);
	struct sp_set *distinct = sp_set_new(), *invalid = sp_set_new();
	struct sp_set *versions_set = sp_set_new();
	struct clause *transitions = SP_NEW_N(struct clause, units->len + 1);
	size_t nt = 0;
	int64_t headings = 0, backwards = 0, duplicates = 0, schema = 0, pages = 0;
	int64_t on_invalid = 0, without = 0, front = 0, toc = 0, furniture = 0, retrievable = 0;
	int64_t columnar = 0, structured = 0, continuation = 0, tables = 0, figures = 0;
	sp_val *anchors = spv_dict(), *modalities = spv_dict(), *types = spv_dict(), *value;
	struct sp_strv *distinct_sorted, *versions;
	const char *name;

	for (size_t i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (unit->schema_version < 2)
			ordered_known = false;
	}

	sp_vec_sort(ordered, ordered_known ? by_position : by_page_id, NULL);

	for (size_t i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (unit->layout_kind == STANDARD_LAYOUT_KIND_HEADING)
			headings++;

		if (!sp_empty(unit->section))
			sp_set_add(distinct, unit->section);

		sp_set_add(versions_set, unit->extractor_version);
		if (unit->schema_version > schema)
			schema = unit->schema_version;
		if (unit->page > pages)
			pages = unit->page;
	}

	distinct_sorted = sp_set_sorted(distinct);
	for (size_t i = 0; i < distinct_sorted->len; i++) {
		if (clause_parts(distinct_sorted->items[i]).n == 0)
			sp_set_add(invalid, distinct_sorted->items[i]);
	}

	for (size_t i = 0; i < ordered->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(ordered->items[i]);
		struct clause parts = clause_parts(unit->section);

		if (parts.n && (nt == 0 || clause_cmp(&transitions[nt - 1], &parts) != 0))
			transitions[nt++] = parts;
	}

	for (size_t i = 0; i + 1 < nt; i++) {
		if (clause_cmp(&transitions[i + 1], &transitions[i]) < 0)
			backwards++;
	}

	for (size_t i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (standard_crossrefs_section_anchor(unit))
			count_name(anchors, unit->section);

		if (unit->section && sp_set_has(invalid, unit->section))
			on_invalid++;
		if (sp_empty(unit->section))
			without++;
		if (unit->is_front_matter)
			front++;
		if (unit->is_toc_entry)
			toc++;
		if (unit->content_type == STANDARD_CONTENT_TYPE_PAGE_FURNITURE)
			furniture++;
		if (unit->retrievable)
			retrievable++;
		if (unit->layout_kind == STANDARD_LAYOUT_KIND_COLUMNAR)
			columnar++;
		if (unit->needs_structured_review)
			structured++;
		if (unit->possible_table_continuation)
			continuation++;
		if (unit->content_type == STANDARD_CONTENT_TYPE_TABLE)
			tables++;
		if (unit->content_type == STANDARD_CONTENT_TYPE_FIGURE)
			figures++;

		count_name(modalities, standard_modality_str(unit->modality));
		count_name(types, standard_content_type_str(unit->content_type));
	}

	SPV_DICT_FOREACH(anchors, name, value) {
		(void)name;
		if (spv_as_int(value, 0) > 1)
			duplicates++;
	}

	versions = sp_set_sorted(versions_set);

	return spv_dict_of(
		"extractor_version", spv_str(versions->len == 1 ? versions->items[0]
								: sp_join(",", versions)),
		"corpus_schema_version", spv_int(schema),
		"reading_order_recoverable", spv_bool(ordered_known),
		"unit_count", spv_int((int64_t)units->len),
		"page_count", spv_int(pages),
		"heading_units", ordered_known ? spv_int(headings) : NULL,
		"distinct_sections", spv_int((int64_t)distinct_sorted->len),
		"invalid_section_ids", spv_int((int64_t)sp_set_len(invalid)),
		"units_on_invalid_sections", spv_int(on_invalid),
		"units_without_section", spv_int(without),
		"section_transitions", spv_int((int64_t)nt),
		"backwards_transitions", spv_int(backwards),
		"duplicate_section_anchors", spv_int(duplicates),
		"section_anchors", spv_int((int64_t)spv_len(anchors)),
		"front_matter_units", spv_int(front),
		"toc_entry_units", spv_int(toc),
		"page_furniture_units", spv_int(furniture),
		"retrievable_units", spv_int(retrievable),
		"columnar_units", spv_int(columnar),
		"structured_review_units", spv_int(structured),
		"table_continuation_units", spv_int(continuation),
		"table_caption_units", spv_int(tables),
		"figure_caption_units", spv_int(figures),
		"modality_counts", sorted_counts(modalities),
		"content_type_counts", sorted_counts(types), NULL);
}

/**
 * @brief Orders clause numbers by their components.
 *
 * @param a    First clause number.
 * @param b    Second clause number.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_clause(const void *a, const void *b, void *ctx)
{
	struct clause x = clause_parts(static_cast<const char*>(a)), y = clause_parts(static_cast<const char*>(b));

	return clause_cmp(&x, &y);
}

/**
 * @brief Checks detected clause headings against the document's contents table.
 *
 * The contents table names each clause and the page it opens on. Comparing
 * the two is the one check on extraction that does not consult the extractor.
 *
 * @param units  Units of one corpus (struct standard_document_unit *).
 * @return A dict: contents_entries_with_a_page, headings_detected,
 *         clauses_in_both, printed_page_offset, page_agreement,
 *         page_disagreement, agreement_rate, advertised_not_detected,
 *         detected_not_advertised, disagreements.
 */

sp_val *standard_ingest_verify_against_contents(const struct sp_vec *units)
{
	struct sp_map *targets = sp_map_new();	/* clause -> int64_t * */
	struct sp_map *headings = sp_map_new();	/* clause -> unit */
	struct sp_vec *shared = sp_vec_new(), *advertised = sp_vec_new();
	int64_t *keys, *counts, offset = 0;
	size_t n = 0;
	bool have_offset;
	sp_val *agreed = spv_list(), *disagreed = spv_list(), *missing = spv_list();
	int64_t detected_only = 0;
	const char *key;
	void *value;

	for (size_t i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (unit->is_toc_entry) {
			int64_t page = 0;
			const char *target = contents_target(unit->text, &page);

			if (target && !sp_map_has(targets, target)) {
				int64_t *p = SP_NEW(int64_t);

				*p = page;
				sp_map_set(targets, target, p);
			}
		}
	}

	for (size_t i = 0; i < units->len; i++) {
		struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(units->items[i]);

		if (unit->layout_kind == STANDARD_LAYOUT_KIND_HEADING && !sp_empty(unit->section))
			sp_map_set(headings, unit->section, unit);
	}

	SP_MAP_FOREACH(targets, key, value) {
		(void)value;
		if (sp_map_has(headings, key))
			sp_vec_push(shared, (void *)key);
		else
			sp_vec_push(advertised, (void *)key);
	}

	SP_MAP_FOREACH(headings, key, value) {
		(void)value;
		if (!sp_map_has(targets, key))
			detected_only++;
	}

	sp_vec_sort(shared, by_clause, NULL);
	sp_vec_sort(advertised, by_clause, NULL);

	keys = SP_NEW_N(int64_t, shared->len + 1);
	counts = SP_NEW_N(int64_t, shared->len + 1);
	for (size_t i = 0; i < shared->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(sp_map_get(headings, static_cast<const char*>(shared->items[i])));

		tally(keys, counts, &n,
		      unit->page - *(int64_t *)sp_map_get(targets, static_cast<const char*>(shared->items[i])));
	}

	have_offset = most_common(keys, counts, n, &offset);

	for (size_t i = 0; i < shared->len; i++) {
		const char *clause = static_cast<const char*>(shared->items[i]);
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(sp_map_get(headings, clause));
		int64_t contents_page = *(int64_t *)sp_map_get(targets, clause);
		int64_t expected = contents_page + (have_offset ? offset : 0);

		spv_append(unit->page == expected ? agreed : disagreed,
			   spv_dict_of("clause", spv_str(clause),
				       "contents_page", spv_int(contents_page),
				       "expected_page", spv_int(expected),
				       "detected_page", spv_int(unit->page),
				       "delta", spv_int(unit->page - expected), NULL));
	}

	for (size_t i = 0; i < advertised->len; i++)
		spv_append(missing, spv_str(static_cast<const char*>(advertised->items[i])));

	return spv_dict_of(
		"contents_entries_with_a_page", spv_int((int64_t)sp_map_len(targets)),
		"headings_detected", spv_int((int64_t)sp_map_len(headings)),
		"clauses_in_both", spv_int((int64_t)shared->len),
		"printed_page_offset", have_offset ? spv_int(offset) : NULL,
		"page_agreement", spv_int((int64_t)spv_len(agreed)),
		"page_disagreement", spv_int((int64_t)spv_len(disagreed)),
		"agreement_rate",
		shared->len ? spv_float(strtod(sp_fmt("%.4f", (double)spv_len(agreed) /
							     (double)shared->len), NULL))
			    : NULL,
		"advertised_not_detected", missing,
		"detected_not_advertised", spv_int(detected_only),
		"disagreements", disagreed, NULL);
}

/**
 * @brief Gives the current UTC time as an ISO 8601 timestamp, to the second.
 *
 * @return "YYYY-MM-DDTHH:MM:SS+00:00".
 */

static char *utc_now_seconds(void)
{
	time_t now = time(NULL);
	struct tm tm;
	char out[64];

	gmtime_r(&now, &tm);
	strftime(out, sizeof(out), "%Y-%m-%dT%H:%M:%S+00:00", &tm);

	return sp_strdup(out);
}

/**
 * @brief Builds the ingestion manifest of freshly extracted units.
 *
 * @param units                Units of the corpus (struct standard_document_unit *).
 * @param standard_id          Standard being ingested.
 * @param revision             Revision of that standard.
 * @param pdf_sha256           Hash of the source PDF.
 * @param filename             Name of the source file, without its directory.
 * @param page_count           Number of pages extracted.
 * @param warnings             Extraction warnings to record.
 * @param source_origin        Origin class of the document.
 * @param retain_pdf           Whether the store keeps the raw PDF.
 * @param ingestion_timestamp  Timestamp to record; NULL or "" means now, UTC,
 *                             to the second.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError when the manifest would describe an empty
 *            document or carry a malformed hash.
 */

struct standard_ingestion_manifest *standard_ingest_build_manifest(
	const struct sp_vec *units, const char *standard_id, const char *revision,
	const char *pdf_sha256, const char *filename, int64_t page_count,
	const struct sp_strv *warnings, const char *source_origin, bool retain_pdf,
	const char *ingestion_timestamp)
{
	struct standard_ingestion_manifest *manifest = standard_ingestion_manifest_new();
	struct sp_set *sections = sp_set_new();

	manifest->standard_id = standard_id;
	manifest->revision = revision;
	manifest->source_pdf_sha256 = pdf_sha256;
	manifest->logical_source_filename = filename;
	manifest->ingestion_timestamp = !sp_empty(ingestion_timestamp) ? ingestion_timestamp
								       : utc_now_seconds();
	manifest->extractor_version = STANDARD_INGEST_EXTRACTOR_VERSION;
	manifest->page_count = page_count;
	manifest->canonical_unit_count = (int64_t)units->len;
	for (size_t i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (!sp_empty(unit->section))
			sp_set_add(sections, unit->section);

		switch (unit->content_type) {
		case STANDARD_CONTENT_TYPE_REQUIREMENT:
			manifest->requirement_count++;
			break;
		case STANDARD_CONTENT_TYPE_RECOMMENDATION:
			manifest->recommendation_count++;
			break;
		case STANDARD_CONTENT_TYPE_DEFINITION:
			manifest->definition_count++;
			break;
		case STANDARD_CONTENT_TYPE_TABLE:
		case STANDARD_CONTENT_TYPE_FIGURE:
			manifest->table_figure_marker_count++;
			break;
		default:
			break;
		}
	}
	manifest->section_count = (int64_t)sp_set_len(sections);
	manifest->warnings = sp_strv_copy(warnings);
	manifest->extraction_errors = sp_strv_new();
	manifest->human_validation_status = HUMAN_VALIDATION_STATUS_NOT_REVIEWED;
	manifest->corpus_manifest_sha256 = standard_store_corpus_fingerprint(units);
	manifest->source_origin = source_origin;
	manifest->raw_pdf_retained = retain_pdf;
	manifest->corpus_schema_version = STANDARD_SCHEMA_STANDARD_UNIT_SCHEMA_VERSION;
	if (standard_ingestion_manifest_post_init(manifest) < 0)
		return NULL;

	return manifest;
}

/**
 * @brief Extracts a corpus without deciding where, or whether, it is stored.
 *
 * @param pdf_path     PDF to read; a leading "~" is expanded.
 * @param standard_id  Standard being ingested.
 * @param revision     Revision of that standard.
 * @param opts         Options; NULL means the defaults.
 * @return Manifest, units and PDF bytes; NULL with a pending error on failure.
 * @exception StandardIngestionError when the path is not a regular local
 *            file, extraction fails or produces no canonical unit.
 * @exception StandardSchemaError when a unit or the manifest cannot be built.
 */

struct standard_ingest_extract_corpus_result *standard_ingest_extract_corpus(
	const char *pdf_path, const char *standard_id, const char *revision,
	const struct standard_ingest_extract_corpus_opts *opts)
{
	static const struct standard_ingest_extract_corpus_opts defaults = { 0 };
	struct standard_ingest_extract_corpus_result *result;
	char *source = sp_path_expanduser(pdf_path), *pdf_sha;
	struct sp_bytes *pdf_bytes;
	struct sp_strv *pages, *warnings;
	struct sp_vec *units;
	struct standard_ingestion_manifest *manifest;

	if (!opts)
		opts = &defaults;

	if (!sp_fs_is_file(source) || sp_fs_is_link(source))
		return static_cast<struct standard_ingest_extract_corpus_result*>(sp_raise(&StandardIngestionError, "PDF path must name a regular local file"));

	pdf_bytes = sp_fs_read_bytes(source);
	if (!pdf_bytes)
		return NULL;

	pdf_sha = sp_sha256_hex_bytes(pdf_bytes->data, pdf_bytes->len);
	standard_progress_report(opts->progress, opts->progress_ctx, "extracting text", NULL, NULL);
	if (standard_ingest_extract_pdf_pages(source, &pages, &warnings) < 0)
		return NULL;

	units = standard_ingest_canonical_units(pages, standard_id, revision, pdf_sha, NULL,
						opts->progress, opts->progress_ctx);
	if (!units)
		return NULL;

	if (!units->len)
		return static_cast<struct standard_ingest_extract_corpus_result*>(sp_raise(&StandardIngestionError,
				"PDF extraction produced no canonical units"));

	manifest = standard_ingest_build_manifest(
		units, standard_id, revision, pdf_sha, sp_path_name(source), (int64_t)pages->len,
		warnings, opts->source_origin ? opts->source_origin : "LICENSED_STANDARD",
		opts->retain_pdf, opts->ingestion_timestamp);
	if (!manifest)
		return NULL;

	result = SP_NEW(struct standard_ingest_extract_corpus_result);
	result->manifest = manifest;
	result->units = units;
	result->pdf_bytes = *pdf_bytes;

	return result;
}

/**
 * @brief Counts the members two sets share and the members of each alone.
 *
 * @param a  Old set.
 * @param b  New set.
 * @return A dict: retained, removed, added.
 */

static sp_val *set_delta(const struct sp_set *a, const struct sp_set *b)
{
	return spv_dict_of("retained", spv_int((int64_t)sp_set_len(sp_set_intersection(a, b))),
			   "removed", spv_int((int64_t)sp_set_len(sp_set_difference(a, b))),
			   "added", spv_int((int64_t)sp_set_len(sp_set_difference(b, a))), NULL);
}

/**
 * @brief Compares two extractions of one document, metadata only.
 *
 * Never returns any normative text.
 *
 * @param old        Units of the active corpus (struct standard_document_unit *).
 * @param candidate  Units of the candidate corpus.
 * @return A dict: "old" and "candidate" diagnostics, then retained, removed
 *         and added counts under "source_ids" and "unit_text".
 */

sp_val *standard_ingest_compare_extractions(const struct sp_vec *old,
					    const struct sp_vec *candidate)
{
	struct sp_set *old_ids = sp_set_new(), *new_ids = sp_set_new();
	struct sp_set *old_manifest = sp_set_new(), *new_manifest = sp_set_new();

	for (size_t i = 0; i < old->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(old->items[i]);

		sp_set_add(old_ids, unit->source_id);
		sp_set_add(old_manifest, unit->source_content_sha256);
	}

	for (size_t i = 0; i < candidate->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(candidate->items[i]);

		sp_set_add(new_ids, unit->source_id);
		sp_set_add(new_manifest, unit->source_content_sha256);
	}

	return spv_dict_of("old", standard_ingest_extraction_diagnostics(old),
			   "candidate", standard_ingest_extraction_diagnostics(candidate),
			   "source_ids", set_delta(old_ids, new_ids),
			   "unit_text", set_delta(old_manifest, new_manifest), NULL);
}

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary fixed point.
 */

static double monotonic(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Re-extracts into an isolated candidate corpus; nothing becomes active.
 *
 * The candidate is the same PDF, so the same document: it takes the active
 * corpus's origin unless told otherwise.
 *
 * @param store        Store holding the active corpus.
 * @param pdf_path     PDF to read; must be the one the active corpus came from.
 * @param standard_id  Standard to re-extract.
 * @param revision     Revision of that standard.
 * @param opts         Options; NULL means the defaults.
 * @param diagnostics  Receives the diagnostics stored with the candidate, a
 *                     dict whose "comparison" key compares it with the
 *                     active corpus. May be NULL.
 * @return The candidate's identifier; NULL with a pending error on failure.
 * @exception StandardCollisionError when the PDF differs from the active
 *            corpus's source.
 * @exception StandardIngestionError when extraction fails.
 * @exception StandardLayoutError when layout extraction fails.
 * @exception FileNotFoundError when the revision has no active corpus.
 */

const char *standard_ingest_ingest_candidate(
	struct standard_store *store, const char *pdf_path, const char *standard_id,
	const char *revision, const struct standard_ingest_ingest_candidate_opts *opts,
	sp_val **diagnostics_out)
{
	static const struct standard_ingest_ingest_candidate_opts defaults = { 0 };
	struct standard_ingestion_manifest *active_manifest;
	struct sp_vec *active_units;
	struct standard_ingest_extract_corpus_opts extract = { 0 };
	struct standard_ingest_extract_corpus_result *extracted;
	struct standard_ingestion_manifest *manifest;
	struct sp_bytes layout = { NULL, 0 };
	bool have_layout = false;
	double layout_seconds = 0;
	sp_val *diagnostics;
	char *candidate_id;

	if (!opts)
		opts = &defaults;

	active_manifest = standard_store_load_manifest(store, standard_id, revision);
	if (!active_manifest)
		return NULL;

	active_units = standard_store_load_units(store, standard_id, revision);
	if (!active_units)
		return NULL;

	extract.source_origin = !sp_empty(opts->source_origin) ? opts->source_origin
								: active_manifest->source_origin;
	extract.ingestion_timestamp = opts->ingestion_timestamp;
	extracted = standard_ingest_extract_corpus(pdf_path, standard_id, revision, &extract);
	if (!extracted)
		return NULL;

	manifest = extracted->manifest;
	if (!sp_streq(manifest->source_pdf_sha256, active_manifest->source_pdf_sha256))
		return static_cast<const char*>(sp_raise(&StandardCollisionError,
				"candidate was extracted from a different source PDF"));

	if (opts->with_layout) {
		double started = monotonic();
		sp_val *artifact = standard_layout_extract_layout(pdf_path,
								 manifest->source_pdf_sha256);

		if (!artifact)
			return NULL;

		layout = standard_layout_layout_bytes(artifact);
		if (!layout.data)
			return NULL;

		have_layout = true;
		layout_seconds = strtod(sp_fmt("%.3f", monotonic() - started), NULL);
	}

	diagnostics = spv_dict_of(
		"schema_version", spv_int(1),
		"standard_id", spv_str(standard_id),
		"revision", spv_str(revision),
		"source_pdf_sha256", spv_str(manifest->source_pdf_sha256),
		"candidate_corpus_sha256", spv_str(manifest->corpus_manifest_sha256),
		"active_corpus_sha256", spv_str(active_manifest->corpus_manifest_sha256),
		"active_extractor_version", spv_str(active_manifest->extractor_version),
		"candidate_extractor_version", spv_str(manifest->extractor_version),
		"layout_artifact_present", spv_bool(have_layout),
		"layout_extraction_seconds", have_layout ? spv_float(layout_seconds) : NULL,
		"layout_artifact_bytes", have_layout ? spv_int((int64_t)layout.len) : NULL,
		"comparison", standard_ingest_compare_extractions(active_units, extracted->units),
		NULL);
	candidate_id = standard_store_save_candidate(store, manifest, extracted->units, diagnostics,
						     have_layout ? &layout : NULL);
	if (!candidate_id)
		return NULL;

	if (diagnostics_out)
		*diagnostics_out = diagnostics;

	return candidate_id;
}

/**
 * @brief Ingests a PDF as a revision of a standard and stores its corpus.
 *
 * A revision label that already exists with a different source PDF is
 * rejected before any content is parsed. Ingesting the identical PDF again
 * returns the manifest stored the first time.
 *
 * @param store        Store to write to.
 * @param pdf_path     PDF to read; a leading "~" is expanded.
 * @param standard_id  Standard being ingested.
 * @param revision     Revision of that standard.
 * @param opts         Options; NULL means the defaults.
 * @return The stored manifest; NULL with a pending error on failure.
 * @exception StandardIngestionError when the path is not a regular local
 *            file or extraction fails.
 * @exception StandardCollisionError when the revision exists with another PDF.
 */

struct standard_ingestion_manifest *standard_ingest_ingest_pdf(
	struct standard_store *store, const char *pdf_path, const char *standard_id,
	const char *revision, const struct standard_ingest_ingest_pdf_opts *opts)
{
	static const struct standard_ingest_ingest_pdf_opts defaults = { 0 };
	char *source = sp_path_expanduser(pdf_path), *pdf_sha;
	struct sp_bytes *bytes;
	struct standard_ingestion_manifest *existing;
	struct standard_ingest_extract_corpus_opts extract = { 0 };
	struct standard_ingest_extract_corpus_result *extracted;

	if (!opts)
		opts = &defaults;

	if (!sp_fs_is_file(source) || sp_fs_is_link(source))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardIngestionError, "PDF path must name a regular local file"));

	bytes = sp_fs_read_bytes(source);
	if (!bytes)
		return NULL;

	pdf_sha = sp_sha256_hex_bytes(bytes->data, bytes->len);

	/* Reject a colliding revision before parsing potentially sensitive content. */

	existing = standard_store_load_manifest(store, standard_id, revision);
	if (!existing) {
		if (!sp_err_is(&FileNotFoundError))
			return NULL;

		sp_err_clear();
	}

	if (existing && !sp_streq(existing->source_pdf_sha256, pdf_sha))
		return static_cast<struct standard_ingestion_manifest*>(sp_raise(&StandardCollisionError,
				"revision label already exists with different source PDF"));

	extract.retain_pdf = opts->retain_pdf;
	extract.source_origin = opts->source_origin;
	extract.ingestion_timestamp = opts->ingestion_timestamp;
	extract.progress = opts->progress;
	extract.progress_ctx = opts->progress_ctx;
	extracted = standard_ingest_extract_corpus(source, standard_id, revision, &extract);
	if (!extracted)
		return NULL;

	/* Identical reingestion returns the prior timestamp-bearing manifest. */

	return standard_store_save_ingestion(store, extracted->manifest, extracted->units,
					     opts->retain_pdf ? &extracted->pdf_bytes : NULL,
					     opts->progress, opts->progress_ctx);
}
