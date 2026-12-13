/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Command-line parsing: see sp_args.h.
 *
 * The file has three parts: the declaration of parsers and arguments, the
 * formatter that lays out usage and help, and the parse itself. The parse
 * first classifies every string as an option ('O') or an argument ('A'), then
 * matches each argument's arity against that pattern, as a regular expression.
 */

#include <common/sp_args.h>

#include <errno.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

SP_EXC_DEFINE(ArgumentError, Exception);
SP_EXC_DEFINE(ArgumentTypeError, Exception);

/* Arities the caller cannot ask for: the subcommand argument, and no value at all. */

#define NARGS_PARSER (-5)
#define NARGS_FLAG (-7)

#define UNRECOGNIZED_ARGS_ATTR "_unrecognized_args"

/** One declared argument. */

struct sp_args_arg {
	struct sp_args *parser;
	enum sp_args_action action;
	struct sp_strv *option_strings;      /**< empty for a positional */
	const char *dest;
	int nargs;
	sp_val *const_;
	sp_val *dflt;
	const struct sp_args_type *type;
	sp_val *choices;
	bool required;
	const char *help;
	const char *metavar;
	const struct sp_strv *metavar_tuple;
	const char *version;
	const char *prog_prefix;             /**< subcommand argument: prefix of the program names */
	struct sp_map *parsers;              /**< subcommand argument: name -> struct sp_args */
	struct sp_vec *choice_actions;       /**< subcommand argument: struct sp_args_arg, help lines */
};

/** A help section, or a set of mutually exclusive arguments. */

struct sp_args_group {
	struct sp_args *parser;
	struct sp_args_group *container;     /**< mutually exclusive: the section listing its arguments */
	const char *title;
	const char *description;
	struct sp_vec *actions;              /**< struct sp_args_arg */
	bool mutex;
	bool required;
};

/** A parser. */

struct sp_args {
	const char *prog;
	const char *usage;
	const char *description;
	const char *epilog;
	int formatter;
	bool allow_abbrev;
	bool exit_on_error;
	struct sp_vec *actions;              /**< struct sp_args_arg, in declaration order */
	struct sp_map *option_actions;       /**< option string -> struct sp_args_arg */
	struct sp_vec *groups;               /**< struct sp_args_group: the help sections */
	struct sp_vec *mutex_groups;         /**< struct sp_args_group */
	sp_val *defaults;                    /**< dict of the parser-level defaults */
	bool has_negative_number_optionals;
	struct sp_args_group *positionals;
	struct sp_args_group *optionals;
	struct sp_args_group *subparsers;    /**< section of the subcommand argument, NULL without one */
	const struct sp_exc_type *build_err_type;
	const char *build_err_msg;
};

/** A compiled regular expression and its match buffer. */

struct rx {
	pcre2_code *code;
	pcre2_match_data *data;
};

/**
 * @brief Compiles a pattern that is part of this file.
 *
 * @param pattern  The pattern.
 * @return The compiled expression, to release with rx_free().
 */

static struct rx *rx_new(const char *pattern)
{
	struct rx *rx = SP_NEW(struct rx);
	PCRE2_SIZE offset;
	int code;

	rx->code = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
				 PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF, &code, &offset, NULL);

	if (!rx->code)
		sp_panic("sp_args: pattern %s does not compile (error %d)", pattern, code);

	rx->data = pcre2_match_data_create_from_pattern(rx->code, NULL);

	return rx;
}

/**
 * @brief Releases a compiled expression.
 *
 * @param rx  The expression.
 */

static void rx_free(struct rx *rx)
{
	pcre2_match_data_free(rx->data);
	pcre2_code_free(rx->code);
}

/**
 * @brief Looks for the pattern in a string.
 *
 * @param rx        The expression.
 * @param subject   The string.
 * @param start     Byte offset the search starts at.
 * @param anchored  The match must begin at start.
 * @return The byte offsets of the match and of its groups, two per group;
 *         NULL without a match.
 */

static PCRE2_SIZE *rx_exec(struct rx *rx, const char *subject, size_t start, bool anchored)
{
	int rc = pcre2_match(rx->code, (PCRE2_SPTR)subject, strlen(subject), start,
			     anchored ? PCRE2_ANCHORED : 0, rx->data, NULL);

	return rc < 0 ? NULL : pcre2_get_ovector_pointer(rx->data);
}

/**
 * @brief Whether a help text or a dest is the suppression marker.
 *
 * @param s  The text; may be NULL.
 * @return true for SP_ARGS_SUPPRESS.
 */

static bool is_suppress(const char *s)
{
	return s && !strcmp(s, SP_ARGS_SUPPRESS);
}

/**
 * @brief Whether a default or a value is the suppression marker.
 *
 * @param v  The value; may be NULL.
 * @return true for the string SP_ARGS_SUPPRESS.
 */

static bool is_suppress_val(const sp_val *v)
{
	return spv_is_str(v) && is_suppress(v->u.s);
}

/**
 * @brief Whether an argument is an option, as opposed to a positional.
 *
 * @param a  The argument.
 * @return true when it has option strings.
 */

static bool is_optional(const struct sp_args_arg *a)
{
	return a->option_strings->len > 0;
}

/**
 * @brief n spaces.
 *
 * @param n  How many; a negative count gives none.
 * @return The spaces.
 */

static char *spaces(int64_t n)
{
	return sp_repeat(" ", n > 0 ? (size_t)n : 0);
}

/**
 * @brief The names of an argument's choices, as the usage shows them.
 *
 * @param a  The argument.
 * @return The choices as strings; NULL when the argument has none.
 */

static struct sp_strv *choice_strs(const struct sp_args_arg *a)
{
	struct sp_strv *out;
	size_t i;

	if (a->parsers)
		return sp_map_keys(a->parsers);

	if (!a->choices)
		return NULL;

	out = sp_strv_new();

	for (i = 0; i < spv_len(a->choices); i++)
		sp_strv_push(out, spv_to_str(spv_at(a->choices, (int64_t)i)));

	return out;
}

/**
 * @brief The name error messages give an argument.
 *
 * @param a  The argument; may be NULL.
 * @return Its option strings joined by '/', else its metavar, its dest, its
 *         choices in braces; NULL when it has none of them.
 */

static const char *action_name(const struct sp_args_arg *a)
{
	struct sp_strv *choices;

	if (!a)
		return NULL;

	if (is_optional(a))
		return sp_join("/", a->option_strings);

	if (a->metavar && !is_suppress(a->metavar))
		return a->metavar;

	if (a->dest && !is_suppress(a->dest))
		return a->dest;

	choices = choice_strs(a);

	if (choices && choices->len)
		return sp_cat("{", sp_join(",", choices), "}", NULL);

	return NULL;
}

/**
 * @brief Raises the error of one argument: "argument NAME: message".
 *
 * @param a    The argument; NULL for a message that names none.
 * @param fmt  The message, printf style.
 * @return NULL, always.
 */

static void *SP_PRINTF(2, 3) arg_error(const struct sp_args_arg *a, const char *fmt, ...)
{
	const char *name = action_name(a);
	char *msg;
	va_list ap;

	va_start(ap, fmt);
	msg = sp_vfmt(fmt, ap);
	va_end(ap);

	if (!name)
		return sp_raise(&ArgumentError, "%s", msg);

	return sp_raise(&ArgumentError, "argument %s: %s", name, msg);
}

/**
 * @brief Raises a declaration error and keeps it for the next parse.
 *
 * @param p     The parser being declared.
 * @param type  The exception.
 * @param fmt   The message, printf style.
 * @return NULL, always.
 */

static void *SP_PRINTF(3, 4) build_error(struct sp_args *p, const struct sp_exc_type *type,
					 const char *fmt, ...)
{
	char *msg;
	va_list ap;

	va_start(ap, fmt);
	msg = sp_vfmt(fmt, ap);
	va_end(ap);

	if (!p->build_err_type) {
		p->build_err_type = type;
		p->build_err_msg = msg;
	}

	return sp_raise(type, "%s", msg);
}

/**
 * @brief Looks up a name of a %(name)s reference.
 *
 * @param ctx    The lookup's context.
 * @param name   The name between the parentheses.
 * @param found  Set to false when the name is unknown.
 * @return The value to format; None is a valid one.
 */

typedef sp_val *(*percent_lookup_fn)(void *ctx, const char *name, bool *found);

/**
 * @brief Expands %(name)s references and %% in a text.
 *
 * @param text    The text.
 * @param lookup  Gives the value of a name.
 * @param ctx     Its context.
 * @return The expanded text; an unknown name expands to nothing.
 */

static char *percent_format(const char *text, percent_lookup_fn lookup, void *ctx)
{
	struct sp_buf *out = sp_buf_new();
	const char *p = text, *close;
	sp_val *value;
	bool found;
	char *name;

	while (*p) {
		if (*p != '%') {
			sp_buf_addc(out, *p++);
			continue;
		}

		if (p[1] == '%') {
			sp_buf_addc(out, '%');
			p += 2;
			continue;
		}

		close = p[1] == '(' ? strchr(p, ')') : NULL;

		if (!close) {
			sp_buf_addc(out, *p++);
			continue;
		}

		name = sp_strndup(p + 2, (size_t)(close - p - 2));
		p = close + 1;
		p += strspn(p, "-+ #0123456789.");
		found = true;
		value = lookup(ctx, name, &found);

		if (found)
			sp_buf_add(out, *p == 'r' ? spv_repr(value) : spv_to_str(value));

		if (*p)
			p++;
	}

	return sp_strdup(sp_buf_str(out));
}

/**
 * @brief The only name a usage or a description may reference: prog.
 *
 * @param ctx    The program name.
 * @param name   The referenced name.
 * @param found  Set to false for any other name.
 * @return The program name as a value.
 */

static sp_val *lookup_prog(void *ctx, const char *name, bool *found)
{
	if (strcmp(name, "prog")) {
		*found = false;

		return NULL;
	}

	return spv_str(static_cast<const char*>(ctx));
}

/**
 * @brief Width of the terminal: COLUMNS, else the terminal on stdout, else 80.
 *
 * @return The number of columns.
 */

static int64_t terminal_columns(void)
{
	const char *env = getenv("COLUMNS");
	struct winsize ws;
	int64_t columns = 0;

	if (env && sp_parse_int(env, &columns) && columns > 0)
		return columns;

	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
		return ws.ws_col;

	return 80;
}

/*
 * Formatter.
 */

/** What a help section holds, in order. */

enum fmt_kind {
	FMT_SECTION,
	FMT_TEXT,
	FMT_USAGE,
	FMT_ACTION,
};

struct fmt_section;

/** One piece of a help section, laid out once every piece is known. */

struct fmt_item {
	enum fmt_kind kind;
	struct fmt_section *section;
	const char *text;                    /**< FMT_TEXT: the text; FMT_USAGE: the given usage */
	const struct sp_vec *actions;        /**< FMT_USAGE */
	const struct sp_vec *groups;         /**< FMT_USAGE: the mutually exclusive groups */
	const char *prefix;                  /**< FMT_USAGE: NULL for "usage: " */
	struct sp_args_arg *action;          /**< FMT_ACTION */
};

/** A help section: an optional heading over indented items. */

struct fmt_section {
	struct fmt_section *parent;
	const char *heading;
	struct sp_vec *items;                /**< struct fmt_item */
};

/** The layout state of one usage or help text. */

struct formatter {
	const char *prog;
	int flags;
	int64_t indent_increment;
	int64_t max_help_position;
	int64_t width;
	int64_t current_indent;
	int64_t action_max_length;           /**< widest argument column, which places the helps */
	struct fmt_section *root;
	struct fmt_section *current;
};

/**
 * @brief Creates an empty section.
 *
 * @param parent   The enclosing section; NULL for the root.
 * @param heading  Its heading; may be NULL.
 * @return The section.
 */

static struct fmt_section *fmt_section_new(struct fmt_section *parent, const char *heading)
{
	struct fmt_section *section = SP_NEW(struct fmt_section);

	section->parent = parent;
	section->heading = heading;
	section->items = sp_vec_new();

	return section;
}

/**
 * @brief Creates the formatter of a parser, sized to the terminal.
 *
 * @param p  The parser.
 * @return The formatter.
 */

static struct formatter *fmt_new(const struct sp_args *p)
{
	struct formatter *f = SP_NEW(struct formatter);
	int64_t room;

	f->prog = p->prog;
	f->flags = p->formatter;
	f->indent_increment = 2;
	f->width = terminal_columns() - 2;
	room = f->width - 20 > f->indent_increment * 2 ? f->width - 20 : f->indent_increment * 2;
	f->max_help_position = room < 24 ? room : 24;
	f->root = fmt_section_new(NULL, NULL);
	f->current = f->root;

	return f;
}

/**
 * @brief Appends an item to the section being filled.
 *
 * @param f     The formatter.
 * @param kind  The item's kind.
 * @return The item, for the caller to complete.
 */

static struct fmt_item *fmt_add_item(struct formatter *f, enum fmt_kind kind)
{
	struct fmt_item *item = SP_NEW(struct fmt_item);

	item->kind = kind;
	sp_vec_push(f->current->items, item);

	return item;
}

/**
 * @brief Opens a section under the current one.
 *
 * @param f        The formatter.
 * @param heading  The section's heading; may be NULL.
 */

static void fmt_start_section(struct formatter *f, const char *heading)
{
	struct fmt_section *section = fmt_section_new(f->current, heading);

	f->current_indent += f->indent_increment;
	fmt_add_item(f, FMT_SECTION)->section = section;
	f->current = section;
}

/**
 * @brief Closes the section opened last.
 *
 * @param f  The formatter.
 */

static void fmt_end_section(struct formatter *f)
{
	f->current = f->current->parent;
	f->current_indent -= f->indent_increment;
}

/**
 * @brief Adds a paragraph, unless it is absent or suppressed.
 *
 * @param f     The formatter.
 * @param text  The paragraph; may be NULL.
 */

static void fmt_add_text(struct formatter *f, const char *text)
{
	if (text && !is_suppress(text))
		fmt_add_item(f, FMT_TEXT)->text = text;
}

/**
 * @brief Adds the usage line, unless the given usage is suppressed.
 *
 * @param f        The formatter.
 * @param usage    The parser's own usage text; NULL to generate it.
 * @param actions  The arguments it shows.
 * @param groups   The mutually exclusive groups.
 * @param prefix   What precedes it; NULL for "usage: ".
 */

static void fmt_add_usage(struct formatter *f, const char *usage, const struct sp_vec *actions,
			  const struct sp_vec *groups, const char *prefix)
{
	struct fmt_item *item;

	if (is_suppress(usage))
		return;

	item = fmt_add_item(f, FMT_USAGE);
	item->text = usage;
	item->actions = actions;
	item->groups = groups;
	item->prefix = prefix;
}

/**
 * @brief The placeholders of an argument's values.
 *
 * @param a      The argument.
 * @param dflt   The placeholder when the argument names none and has no choices.
 * @param count  How many are wanted.
 * @return The argument's own tuple of placeholders when it has one, else
 *         count times the same placeholder.
 */

static struct sp_strv *metavars(const struct sp_args_arg *a, const char *dflt, size_t count)
{
	struct sp_strv *out;
	const char *result;
	size_t i;

	if (a->metavar_tuple)
		return sp_strv_copy(a->metavar_tuple);

	if (a->metavar)
		result = a->metavar;
	else if (a->choices || a->parsers)
		result = sp_cat("{", sp_join(",", choice_strs(a)), "}", NULL);
	else
		result = dflt;

	out = sp_strv_new();

	for (i = 0; i < count; i++)
		sp_strv_push(out, result);

	return out;
}

/**
 * @brief The values of an argument as the usage writes them, by arity.
 *
 * @param a     The argument.
 * @param dflt  The default placeholder.
 * @return For instance "FILE", "[FILE]", "[FILE ...]" or "FILE [FILE ...]".
 */

static char *format_args(const struct sp_args_arg *a, const char *dflt)
{
	struct sp_strv *m;

	switch (a->nargs) {
	case 0:
		return sp_strdup(sp_strv_at(metavars(a, dflt, 1), 0));
	case SP_ARGS_NARGS_OPTIONAL:
		return sp_fmt("[%s]", sp_strv_at(metavars(a, dflt, 1), 0));
	case SP_ARGS_NARGS_ZERO_OR_MORE:
		m = metavars(a, dflt, 1);

		if (m->len == 2)
			return sp_fmt("[%s [%s ...]]", m->items[0], m->items[1]);

		return sp_fmt("[%s ...]", sp_strv_at(m, 0));
	case SP_ARGS_NARGS_ONE_OR_MORE:
		m = metavars(a, dflt, 2);

		return sp_fmt("%s [%s ...]", sp_strv_at(m, 0), sp_strv_at(m, 1));
	case SP_ARGS_NARGS_REMAINDER:
		return sp_strdup("...");
	case NARGS_PARSER:
		return sp_fmt("%s ...", sp_strv_at(metavars(a, dflt, 1), 0));
	case NARGS_FLAG:
		return sp_strdup("");
	default:
		m = metavars(a, dflt, (size_t)a->nargs);

		return sp_join(" ", sp_strv_slice(m, 0, a->nargs));
	}
}

/**
 * @brief The placeholder of an argument that names none.
 *
 * @param f  The formatter, for its layout flags.
 * @param a  The argument.
 * @return The type's name when the layout asks for it, else the dest, in
 *         capitals for an option.
 */

static const char *default_metavar(const struct formatter *f, const struct sp_args_arg *a)
{
	if ((f->flags & SP_ARGS_FMT_METAVAR_TYPE) && a->type)
		return a->type->name;

	return is_optional(a) ? sp_upper(a->dest) : a->dest;
}

/**
 * @brief The left column of an argument's help line.
 *
 * @param f  The formatter.
 * @param a  The argument.
 * @return "name" for a positional, "-s VALUE, --long VALUE" for an option.
 */

static char *format_action_invocation(const struct formatter *f, const struct sp_args_arg *a)
{
	struct sp_strv *parts;
	char *args;
	size_t i;

	if (!is_optional(a))
		return sp_strdup(sp_strv_at(metavars(a, default_metavar(f, a), 1), 0));

	if (a->nargs == NARGS_FLAG)
		return sp_join(", ", a->option_strings);

	parts = sp_strv_new();
	args = format_args(a, default_metavar(f, a));

	for (i = 0; i < a->option_strings->len; i++)
		sp_strv_push(parts, sp_fmt("%s %s", a->option_strings->items[i], args));

	return sp_join(", ", parts);
}

/**
 * @brief Records an argument's help line and widens the argument column for it.
 *
 * @param f  The formatter.
 * @param a  The argument; one whose help is suppressed is left out.
 */

static void fmt_add_argument(struct formatter *f, struct sp_args_arg *a)
{
	size_t length = sp_cplen(format_action_invocation(f, a)), i, sub;

	if (is_suppress(a->help))
		return;

	for (i = 0; a->choice_actions && i < a->choice_actions->len; i++) {
		sub = sp_cplen(format_action_invocation(f, static_cast<const sp_args_arg*>(a->choice_actions->items[i])));

		if (sub > length)
			length = sub;
	}

	if ((int64_t)length + f->current_indent > f->action_max_length)
		f->action_max_length = (int64_t)length + f->current_indent;

	fmt_add_item(f, FMT_ACTION)->action = a;
}

/**
 * @brief Cuts a text into the chunks a line may be broken between.
 *
 * A chunk is a run of blanks, a word, a part of a hyphenated word up to its
 * hyphen, or a dash of two hyphens or more between words.
 *
 * @param text  The text.
 * @return The chunks; joined, they give the text back.
 */

static struct sp_strv *wrap_chunks(const char *text)
{
#define WS "[\\t\\n\\x0b\\x0c\\r ]"
#define NWS "[^\\t\\n\\x0b\\x0c\\r ]"
#define WP "[\\w!\"'&.,?]"
#define LT "[^\\d\\W]"
	static const char pattern[] =
		"(" WS "+"
		"|(?<=" WP ")-{2,}(?=\\w)"
		"|" NWS "+?(?:"
		"-(?:(?<=" LT "{2}-)|(?<=" LT "-" WP "-))(?=" LT "-?" LT ")"
		"|(?=" WS "|\\z)"
		"|(?<=" WP ")(?=-{2,}\\w)"
		"))";
#undef WS
#undef NWS
#undef WP
#undef LT
	struct sp_strv *chunks = sp_strv_new();
	struct rx *rx = rx_new(pattern);
	size_t pos = 0, len = strlen(text);
	PCRE2_SIZE *ov;

	while (pos <= len && (ov = rx_exec(rx, text, pos, false)) != NULL) {
		if (ov[1] == ov[0])
			break;

		if (ov[0] > pos)
			sp_strv_push(chunks, sp_strndup(text + pos, ov[0] - pos));

		sp_strv_push(chunks, sp_strndup(text + ov[0], ov[1] - ov[0]));
		pos = ov[1];
	}

	if (pos < len)
		sp_strv_push(chunks, sp_strdup(text + pos));

	rx_free(rx);

	return chunks;
}

/**
 * @brief Wraps one paragraph to a width, breaking at blanks and hyphens.
 *
 * A word longer than the width is cut. Lines carry no trailing blank.
 *
 * @param text    The paragraph, blanks already collapsed.
 * @param width   Maximum line length in characters, indent included.
 * @param indent  Starts every line.
 * @return The lines.
 */

static struct sp_strv *wrap_text(const char *text, int64_t width, const char *indent)
{
	struct sp_strv *chunks = wrap_chunks(text), *lines = sp_strv_new(), *cur;
	int64_t avail = width - (int64_t)sp_cplen(indent), cur_len, l, space_left, end;
	const char *chunk;
	char *head;
	size_t pos = 0;
	ssize_t hyphen;

	while (pos < chunks->len) {
		cur = sp_strv_new();
		cur_len = 0;

		if (lines->len && !sp_strip(chunks->items[pos])[0])
			pos++;

		while (pos < chunks->len) {
			l = (int64_t)sp_cplen(chunks->items[pos]);

			if (cur_len + l > avail)
				break;

			sp_strv_push(cur, chunks->items[pos++]);
			cur_len += l;
		}

		if (pos < chunks->len && (int64_t)sp_cplen(chunks->items[pos]) > avail) {
			chunk = chunks->items[pos];
			space_left = avail < 1 ? 1 : avail - cur_len;
			end = space_left;

			if ((int64_t)sp_cplen(chunk) > space_left) {
				head = sp_cpslice(chunk, 0, space_left);
				hyphen = sp_rfind(head, "-");

				if (hyphen > 0 && strspn(head, "-") < (size_t)hyphen) {
					head[hyphen] = '\0';
					end = (int64_t)sp_cplen(head) + 1;
				}
			}

			sp_strv_push(cur, sp_cpslice(chunk, 0, end));
			chunks->items[pos] = sp_cpslice(chunk, end, SP_END);
		}

		if (cur->len && !sp_strip(cur->items[cur->len - 1])[0])
			sp_strv_pop(cur, -1);

		if (cur->len)
			sp_strv_push(lines, sp_cat(indent, sp_join("", cur), NULL));
	}

	return lines;
}

/**
 * @brief Collapses every run of ASCII blanks into one space and trims the ends.
 *
 * @param text  The text.
 * @return The single-line text.
 */

static char *collapse_blanks(const char *text)
{
	struct sp_buf *out = sp_buf_new();
	const char *p = text;

	while (*p) {
		if (strchr(" \t\n\r\f\v", *p)) {
			p += strspn(p, " \t\n\r\f\v");
			sp_buf_addc(out, ' ');
		} else {
			sp_buf_addc(out, *p++);
		}
	}

	return sp_strip(sp_buf_str(out));
}

/**
 * @brief The lines of an argument's help.
 *
 * @param f      The formatter.
 * @param text   The help text.
 * @param width  Width of the help column.
 * @return The text's own lines when the layout keeps them, else the text
 *         rewrapped.
 */

static struct sp_strv *split_lines(const struct formatter *f, const char *text, int64_t width)
{
	if (f->flags & SP_ARGS_FMT_RAW_TEXT)
		return sp_splitlines(text, false);

	return wrap_text(collapse_blanks(text), width, "");
}

/**
 * @brief A description or an epilog, indented.
 *
 * @param f       The formatter.
 * @param text    The text.
 * @param width   Maximum line length.
 * @param indent  Starts every line.
 * @return The text with its own line breaks when the layout keeps them, else
 *         rewrapped as one paragraph.
 */

static char *fill_text(const struct formatter *f, const char *text, int64_t width,
		       const char *indent)
{
	struct sp_strv *lines;
	struct sp_buf *out;
	size_t i;

	if (!(f->flags & (SP_ARGS_FMT_RAW_DESCRIPTION | SP_ARGS_FMT_RAW_TEXT)))
		return sp_join("\n", wrap_text(collapse_blanks(text), width, indent));

	lines = sp_splitlines(text, true);
	out = sp_buf_new();

	for (i = 0; i < lines->len; i++) {
		sp_buf_add(out, indent);
		sp_buf_add(out, lines->items[i]);
	}

	return sp_strdup(sp_buf_str(out));
}

/**
 * @brief Lays out a paragraph item.
 *
 * @param f     The formatter.
 * @param text  The paragraph; a %(prog)s in it is replaced.
 * @return The paragraph followed by an empty line.
 */

static char *format_text(const struct formatter *f, const char *text)
{
	int64_t width = f->width - f->current_indent;

	if (sp_contains(text, "%(prog)"))
		text = percent_format(text, lookup_prog, (void *)f->prog);

	return sp_cat(fill_text(f, text, width > 11 ? width : 11, spaces(f->current_indent)),
		      "\n\n", NULL);
}

/**
 * @brief The names an argument's help may reference: its own properties.
 *
 * @param ctx    The argument, struct sp_args_arg.
 * @param name   The referenced name.
 * @param found  Set to false for an unknown name or a suppressed value.
 * @return The property as a value.
 */

static sp_val *lookup_action(void *ctx, const char *name, bool *found)
{
	const struct sp_args_arg *a = static_cast<const sp_args_arg*>(ctx);
	struct sp_strv *choices;

	if (!strcmp(name, "prog"))
		return spv_str(a->parser->prog);

	if (!strcmp(name, "default")) {
		*found = !is_suppress_val(a->dflt);

		return a->dflt;
	}

	if (!strcmp(name, "dest")) {
		*found = !is_suppress(a->dest);

		return spv_str(a->dest);
	}

	if (!strcmp(name, "metavar"))
		return spv_str(a->metavar);

	if (!strcmp(name, "help"))
		return spv_str(a->help);

	if (!strcmp(name, "const"))
		return a->const_;

	if (!strcmp(name, "required"))
		return spv_bool(a->required);

	if (!strcmp(name, "type"))
		return a->type ? spv_str(a->type->name) : NULL;

	if (!strcmp(name, "option_strings"))
		return spv_from_strv(a->option_strings);

	if (!strcmp(name, "choices")) {
		choices = choice_strs(a);

		return choices ? spv_str(sp_join(", ", choices)) : NULL;
	}

	if (!strcmp(name, "nargs")) {
		switch (a->nargs) {
		case 0:
			return NULL;
		case SP_ARGS_NARGS_OPTIONAL:
			return spv_str("?");
		case SP_ARGS_NARGS_ZERO_OR_MORE:
			return spv_str("*");
		case SP_ARGS_NARGS_ONE_OR_MORE:
			return spv_str("+");
		case SP_ARGS_NARGS_REMAINDER:
			return spv_str("...");
		case NARGS_PARSER:
			return spv_str("A...");
		case NARGS_FLAG:
			return spv_int(0);
		default:
			return spv_int(a->nargs);
		}
	}

	*found = false;

	return NULL;
}

/**
 * @brief An argument's help with its references expanded.
 *
 * @param f  The formatter.
 * @param a  The argument.
 * @return The help, followed by " (default: ...)" when the layout adds it and
 *         the argument can take its default.
 */

static char *expand_help(const struct formatter *f, struct sp_args_arg *a)
{
	const char *help = a->help;

	if (f->flags & SP_ARGS_FMT_DEFAULTS) {
		help = sp_or(help, "");

		if (!sp_contains(help, "%(default)") && !is_suppress_val(a->dflt) &&
		    (is_optional(a) || a->nargs == SP_ARGS_NARGS_OPTIONAL ||
		     a->nargs == SP_ARGS_NARGS_ZERO_OR_MORE))
			help = sp_cat(help, " (default: %(default)s)", NULL);
	}

	return percent_format(help, lookup_action, a);
}

/**
 * @brief Lays out one argument: its column, its help, its subcommands.
 *
 * The help starts on the argument's line when the argument fits its column,
 * on the next line otherwise.
 *
 * @param f  The formatter.
 * @param a  The argument.
 * @return The lines, each ended by a newline.
 */

static char *format_action(struct formatter *f, struct sp_args_arg *a)
{
	int64_t help_position = f->action_max_length + 2 < f->max_help_position ?
		f->action_max_length + 2 : f->max_help_position;
	int64_t help_width = f->width - help_position > 11 ? f->width - help_position : 11;
	int64_t action_width = help_position - f->current_indent - 2, indent_first = 0;
	char *header = format_action_invocation(f, a), *help_text;
	struct sp_buf *out = sp_buf_new();
	struct sp_strv *lines;
	bool newline = true;
	size_t i;

	sp_buf_add(out, spaces(f->current_indent));
	sp_buf_add(out, header);

	if (sp_empty(a->help)) {
		sp_buf_addc(out, '\n');
	} else if ((int64_t)sp_cplen(header) <= action_width) {
		sp_buf_add(out, spaces(action_width - (int64_t)sp_cplen(header) + 2));
		newline = false;
	} else {
		sp_buf_addc(out, '\n');
		indent_first = help_position;
	}

	if (a->help && sp_strip(a->help)[0]) {
		help_text = expand_help(f, a);

		if (help_text[0]) {
			lines = split_lines(f, help_text, help_width);

			for (i = 0; i < lines->len; i++)
				sp_buf_addf(out, "%s%s\n", spaces(i ? help_position : indent_first),
					    lines->items[i]);
		}
	} else if (!newline) {
		sp_buf_addc(out, '\n');
	}

	if (a->choice_actions) {
		f->current_indent += f->indent_increment;

		for (i = 0; i < a->choice_actions->len; i++)
			sp_buf_add(out, format_action(f, static_cast<sp_args_arg*>(a->choice_actions->items[i])));

		f->current_indent -= f->indent_increment;
	}

	return sp_strdup(sp_buf_str(out));
}

/**
 * @brief The arguments of a usage line, brackets and group marks included.
 *
 * @param f        The formatter.
 * @param actions  The arguments, struct sp_args_arg.
 * @param groups   The mutually exclusive groups, struct sp_args_group.
 * @return For instance "[-h] [--a | --b] FILE".
 */

static char *format_actions_usage(const struct formatter *f, const struct sp_vec *actions,
				  const struct sp_vec *groups)
{
	size_t n = actions->len, i, j, start, end, exposed;
	const char **inserts = SP_NEW_N(const char *, n + 2);
	const char **parts = SP_NEW_N(const char *, n + 1);
	struct sp_vec *grouped = sp_vec_new();
	struct sp_strv *words = sp_strv_new();
	const struct sp_args_group *g;
	const struct sp_args_arg *a;
	struct sp_buf *out;
	const char *text;
	ssize_t first;
	char *part;
	bool same;

	for (i = 0; i < groups->len; i++) {
		g = static_cast<const sp_args_group*>(groups->items[i]);

		if (!g->actions->len)
			continue;

		first = sp_vec_index(actions, g->actions->items[0]);

		if (first < 0)
			continue;

		start = (size_t)first;
		end = start + g->actions->len;
		same = end <= n;

		for (j = 0; same && j < g->actions->len; j++)
			same = actions->items[start + j] == g->actions->items[j];

		if (!same)
			continue;

		exposed = 0;

		for (j = 0; j < g->actions->len; j++) {
			a = static_cast<const sp_args_arg*>(g->actions->items[j]);
			sp_vec_push(grouped, (void *)a);

			if (!is_suppress(a->help))
				exposed++;
		}

		if (!exposed)
			continue;

		if (!g->required) {
			inserts[start] = inserts[start] ? sp_cat(inserts[start], " [", NULL) : "[";
			inserts[end] = inserts[end] ? sp_cat(inserts[end], "]", NULL) : "]";
		} else if (exposed > 1) {
			inserts[start] = inserts[start] ? sp_cat(inserts[start], " (", NULL) : "(";
			inserts[end] = inserts[end] ? sp_cat(inserts[end], ")", NULL) : ")";
		}

		for (j = start + 1; j < end; j++)
			inserts[j] = "|";
	}

	for (i = 0; i < n; i++) {
		a = static_cast<const sp_args_arg*>(actions->items[i]);

		if (is_suppress(a->help)) {
			if (sp_streq(inserts[i], "|"))
				inserts[i] = NULL;
			else if (sp_streq(inserts[i + 1], "|"))
				inserts[i + 1] = NULL;

			continue;
		}

		if (!is_optional(a)) {
			part = format_args(a, default_metavar(f, a));

			if (sp_vec_index(grouped, a) >= 0 && part[0] == '[' &&
			    part[strlen(part) - 1] == ']')
				part = sp_slice(part, 1, -1);
		} else {
			if (a->nargs != NARGS_FLAG)
				part = sp_fmt("%s %s", a->option_strings->items[0],
					      format_args(a, default_metavar(f, a)));
			else if (a->action == SP_ARGS_BOOLEAN_OPTIONAL)
				part = sp_join(" | ", a->option_strings);
			else
				part = sp_strdup(a->option_strings->items[0]);

			if (!a->required && sp_vec_index(grouped, a) < 0)
				part = sp_fmt("[%s]", part);
		}

		parts[i] = part;
	}

	for (i = 0; i <= n; i++) {
		if (inserts[i])
			sp_strv_push(words, inserts[i]);

		if (i < n && parts[i])
			sp_strv_push(words, parts[i]);
	}

	/* No blank inside a bracket, and no bracket around nothing. */

	text = sp_join(" ", words);
	out = sp_buf_new();

	for (i = 0; text[i]; i++) {
		sp_buf_addc(out, text[i]);

		if (strchr("[(", text[i]) && text[i + 1] == ' ')
			i++;
	}

	text = sp_strdup(sp_buf_str(out));
	out = sp_buf_new();

	for (i = 0; text[i]; i++) {
		if (text[i] == ' ' && text[i + 1] && strchr("])", text[i + 1]))
			i++;

		sp_buf_addc(out, text[i]);
	}

	text = sp_strdup(sp_buf_str(out));
	out = sp_buf_new();

	for (i = 0; text[i]; i++) {
		if (strchr("[(", text[i])) {
			j = i + 1 + strspn(text + i + 1, " ");

			if (text[j] && strchr("])", text[j])) {
				i = j;
				continue;
			}
		}

		sp_buf_addc(out, text[i]);
	}

	return sp_strip(sp_buf_str(out));
}

/**
 * @brief The parts of a usage text a line may be broken between.
 *
 * @param usage  The arguments of a usage line.
 * @return Its words, a bracketed or parenthesised run counting as one.
 */

static struct sp_strv *usage_parts(const char *usage)
{
	struct rx *rx = rx_new("\\(.*?\\)+(?=\\s|$)|\\[.*?\\]+(?=\\s|$)|\\S+");
	struct sp_strv *parts = sp_strv_new();
	size_t pos = 0, len = strlen(usage);
	PCRE2_SIZE *ov;

	while (pos <= len && (ov = rx_exec(rx, usage, pos, false)) != NULL) {
		sp_strv_push(parts, sp_strndup(usage + ov[0], ov[1] - ov[0]));
		pos = ov[1] > ov[0] ? ov[1] : ov[1] + 1;
	}

	rx_free(rx);

	return parts;
}

/**
 * @brief Packs usage parts into lines no longer than the text width.
 *
 * @param parts       The parts.
 * @param indent      Starts every line.
 * @param prefix      What precedes the first line, which then loses its
 *                    indent; NULL when the lines stand alone.
 * @param text_width  Maximum line length.
 * @return The lines.
 */

static struct sp_strv *usage_lines(const struct sp_strv *parts, const char *indent,
				   const char *prefix, int64_t text_width)
{
	struct sp_strv *lines = sp_strv_new(), *line = sp_strv_new();
	int64_t indent_length = (int64_t)sp_cplen(indent);
	int64_t line_len = prefix ? (int64_t)sp_cplen(prefix) - 1 : indent_length - 1;
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (line_len + 1 + (int64_t)sp_cplen(parts->items[i]) > text_width && line->len) {
			sp_strv_push(lines, sp_cat(indent, sp_join(" ", line), NULL));
			line = sp_strv_new();
			line_len = indent_length - 1;
		}

		sp_strv_push(line, parts->items[i]);
		line_len += (int64_t)sp_cplen(parts->items[i]) + 1;
	}

	if (line->len)
		sp_strv_push(lines, sp_cat(indent, sp_join(" ", line), NULL));

	if (prefix && lines->len)
		lines->items[0] = sp_cpslice(lines->items[0], indent_length, SP_END);

	return lines;
}

/**
 * @brief Lays out the usage item.
 *
 * A usage longer than the line is wrapped: options first, positionals on
 * their own lines, all aligned after the program name when it is short.
 *
 * @param f        The formatter.
 * @param usage    The parser's own usage text; NULL to generate it.
 * @param actions  The arguments.
 * @param groups   The mutually exclusive groups.
 * @param prefix   What precedes it; NULL for "usage: ".
 * @return The usage followed by an empty line.
 */

static char *format_usage(const struct formatter *f, const char *usage,
			  const struct sp_vec *actions, const struct sp_vec *groups,
			  const char *prefix)
{
	struct sp_vec *optionals, *positionals, *all;
	struct sp_strv *opt_parts, *pos_parts, *lines, *parts;
	int64_t text_width, lead;
	char *action_usage, *indent;
	const char *prog = f->prog;
	size_t i;

	if (!prefix)
		prefix = "usage: ";

	if (usage)
		return sp_fmt("%s%s\n\n", prefix, percent_format(usage, lookup_prog, (void *)prog));

	if (!actions->len)
		return sp_fmt("%s%s\n\n", prefix, prog);

	optionals = sp_vec_new();
	positionals = sp_vec_new();

	for (i = 0; i < actions->len; i++)
		sp_vec_push(is_optional(static_cast<const sp_args_arg*>(actions->items[i])) ? optionals : positionals,
			    actions->items[i]);

	all = sp_vec_copy(optionals);
	sp_vec_extend(all, positionals);
	action_usage = format_actions_usage(f, all, groups);
	usage = prog[0] && action_usage[0] ? sp_cat(prog, " ", action_usage, NULL) :
		sp_cat(prog, action_usage, NULL);
	text_width = f->width - f->current_indent;
	lead = (int64_t)(sp_cplen(prefix) + sp_cplen(prog));

	if ((int64_t)(sp_cplen(prefix) + sp_cplen(usage)) <= text_width)
		return sp_fmt("%s%s\n\n", prefix, usage);

	opt_parts = usage_parts(format_actions_usage(f, optionals, groups));
	pos_parts = usage_parts(format_actions_usage(f, positionals, groups));

	if ((double)lead <= 0.75 * (double)text_width) {
		indent = spaces(lead + 1);
		parts = sp_strv_of(prog, NULL);

		if (opt_parts->len) {
			sp_strv_extend(parts, opt_parts);
			lines = usage_lines(parts, indent, prefix, text_width);
			sp_strv_extend(lines, usage_lines(pos_parts, indent, NULL, text_width));
		} else if (pos_parts->len) {
			sp_strv_extend(parts, pos_parts);
			lines = usage_lines(parts, indent, prefix, text_width);
		} else {
			lines = parts;
		}
	} else {
		indent = spaces((int64_t)sp_cplen(prefix));
		parts = sp_strv_copy(opt_parts);
		sp_strv_extend(parts, pos_parts);
		lines = usage_lines(parts, indent, NULL, text_width);

		if (lines->len > 1) {
			lines = usage_lines(opt_parts, indent, NULL, text_width);
			sp_strv_extend(lines, usage_lines(pos_parts, indent, NULL, text_width));
		}

		sp_strv_insert(lines, 0, prog);
	}

	return sp_fmt("%s%s\n\n", prefix, sp_join("\n", lines));
}

/**
 * @brief Lays out a section: its heading over its indented items.
 *
 * @param f        The formatter.
 * @param section  The section.
 * @return The text between two empty lines; "" for a section without content.
 */

static char *format_section(struct formatter *f, const struct fmt_section *section)
{
	struct sp_buf *body = sp_buf_new();
	const struct fmt_item *item;
	char *heading = (char*)"";
	size_t i;

	if (section->parent)
		f->current_indent += f->indent_increment;

	for (i = 0; i < section->items->len; i++) {
		item = static_cast<const fmt_item*>(section->items->items[i]);

		switch (item->kind) {
		case FMT_SECTION:
			sp_buf_add(body, format_section(f, item->section));
			break;
		case FMT_TEXT:
			sp_buf_add(body, format_text(f, item->text));
			break;
		case FMT_USAGE:
			sp_buf_add(body, format_usage(f, item->text, item->actions, item->groups,
						      item->prefix));
			break;
		case FMT_ACTION:
			sp_buf_add(body, format_action(f, item->action));
			break;
		}
	}

	if (section->parent)
		f->current_indent -= f->indent_increment;

	if (!body->len)
		return (char*)"";

	if (section->heading && !is_suppress(section->heading))
		heading = sp_fmt("%s%s:\n", spaces(f->current_indent), section->heading);

	return sp_cat("\n", heading, sp_buf_str(body), "\n", NULL);
}

/**
 * @brief Lays out everything added to the formatter.
 *
 * @param f  The formatter.
 * @return The text, without empty lines at its ends nor two in a row, ended
 *         by one newline; "" when there is nothing.
 */

static char *fmt_format_help(struct formatter *f)
{
	const char *help = format_section(f, f->root);
	struct sp_buf *out = sp_buf_new();
	size_t run = 0;

	if (!help[0])
		return (char*)"";

	for (; *help; help++) {
		run = *help == '\n' ? run + 1 : 0;

		if (run <= 2)
			sp_buf_addc(out, *help);
	}

	return sp_cat(sp_strip_chars(sp_buf_str(out), "\n"), "\n", NULL);
}

/*
 * Declaration.
 */

/**
 * @brief Creates a group and its list of arguments.
 *
 * @param p            The parser it belongs to.
 * @param title        Heading of a help section; NULL otherwise.
 * @param description  Text of the section; may be NULL.
 * @return The group, not yet listed in the parser.
 */

static struct sp_args_group *group_new(struct sp_args *p, const char *title,
				       const char *description)
{
	struct sp_args_group *g = SP_NEW(struct sp_args_group);

	g->parser = p;
	g->title = title;
	g->description = description;
	g->actions = sp_vec_new();

	return g;
}

/**
 * @brief Whether a string reads as a negative number: -1, -0.5, -.5.
 *
 * @param s  The string.
 * @return true when it does.
 */

static bool is_negative_number(const char *s)
{
	struct rx *rx = rx_new("^-\\d+$|^-\\d*\\.\\d+$");
	bool match = rx_exec(rx, s, 0, false) != NULL;

	rx_free(rx);

	return match;
}

/**
 * @brief Lists an argument in its parser and in a help section.
 *
 * @param p  The parser.
 * @param g  The section the argument's help goes to.
 * @param a  The argument.
 * @return The argument; NULL with a pending ArgumentError when one of its
 *         option strings is already taken.
 */

static struct sp_args_arg *register_action(struct sp_args *p, struct sp_args_group *g,
					   struct sp_args_arg *a)
{
	struct sp_strv *conflicts = sp_strv_new();
	const char *name;
	size_t i;

	for (i = 0; i < a->option_strings->len; i++) {
		if (sp_map_has(p->option_actions, a->option_strings->items[i]))
			sp_strv_push(conflicts, a->option_strings->items[i]);
	}

	if (conflicts->len) {
		name = action_name(a);

		return static_cast<sp_args_arg*>(build_error(p, &ArgumentError, "argument %s: conflicting option string%s: %s",
				   name, conflicts->len > 1 ? "s" : "", sp_join(", ", conflicts)));
	}

	sp_vec_push(p->actions, a);

	for (i = 0; i < a->option_strings->len; i++) {
		sp_map_set(p->option_actions, a->option_strings->items[i], a);

		if (is_negative_number(a->option_strings->items[i]))
			p->has_negative_number_optionals = true;
	}

	sp_vec_push(g->actions, a);

	return a;
}

/**
 * @brief Builds an argument from its names and properties, without listing it.
 *
 * @param p      The parser, for its defaults.
 * @param names  Positional name or option strings.
 * @param opts   The properties; may be NULL.
 * @return The argument; NULL with a pending error when the declaration is wrong.
 */

static struct sp_args_arg *make_action(struct sp_args *p, const char *names,
				       const struct sp_args_opt *opts)
{
	static const struct sp_args_opt none = {};
	struct sp_args_arg *a = SP_NEW(struct sp_args_arg);
	struct sp_strv *words = sp_split(names, NULL), *doubled;
	bool has_dflt, takes_values;
	const char *dest = NULL;
	size_t i, want;

	if (!opts)
		opts = &none;

	has_dflt = opts->dflt || opts->dflt_set;
	a->parser = p;
	a->action = opts->action;
	a->option_strings = sp_strv_new();
	a->nargs = opts->nargs;
	a->const_ = opts->const_;
	a->dflt = opts->dflt;
	a->type = opts->type;
	a->choices = opts->choices;
	a->help = opts->help;
	a->metavar = opts->metavar;
	a->metavar_tuple = opts->metavar_tuple;
	a->version = opts->version;

	if (!words->len || (words->len == 1 && words->items[0][0] != '-')) {
		if (words->len && opts->dest)
			return static_cast<sp_args_arg*>(build_error(p, &ValueError,
					   "dest supplied twice for positional argument"));

		if (opts->required)
			return static_cast<sp_args_arg*>(build_error(p, &TypeError,
					   "'required' is an invalid argument for positionals"));

		if (!words->len && !opts->dest)
			return static_cast<sp_args_arg*>(build_error(p, &ValueError, "an argument needs a name or a dest"));

		a->dest = words->len ? words->items[0] : opts->dest;
		a->required = (a->nargs != SP_ARGS_NARGS_OPTIONAL &&
			       a->nargs != SP_ARGS_NARGS_ZERO_OR_MORE) ||
			      (a->nargs == SP_ARGS_NARGS_ZERO_OR_MORE && !has_dflt);
	} else {
		for (i = 0; i < words->len; i++) {
			if (words->items[i][0] != '-')
				return static_cast<sp_args_arg*>(build_error(p, &ValueError,
						   "invalid option string %s: must start with a character '-'",
						   sp_repr(words->items[i])));

			sp_strv_push(a->option_strings, words->items[i]);

			if (!dest && words->items[i][1] == '-')
				dest = words->items[i];
		}

		if (opts->dest) {
			a->dest = opts->dest;
		} else {
			dest = sp_lstrip_chars(dest ? dest : words->items[0], "-");

			if (!dest[0])
				return static_cast<sp_args_arg*>(build_error(p, &ValueError,
						   "dest= is required for options like %s",
						   sp_repr(words->items[words->len - 1])));

			a->dest = sp_replace(dest, "-", "_");
		}

		a->required = opts->required;
	}

	if (!has_dflt && spv_has(p->defaults, a->dest)) {
		a->dflt = spv_get(p->defaults, a->dest);
		has_dflt = true;
	}

	takes_values = a->action == SP_ARGS_STORE || a->action == SP_ARGS_APPEND ||
		       a->action == SP_ARGS_EXTEND;

	if (takes_values) {
		if (a->nargs < SP_ARGS_NARGS_REMAINDER)
			return static_cast<sp_args_arg*>(build_error(p, &ValueError, "invalid nargs value"));

		if (a->const_ && a->nargs != SP_ARGS_NARGS_OPTIONAL)
			return static_cast<sp_args_arg*>(build_error(p, &ValueError, "nargs must be '?' to supply const"));
	} else {
		a->nargs = NARGS_FLAG;
	}

	switch (a->action) {
	case SP_ARGS_STORE_TRUE:
	case SP_ARGS_STORE_FALSE:
		a->const_ = spv_bool(a->action == SP_ARGS_STORE_TRUE);

		if (!has_dflt)
			a->dflt = spv_bool(a->action == SP_ARGS_STORE_FALSE);

		break;
	case SP_ARGS_HELP:
	case SP_ARGS_VERSION:
		if (!opts->dest)
			a->dest = SP_ARGS_SUPPRESS;

		if (!has_dflt)
			a->dflt = spv_str(SP_ARGS_SUPPRESS);

		if (a->action == SP_ARGS_VERSION && !a->help)
			a->help = "show program's version number and exit";

		break;
	case SP_ARGS_BOOLEAN_OPTIONAL:
		doubled = sp_strv_new();

		for (i = 0; i < a->option_strings->len; i++) {
			sp_strv_push(doubled, a->option_strings->items[i]);

			if (sp_startswith(a->option_strings->items[i], "--"))
				sp_strv_push(doubled,
					     sp_cat("--no-", a->option_strings->items[i] + 2, NULL));
		}

		a->option_strings = doubled;
		break;
	default:
		break;
	}

	if (a->metavar_tuple && takes_values) {
		switch (a->nargs) {
		case 0:
		case SP_ARGS_NARGS_OPTIONAL:
			want = 1;
			break;
		case SP_ARGS_NARGS_ZERO_OR_MORE:
			want = a->metavar_tuple->len == 2 ? 2 : 1;
			break;
		case SP_ARGS_NARGS_ONE_OR_MORE:
			want = 2;
			break;
		case SP_ARGS_NARGS_REMAINDER:
			want = a->metavar_tuple->len;
			break;
		default:
			want = (size_t)a->nargs;
			break;
		}

		if (a->metavar_tuple->len != want)
			return static_cast<sp_args_arg*>(build_error(p, &ValueError,
					   "length of metavar tuple does not match nargs"));
	}

	return a;
}

/**
 * @brief Creates a parser, with its -h/--help option unless opts says not to.
 *
 * @param opts  Program name, texts and behaviour; NULL for the defaults.
 * @return The parser.
 */

struct sp_args *sp_args_new(const struct sp_args_parser_opt *opts)
{
	static const struct sp_args_parser_opt none = {};
	struct sp_args *p = SP_NEW(struct sp_args);

	if (!opts)
		opts = &none;

	p->prog = opts->prog ? opts->prog : sp_strdup(program_invocation_short_name);
	p->usage = opts->usage;
	p->description = opts->description;
	p->epilog = opts->epilog;
	p->formatter = opts->formatter;
	p->allow_abbrev = !opts->no_abbrev;
	p->exit_on_error = !opts->no_exit;
	p->actions = sp_vec_new();
	p->option_actions = sp_map_new();
	p->groups = sp_vec_new();
	p->mutex_groups = sp_vec_new();
	p->defaults = spv_dict();
	p->positionals = sp_args_add_group(p, "positional arguments", NULL);
	p->optionals = sp_args_add_group(p, "options", NULL);

	if (!opts->no_help)
		sp_args_add(p, "-h --help", SP_TEMP(struct sp_args_opt, {
			.action = SP_ARGS_HELP, .help = "show this help message and exit" }));

	return p;
}

/**
 * @brief Declares an argument.
 *
 * names holds one positional name ("plan"), or the option strings separated
 * by spaces ("-o --output"). An option's dest is its first long name without
 * the dashes and with '-' turned into '_'. An empty names with opts->dest
 * declares a positional under that dest.
 *
 * @param parser  The parser.
 * @param names   Positional name or option strings.
 * @param opts    The argument's properties; NULL for a plain stored string.
 * @return The argument; NULL with a pending error when the declaration is wrong.
 * @exception ValueError a malformed declaration.
 * @exception TypeError a positional declared required.
 * @exception ArgumentError an option string that is already declared.
 */

struct sp_args_arg *sp_args_add(struct sp_args *parser, const char *names,
				const struct sp_args_opt *opts)
{
	struct sp_args_arg *a = make_action(parser, names, opts);

	if (!a)
		return NULL;

	return register_action(parser, is_optional(a) ? parser->optionals : parser->positionals, a);
}

/**
 * @brief Creates a titled section of the help; arguments are added to it with
 *        sp_args_group_add().
 *
 * @param parser       The parser.
 * @param title        Heading of the section; may be NULL.
 * @param description  Text under the heading; may be NULL.
 * @return The group.
 */

struct sp_args_group *sp_args_add_group(struct sp_args *parser, const char *title,
					const char *description)
{
	struct sp_args_group *g = group_new(parser, title, description);

	sp_vec_push(parser->groups, g);

	return g;
}

/**
 * @brief Creates a group of options of which at most one may be given.
 *
 * @param parser    The parser.
 * @param required  Exactly one of them must be given.
 * @return The group.
 */

struct sp_args_group *sp_args_add_mutex(struct sp_args *parser, bool required)
{
	struct sp_args_group *g = group_new(parser, NULL, NULL);

	g->mutex = true;
	g->required = required;
	sp_vec_push(parser->mutex_groups, g);

	return g;
}

/**
 * @brief Creates a mutually exclusive group whose options are listed in a
 *        titled group's section.
 *
 * @param group     A group made by sp_args_add_group().
 * @param required  Exactly one of them must be given.
 * @return The mutually exclusive group.
 */

struct sp_args_group *sp_args_group_add_mutex(struct sp_args_group *group, bool required)
{
	struct sp_args_group *g = sp_args_add_mutex(group->parser, required);

	g->container = group->mutex ? group->container : group;

	return g;
}

/**
 * @brief Declares an argument in a group; as sp_args_add().
 *
 * @param group  The group.
 * @param names  Positional name or option strings.
 * @param opts   The argument's properties; NULL for a plain stored string.
 * @return The argument; NULL with a pending error when the declaration is wrong.
 * @exception ValueError a malformed declaration, or a required argument in a
 *            mutually exclusive group.
 * @exception ArgumentError an option string that is already declared.
 */

struct sp_args_arg *sp_args_group_add(struct sp_args_group *group, const char *names,
				      const struct sp_args_opt *opts)
{
	struct sp_args *p = group->parser;
	struct sp_args_arg *a = make_action(p, names, opts);
	struct sp_args_group *section = group;

	if (!a)
		return NULL;

	if (group->mutex) {
		if (a->required)
			return static_cast<sp_args_arg*>(build_error(p, &ValueError,
					   "mutually exclusive arguments must be optional"));

		section = group->container;

		if (!section)
			section = is_optional(a) ? p->optionals : p->positionals;
	}

	if (!register_action(p, section, a))
		return NULL;

	if (group->mutex)
		sp_vec_push(group->actions, a);

	return a;
}

/**
 * @brief The positionals of a parser.
 *
 * @param p  The parser.
 * @return Its arguments without option strings, in declaration order.
 */

static struct sp_vec *positional_actions(const struct sp_args *p)
{
	struct sp_vec *out = sp_vec_new();
	size_t i;

	for (i = 0; i < p->actions->len; i++) {
		if (!is_optional(static_cast<const sp_args_arg*>(p->actions->items[i])))
			sp_vec_push(out, p->actions->items[i]);
	}

	return out;
}

/**
 * @brief Declares the subcommand argument; a parser has at most one.
 *
 * @param parser  The parser.
 * @param opts    Its properties; NULL for the defaults.
 * @return The subcommand argument, for sp_args_add_parser(); NULL with a
 *         pending SystemExit when the parser already has one.
 */

struct sp_args_arg *sp_args_add_subparsers(struct sp_args *parser,
					   const struct sp_args_sub_opt *opts)
{
	static const struct sp_args_sub_opt none = {};
	struct sp_args_arg *a;
	struct formatter *f;

	if (!opts)
		opts = &none;

	if (parser->subparsers)
		return static_cast<sp_args_arg*>(sp_args_error(parser, "cannot have multiple subparser arguments"));

	if (opts->title || opts->description)
		parser->subparsers = sp_args_add_group(parser, sp_or(opts->title, "subcommands"),
						       opts->description);
	else
		parser->subparsers = parser->positionals;

	a = SP_NEW(struct sp_args_arg);
	a->parser = parser;
	a->action = SP_ARGS_PARSERS;
	a->option_strings = sp_strv_new();
	a->dest = opts->dest ? opts->dest : SP_ARGS_SUPPRESS;
	a->nargs = NARGS_PARSER;
	a->required = opts->required;
	a->help = opts->help;
	a->metavar = opts->metavar;
	a->parsers = sp_map_new();
	a->choice_actions = sp_vec_new();

	if (opts->prog) {
		a->prog_prefix = opts->prog;
	} else {
		/* The parent's usage without its options: the program name and its positionals. */

		f = fmt_new(parser);
		fmt_add_usage(f, parser->usage, positional_actions(parser), parser->mutex_groups, "");
		a->prog_prefix = sp_strip(fmt_format_help(f));
	}

	return register_action(parser, parser->subparsers, a);
}

/**
 * @brief Declares one subcommand and returns the parser of its arguments.
 *
 * Its program name is the parent's followed by the name, unless opts gives
 * one. What it parses lands in the parent's namespace.
 *
 * @param sub   The subcommand argument.
 * @param name  The subcommand's name.
 * @param opts  The subcommand parser's properties; NULL for the defaults.
 * @return The subcommand's parser; NULL with a pending error on a duplicate.
 * @exception ArgumentError a name or an alias that is already declared.
 */

struct sp_args *sp_args_add_parser(struct sp_args_arg *sub, const char *name,
				   const struct sp_args_parser_opt *opts)
{
	static const struct sp_args_parser_opt none = {};
	struct sp_args_parser_opt sub_opts;
	struct sp_args_arg *choice;
	struct sp_args *p;
	size_t i;

	if (!opts)
		opts = &none;

	if (sp_map_has(sub->parsers, name))
		return static_cast<sp_args*>(build_error(sub->parser, &ArgumentError, "argument %s: conflicting subparser: %s",
				   action_name(sub), name));

	for (i = 0; opts->aliases && i < opts->aliases->len; i++) {
		if (sp_map_has(sub->parsers, opts->aliases->items[i]))
			return static_cast<sp_args*>(build_error(sub->parser, &ArgumentError,
					   "argument %s: conflicting subparser alias: %s",
					   action_name(sub), opts->aliases->items[i]));
	}

	if (opts->help) {
		choice = SP_NEW(struct sp_args_arg);
		choice->parser = sub->parser;
		choice->option_strings = sp_strv_new();
		choice->dest = name;
		choice->help = opts->help;
		choice->metavar = name;

		if (opts->aliases && opts->aliases->len)
			choice->metavar = sp_fmt("%s (%s)", name, sp_join(", ", opts->aliases));

		sp_vec_push(sub->choice_actions, choice);
	}

	sub_opts = *opts;

	if (!sub_opts.prog)
		sub_opts.prog = sp_fmt("%s %s", sub->prog_prefix, name);

	p = sp_args_new(&sub_opts);
	sp_map_set(sub->parsers, name, p);

	for (i = 0; opts->aliases && i < opts->aliases->len; i++)
		sp_map_set(sub->parsers, opts->aliases->items[i], p);

	return p;
}

/**
 * @brief Gives a namespace key a default, attached to this parser.
 *
 * The key need not be an argument's dest: a subcommand's parser uses this to
 * record which function handles it (spv_ptr()). An argument already declared
 * under that dest takes the value as its default.
 *
 * @param parser  The parser.
 * @param dest    The namespace key.
 * @param value   Its default value.
 */

void sp_args_set_default(struct sp_args *parser, const char *dest, sp_val *value)
{
	struct sp_args_arg *a;
	size_t i;

	spv_set(parser->defaults, dest, value);

	for (i = 0; i < parser->actions->len; i++) {
		a = static_cast<sp_args_arg*>(parser->actions->items[i]);

		if (sp_streq(a->dest, dest))
			a->dflt = value;
	}
}

/*
 * Usage, help and exits.
 */

/**
 * @brief The usage text: "usage: prog [-h] ...", wrapped to the terminal.
 *
 * @param parser  The parser.
 * @return The text, ended by a newline.
 */

char *sp_args_format_usage(struct sp_args *parser)
{
	struct formatter *f = fmt_new(parser);

	fmt_add_usage(f, parser->usage, parser->actions, parser->mutex_groups, NULL);

	return fmt_format_help(f);
}

/**
 * @brief The full help: usage, description, arguments by section, epilog.
 *
 * @param parser  The parser.
 * @return The text, ended by a newline.
 */

char *sp_args_format_help(struct sp_args *parser)
{
	struct formatter *f = fmt_new(parser);
	const struct sp_args_group *g;
	size_t i, j;

	fmt_add_usage(f, parser->usage, parser->actions, parser->mutex_groups, NULL);
	fmt_add_text(f, parser->description);

	for (i = 0; i < parser->groups->len; i++) {
		g = static_cast<const sp_args_group*>(parser->groups->items[i]);
		fmt_start_section(f, g->title);
		fmt_add_text(f, g->description);

		for (j = 0; j < g->actions->len; j++)
			fmt_add_argument(f, static_cast<sp_args_arg*>(g->actions->items[j]));

		fmt_end_section(f);
	}

	fmt_add_text(f, parser->epilog);

	return fmt_format_help(f);
}

/**
 * @brief Writes a message and flushes it, so stdout and stderr stay in order.
 *
 * @param message  The text; nothing is written for NULL or "".
 * @param file     Where to.
 */

static void print_message(const char *message, FILE *file)
{
	if (sp_empty(message))
		return;

	fputs(message, file);
	fflush(file);
}

/**
 * @brief Writes the usage text.
 *
 * @param parser  The parser.
 * @param file    Where to; NULL for stdout.
 */

void sp_args_print_usage(struct sp_args *parser, FILE *file)
{
	print_message(sp_args_format_usage(parser), file ? file : stdout);
}

/**
 * @brief Writes the full help.
 *
 * @param parser  The parser.
 * @param file    Where to; NULL for stdout.
 */

void sp_args_print_help(struct sp_args *parser, FILE *file)
{
	print_message(sp_args_format_help(parser), file ? file : stdout);
}

/**
 * @brief The program name the parser prints.
 *
 * @param parser  The parser.
 * @return The name.
 */

const char *sp_args_prog(const struct sp_args *parser)
{
	return parser->prog;
}

/**
 * @brief Ends the program from argument handling.
 *
 * @param parser   The parser.
 * @param status   The exit status.
 * @param message  Printed on stderr first; may be NULL.
 * @return NULL, always, with a pending SystemExit carrying the status.
 */

void *sp_args_exit(struct sp_args *parser, int status, const char *message)
{
	print_message(message, stderr);

	return sp_raise_with(&SystemExit, spv_int(status), "%s", "");
}

/**
 * @brief Reports a command-line mistake found after parsing.
 *
 * Prints the usage and "prog: error: message" on stderr.
 *
 * @param parser  The parser.
 * @param fmt     The message, printf style.
 * @return NULL, always, with a pending SystemExit carrying status 2.
 */

void *sp_args_error(struct sp_args *parser, const char *fmt, ...)
{
	char *msg;
	va_list ap;

	va_start(ap, fmt);
	msg = sp_vfmt(fmt, ap);
	va_end(ap);

	sp_err_clear();
	sp_args_print_usage(parser, stderr);

	return sp_args_exit(parser, 2, sp_fmt("%s: error: %s\n", parser->prog, msg));
}

/**
 * @brief The exit status a main() returns when parsing gave NULL.
 *
 * @return The status carried by the pending SystemExit, which is cleared (0
 *         when it carries none); 1, with the error left pending, for any other
 *         error.
 */

int sp_args_exit_code(void)
{
	const sp_val *payload;
	const char *msg;
	int code;

	if (!sp_err_is(&SystemExit))
		return 1;

	payload = sp_err_payload();
	msg = sp_err_msg();

	if (spv_is_int(payload) || spv_is_bool(payload)) {
		code = (int)spv_as_int(payload, 0);
	} else if (spv_is_str(payload) || !sp_empty(msg)) {
		fprintf(stderr, "%s\n", spv_is_str(payload) ? payload->u.s : msg);
		code = 1;
	} else {
		code = payload ? 1 : 0;
	}

	sp_err_clear();

	return code;
}

/*
 * Parsing.
 */

/** One way to read a command-line string as an option. */

struct opt_tuple {
	struct sp_args_arg *action;          /**< NULL: looks like an option, but none is declared */
	const char *option_string;
	const char *sep;                     /**< NULL, "" for -xVALUE, "=" for --x=VALUE */
	const char *explicit_arg;            /**< the value glued to the option; NULL without one */
};

/** An argument about to receive the strings matched for it. */

struct action_call {
	struct sp_args_arg *action;
	struct sp_strv *args;
	const char *option_string;
};

/** The state of one parse. */

struct parse_state {
	struct sp_args *parser;
	sp_val *ns;
	const struct sp_strv *args;
	const char *pattern;                 /**< one of 'O', 'A', '-' per string of args */
	struct opt_tuple **opt_at;           /**< the reading of each 'O' string */
	struct sp_vec *seen;                 /**< struct sp_args_arg that matched */
	struct sp_vec *seen_non_default;     /**< those of them given a value of their own */
	struct sp_strv *extras;              /**< the strings nothing matched */
	struct sp_vec *positionals;          /**< the positionals still to match */
};

static sp_val *parse_known(struct sp_args *p, const struct sp_strv *args,
			   struct sp_strv **extras);

/**
 * @brief Creates one reading of an option string.
 *
 * @param action         The option; NULL when none is declared.
 * @param option_string  The option string as declared.
 * @param sep            What joined the value to it; NULL without a value.
 * @param explicit_arg   The glued value; NULL without one.
 * @return The reading.
 */

static struct opt_tuple *opt_tuple_new(struct sp_args_arg *action, const char *option_string,
				       const char *sep, const char *explicit_arg)
{
	struct opt_tuple *t = SP_NEW(struct opt_tuple);

	t->action = action;
	t->option_string = option_string;
	t->sep = sep;
	t->explicit_arg = explicit_arg;

	return t;
}

/**
 * @brief Every declared option a string may stand for.
 *
 * A long option matches the declared ones it is a prefix of; a short one
 * matches its first letter, the rest being the value, and the single-dash
 * words it is a prefix of.
 *
 * @param p    The parser.
 * @param arg  The string, at least two characters starting with '-'.
 * @return The readings, struct opt_tuple.
 */

static struct sp_vec *option_tuples(const struct sp_args *p, const char *arg)
{
	struct sp_vec *result = sp_vec_new();
	const char *option_string;
	char *prefix, *explicit_arg = NULL, *short_prefix;
	bool has_sep;
	void *action;

	if (arg[1] == '-') {
		if (!p->allow_abbrev)
			return result;

		has_sep = sp_partition(arg, "=", &prefix, &explicit_arg);

		SP_MAP_FOREACH(p->option_actions, option_string, action) {
			if (sp_startswith(option_string, prefix))
				sp_vec_push(result, opt_tuple_new(static_cast<sp_args_arg*>(action), option_string,
								  has_sep ? "=" : NULL,
								  has_sep ? explicit_arg : NULL));
		}

		return result;
	}

	short_prefix = sp_cpslice(arg, 0, 2);
	explicit_arg = sp_cpslice(arg, 2, SP_END);

	SP_MAP_FOREACH(p->option_actions, option_string, action) {
		if (!strcmp(option_string, short_prefix))
			sp_vec_push(result, opt_tuple_new(static_cast<sp_args_arg*>(action), option_string, "", explicit_arg));
		else if (sp_startswith(option_string, arg))
			sp_vec_push(result, opt_tuple_new(static_cast<sp_args_arg*>(action), option_string, NULL, NULL));
	}

	return result;
}

/**
 * @brief Decides whether a command-line string is an option.
 *
 * @param p    The parser.
 * @param arg  The string.
 * @return Its reading as an option; NULL for a positional value, and NULL
 *         with a pending SystemExit for an ambiguous abbreviation.
 */

static struct opt_tuple *parse_optional(struct sp_args *p, const char *arg)
{
	struct sp_strv *matches;
	struct sp_vec *tuples;
	char *option_string, *explicit_arg;
	size_t i;

	if (!arg[0] || arg[0] != '-')
		return NULL;

	if (sp_map_has(p->option_actions, arg))
		return opt_tuple_new(static_cast<sp_args_arg*>(sp_map_get(p->option_actions, arg)), arg, NULL, NULL);

	if (sp_cplen(arg) == 1)
		return NULL;

	if (sp_partition(arg, "=", &option_string, &explicit_arg) &&
	    sp_map_has(p->option_actions, option_string))
		return opt_tuple_new(static_cast<sp_args_arg*>(sp_map_get(p->option_actions, option_string)), option_string,
				     "=", explicit_arg);

	tuples = option_tuples(p, arg);

	if (tuples->len > 1) {
		matches = sp_strv_new();

		for (i = 0; i < tuples->len; i++)
			sp_strv_push(matches, SP_VEC_AT(struct opt_tuple, tuples, i)->option_string);

		return static_cast<opt_tuple*>(sp_args_error(p, "ambiguous option: %s could match %s", arg,
				     sp_join(", ", matches)));
	}

	if (tuples->len == 1)
		return static_cast<opt_tuple*>(tuples->items[0]);

	if (is_negative_number(arg) && !p->has_negative_number_optionals)
		return NULL;

	if (strchr(arg, ' '))
		return NULL;

	return opt_tuple_new(NULL, arg, NULL, NULL);
}

/**
 * @brief The expression an argument's arity makes of the string pattern.
 *
 * @param a  The argument.
 * @return One capturing group; a positional also swallows the "--" marks
 *         around its values.
 */

static char *nargs_pattern(const struct sp_args_arg *a)
{
	struct sp_buf *buf;
	char *pattern;
	int i;

	switch (a->nargs) {
	case 0:
		pattern = (char*)"(-*A-*)";
		break;
	case SP_ARGS_NARGS_OPTIONAL:
		pattern = (char*)"(-*A?-*)";
		break;
	case SP_ARGS_NARGS_ZERO_OR_MORE:
		pattern = (char*)"(-*[A-]*)";
		break;
	case SP_ARGS_NARGS_ONE_OR_MORE:
		pattern = (char*)"(-*A[A-]*)";
		break;
	case SP_ARGS_NARGS_REMAINDER:
		pattern = (char*)"([-AO]*)";
		break;
	case NARGS_PARSER:
		pattern = (char*)"(-*A[-AO]*)";
		break;
	case NARGS_FLAG:
		pattern = (char*)"(-*-*)";
		break;
	default:
		buf = sp_buf_new();
		sp_buf_add(buf, "(-*");

		for (i = 0; i < a->nargs; i++)
			sp_buf_add(buf, i ? "-*A" : "A");

		sp_buf_add(buf, "-*)");
		pattern = sp_buf_str(buf);
		break;
	}

	if (is_optional(a))
		pattern = sp_replace(sp_replace(pattern, "-*", ""), "-", "");

	return sp_strdup(pattern);
}

/**
 * @brief How many of the coming strings an option takes as its values.
 *
 * @param a        The option.
 * @param pattern  The string pattern from the option's first value on.
 * @return The count; -1 with a pending ArgumentError when the strings do not
 *         satisfy the option's arity.
 */

static int64_t match_argument(const struct sp_args_arg *a, const char *pattern)
{
	struct rx *rx = rx_new(nargs_pattern(a));
	PCRE2_SIZE *ov = rx_exec(rx, pattern, 0, true);
	int64_t count = ov ? (int64_t)(ov[3] - ov[2]) : -1;

	rx_free(rx);

	if (count >= 0)
		return count;

	switch (a->nargs) {
	case 0:
		arg_error(a, "expected one argument");
		break;
	case SP_ARGS_NARGS_OPTIONAL:
		arg_error(a, "expected at most one argument");
		break;
	case SP_ARGS_NARGS_ONE_OR_MORE:
		arg_error(a, "expected at least one argument");
		break;
	default:
		arg_error(a, "expected %d argument%s", a->nargs, a->nargs == 1 ? "" : "s");
		break;
	}

	return -1;
}

/**
 * @brief How many strings each of the leading positionals takes.
 *
 * The longest run of positionals whose arities fit the pattern wins.
 *
 * @param actions  The positionals still to match, struct sp_args_arg.
 * @param pattern  The string pattern from the current string on.
 * @param counts   Receives one count per matched positional.
 * @return The number of positionals matched, possibly 0.
 */

static size_t match_arguments_partial(const struct sp_vec *actions, const char *pattern,
				      int64_t **counts)
{
	struct sp_buf *buf;
	PCRE2_SIZE *ov;
	struct rx *rx;
	size_t n, i;

	for (n = actions->len; n > 0; n--) {
		buf = sp_buf_new();

		for (i = 0; i < n; i++)
			sp_buf_add(buf, nargs_pattern(static_cast<const sp_args_arg*>(actions->items[i])));

		rx = rx_new(sp_buf_str(buf));
		ov = rx_exec(rx, pattern, 0, true);

		if (ov) {
			*counts = static_cast<int64_t*>(sp_alloc_atomic(sizeof(int64_t) * n));

			for (i = 0; i < n; i++)
				(*counts)[i] = (int64_t)(ov[2 * i + 3] - ov[2 * i + 2]);

			rx_free(rx);

			return n;
		}

		rx_free(rx);
	}

	return 0;
}

/**
 * @brief Converts one string with the argument's type.
 *
 * @param a     The argument.
 * @param text  The string, as a value; returned as is without a type.
 * @return The converted value; a pending ArgumentError when the conversion
 *         refuses the string, to be tested with sp_err() since None is valid.
 */

static sp_val *get_value(const struct sp_args_arg *a, sp_val *text)
{
	sp_val *result;
	char *msg;

	if (!a->type || !a->type->fn)
		return text;

	result = a->type->fn(a->type->ctx, text->u.s);

	if (!sp_err())
		return result;

	if (sp_err_is(&ArgumentTypeError)) {
		msg = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(arg_error(a, "%s", msg));
	}

	if (sp_err_is(&TypeError) || sp_err_is(&ValueError)) {
		sp_err_clear();

		return static_cast<sp_val*>(arg_error(a, "invalid %s value: %s", a->type->name, sp_repr(text->u.s)));
	}

	return NULL;
}

/**
 * @brief Checks a converted value against the argument's choices.
 *
 * @param a      The argument.
 * @param value  The converted value.
 * @return 0, or -1 with a pending ArgumentError naming the choices.
 */

static int check_value(const struct sp_args_arg *a, const sp_val *value)
{
	struct sp_strv *reprs = sp_strv_new(), *names;
	size_t i;

	if (a->parsers) {
		if (spv_is_str(value) && sp_map_has(a->parsers, value->u.s))
			return 0;

		names = sp_map_keys(a->parsers);

		for (i = 0; i < names->len; i++)
			sp_strv_push(reprs, sp_repr(names->items[i]));
	} else if (a->choices) {
		if (spv_contains(a->choices, value))
			return 0;

		for (i = 0; i < spv_len(a->choices); i++)
			sp_strv_push(reprs, spv_repr(spv_at(a->choices, (int64_t)i)));
	} else {
		return 0;
	}

	arg_error(a, "invalid choice: %s (choose from %s)", spv_repr(value), sp_join(", ", reprs));

	return -1;
}

/**
 * @brief Converts a list of strings, checking each against the choices.
 *
 * @param a      The argument.
 * @param args   The strings.
 * @param check  How many of the leading values are checked.
 * @return The list of values; NULL with a pending ArgumentError.
 */

static sp_val *get_value_list(const struct sp_args_arg *a, const struct sp_strv *args,
			      size_t check)
{
	sp_val *list = spv_list(), *value;
	size_t i;

	for (i = 0; i < args->len; i++) {
		value = get_value(a, spv_str(args->items[i]));

		if (sp_err())
			return NULL;

		spv_append(list, value);
	}

	for (i = 0; i < args->len && i < check; i++) {
		if (check_value(a, spv_at(list, (int64_t)i)) < 0)
			return NULL;
	}

	return list;
}

/**
 * @brief Turns the strings matched for an argument into its value.
 *
 * A single value for the plain and '?' arities, a list for the others; an
 * absent '?' gives the option's const or the positional's default.
 *
 * @param a     The argument.
 * @param args  The matched strings; the first "--" of a positional is dropped.
 * @return The value; a pending ArgumentError on a bad string, to be tested
 *         with sp_err() since None is valid.
 */

static sp_val *get_values(const struct sp_args_arg *a, struct sp_strv *args)
{
	sp_val *value;

	if (!is_optional(a) && a->nargs != NARGS_PARSER && a->nargs != SP_ARGS_NARGS_REMAINDER)
		sp_strv_remove(args, "--");

	if (!args->len && a->nargs == SP_ARGS_NARGS_OPTIONAL) {
		value = is_optional(a) ? a->const_ : a->dflt;

		if (spv_is_str(value)) {
			value = get_value(a, value);

			if (sp_err() || check_value(a, value) < 0)
				return NULL;
		}

		return value;
	}

	if (!args->len && a->nargs == SP_ARGS_NARGS_ZERO_OR_MORE && !is_optional(a)) {
		if (!a->dflt)
			return spv_list();

		return check_value(a, a->dflt) < 0 ? NULL : a->dflt;
	}

	if (args->len == 1 && (a->nargs == 0 || a->nargs == SP_ARGS_NARGS_OPTIONAL)) {
		value = get_value(a, spv_str(args->items[0]));

		if (sp_err() || check_value(a, value) < 0)
			return NULL;

		return value;
	}

	if (a->nargs == SP_ARGS_NARGS_REMAINDER)
		return get_value_list(a, args, 0);

	if (a->nargs == NARGS_PARSER)
		return get_value_list(a, args, 1);

	return get_value_list(a, args, args->len);
}

/**
 * @brief The list an appending argument adds to: a copy of the current one.
 *
 * @param ns    The namespace.
 * @param dest  The argument's key.
 * @return A new list holding the current items, so the default is not changed.
 */

static sp_val *copy_items(const sp_val *ns, const char *dest)
{
	sp_val *items = spv_get(ns, dest);

	return spv_is_list(items) ? spv_copy(items) : spv_list();
}

/**
 * @brief Runs the subcommand argument: parses the rest with the subcommand's
 *        parser and merges what it gives.
 *
 * @param st      The parse.
 * @param a       The subcommand argument.
 * @param values  The subcommand's name followed by its strings.
 * @return 0, or -1 with a pending error.
 */

static int call_parsers(struct parse_state *st, const struct sp_args_arg *a, const sp_val *values)
{
	const char *name = spv_as_str(spv_at(values, 0)), *key;
	struct sp_strv *rest = spv_to_strv(spv_slice(values, 1, SP_END)), *extras = NULL;
	sp_val *sub_ns, *value, *unknown;
	struct sp_args *sub;

	if (!is_suppress(a->dest))
		spv_set_str(st->ns, a->dest, name);

	sub = static_cast<sp_args*>(sp_map_get(a->parsers, name));

	if (!sub) {
		arg_error(a, "unknown parser %s (choices: %s)", sp_repr(name),
			  sp_join(", ", sp_map_keys(a->parsers)));

		return -1;
	}

	sub_ns = parse_known(sub, rest, &extras);

	if (!sub_ns)
		return -1;

	SPV_DICT_FOREACH(sub_ns, key, value)
		spv_set(st->ns, key, value);

	if (extras->len) {
		unknown = spv_setdefault(st->ns, UNRECOGNIZED_ARGS_ATTR, spv_list());
		spv_extend(unknown, spv_from_strv(extras));
	}

	return 0;
}

/**
 * @brief Applies an argument's action to the namespace.
 *
 * @param st             The parse.
 * @param a              The argument.
 * @param values         Its converted value.
 * @param option_string  The option string that was typed; NULL for a positional.
 * @return 0, or -1 with a pending error (SystemExit after help or version).
 */

static int call_action(struct parse_state *st, const struct sp_args_arg *a, sp_val *values,
		       const char *option_string)
{
	struct sp_args *p = st->parser;
	struct formatter *f;
	sp_val *items;

	switch (a->action) {
	case SP_ARGS_STORE:
		spv_set(st->ns, a->dest, values);
		break;
	case SP_ARGS_STORE_CONST:
	case SP_ARGS_STORE_TRUE:
	case SP_ARGS_STORE_FALSE:
		spv_set(st->ns, a->dest, a->const_);
		break;
	case SP_ARGS_APPEND:
	case SP_ARGS_APPEND_CONST:
		items = copy_items(st->ns, a->dest);
		spv_append(items, a->action == SP_ARGS_APPEND ? values : a->const_);
		spv_set(st->ns, a->dest, items);
		break;
	case SP_ARGS_EXTEND:
		items = copy_items(st->ns, a->dest);
		spv_extend(items, values);
		spv_set(st->ns, a->dest, items);
		break;
	case SP_ARGS_COUNT:
		spv_set_int(st->ns, a->dest, spv_get_int(st->ns, a->dest, 0) + 1);
		break;
	case SP_ARGS_HELP:
		sp_args_print_help(p, stdout);
		sp_args_exit(p, 0, NULL);

		return -1;
	case SP_ARGS_VERSION:
		f = fmt_new(p);
		fmt_add_text(f, sp_or(a->version, ""));
		print_message(fmt_format_help(f), stdout);
		sp_args_exit(p, 0, NULL);

		return -1;
	case SP_ARGS_BOOLEAN_OPTIONAL:
		if (sp_strv_contains(a->option_strings, option_string))
			spv_set_bool(st->ns, a->dest, !sp_startswith(option_string, "--no-"));

		break;
	case SP_ARGS_PARSERS:
		return call_parsers(st, a, values);
	}

	return 0;
}

/**
 * @brief Converts an argument's strings, checks mutual exclusion, runs its action.
 *
 * An argument that only received its own default does not count as given
 * for mutual exclusion.
 *
 * @param st             The parse.
 * @param a              The argument.
 * @param args           The strings matched for it.
 * @param option_string  The option string that was typed; NULL for a positional.
 * @return 0, or -1 with a pending error.
 */

static int take_action(struct parse_state *st, struct sp_args_arg *a, struct sp_strv *args,
		       const char *option_string)
{
	const struct sp_args_group *g;
	struct sp_args_arg *other;
	sp_val *values;
	size_t i, j;

	if (sp_vec_index(st->seen, a) < 0)
		sp_vec_push(st->seen, a);

	values = get_values(a, args);

	if (sp_err())
		return -1;

	if (values != a->dflt) {
		if (sp_vec_index(st->seen_non_default, a) < 0)
			sp_vec_push(st->seen_non_default, a);

		for (i = 0; i < st->parser->mutex_groups->len; i++) {
			g = static_cast<const sp_args_group*>(st->parser->mutex_groups->items[i]);

			if (sp_vec_index(g->actions, a) < 0)
				continue;

			for (j = 0; j < g->actions->len; j++) {
				other = static_cast<sp_args_arg*>(g->actions->items[j]);

				if (other != a && sp_vec_index(st->seen_non_default, other) >= 0) {
					arg_error(a, "not allowed with argument %s",
						  action_name(other));

					return -1;
				}
			}
		}
	}

	if (is_suppress_val(values))
		return 0;

	return call_action(st, a, values, option_string);
}

/**
 * @brief Records an argument and its strings for a later take_action().
 *
 * @param calls          The list being built, struct action_call.
 * @param a              The argument.
 * @param args           Its strings.
 * @param option_string  The option string that was typed.
 */

static void push_call(struct sp_vec *calls, struct sp_args_arg *a, struct sp_strv *args,
		      const char *option_string)
{
	struct action_call *call = SP_NEW(struct action_call);

	call->action = a;
	call->args = args;
	call->option_string = option_string;
	sp_vec_push(calls, call);
}

/**
 * @brief Consumes the option at an index, with the values that follow it.
 *
 * A single-dash string may hold several flags (-xyz) and a glued value
 * (-ovalue); a long option may hold its value after '='.
 *
 * @param st           The parse.
 * @param start_index  Index of the option string.
 * @return Index of the first string not consumed; -1 with a pending error.
 */

static int64_t consume_optional(struct parse_state *st, int64_t start_index)
{
	const struct opt_tuple *t = st->opt_at[start_index];
	const char *option_string = t->option_string, *sep = t->sep;
	const char *explicit_arg = t->explicit_arg, *first;
	struct sp_args_arg *action = t->action;
	struct sp_vec *calls = sp_vec_new();
	const struct action_call *call;
	int64_t stop, start, arg_count;
	char *joined;
	size_t i;

	for (;;) {
		if (!action) {
			sp_strv_push(st->extras, st->args->items[start_index]);

			return start_index + 1;
		}

		if (!explicit_arg) {
			start = start_index + 1;
			arg_count = match_argument(action, st->pattern + start);

			if (arg_count < 0)
				return -1;

			stop = start + arg_count;
			push_call(calls, action, sp_strv_slice(st->args, start, stop), option_string);
			break;
		}

		arg_count = match_argument(action, "A");

		if (arg_count < 0)
			return -1;

		if (arg_count == 0 && option_string[1] != '-' && explicit_arg[0]) {
			if (!sp_empty(sep) || explicit_arg[0] == '-') {
				arg_error(action, "ignored explicit argument %s", sp_repr(explicit_arg));

				return -1;
			}

			/* A flag: the rest of the string is more flags, or the next one's value. */

			push_call(calls, action, sp_strv_new(), option_string);
			first = sp_cpslice(explicit_arg, 0, 1);
			joined = sp_cat("-", first, NULL);

			if (!sp_map_has(st->parser->option_actions, joined)) {
				sp_strv_push(st->extras, sp_cat("-", explicit_arg, NULL));
				stop = start_index + 1;
				break;
			}

			option_string = joined;
			action = static_cast<sp_args_arg*>(sp_map_get(st->parser->option_actions, joined));
			explicit_arg = sp_cpslice(explicit_arg, 1, SP_END);

			if (!explicit_arg[0]) {
				sep = explicit_arg = NULL;
			} else if (explicit_arg[0] == '=') {
				sep = "=";
				explicit_arg++;
			} else {
				sep = "";
			}
		} else if (arg_count == 1) {
			stop = start_index + 1;
			push_call(calls, action, sp_strv_of(explicit_arg, NULL), option_string);
			break;
		} else {
			arg_error(action, "ignored explicit argument %s", sp_repr(explicit_arg));

			return -1;
		}
	}

	for (i = 0; i < calls->len; i++) {
		call = static_cast<const action_call*>(calls->items[i]);

		if (take_action(st, call->action, call->args, call->option_string) < 0)
			return -1;
	}

	return stop;
}

/**
 * @brief Consumes as many of the remaining positionals as the strings allow.
 *
 * @param st           The parse.
 * @param start_index  Index of the first candidate string.
 * @return Index of the first string not consumed; -1 with a pending error.
 */

static int64_t consume_positionals(struct parse_state *st, int64_t start_index)
{
	int64_t *counts = NULL;
	size_t n = match_arguments_partial(st->positionals, st->pattern + start_index, &counts), i;

	for (i = 0; i < n; i++) {
		if (take_action(st, static_cast<sp_args_arg*>(st->positionals->items[i]),
				sp_strv_slice(st->args, start_index, start_index + counts[i]),
				NULL) < 0)
			return -1;

		start_index += counts[i];
	}

	st->positionals = sp_vec_slice(st->positionals, (int64_t)n, SP_END);

	return start_index;
}

/**
 * @brief Parses the strings into the namespace prepared with the defaults.
 *
 * Positionals and options are consumed alternately up to the last option,
 * then the remaining positionals; what is required and was not given is
 * reported last.
 *
 * @param p       The parser.
 * @param args    The command-line strings.
 * @param ns      The namespace to fill.
 * @param extras  Receives the strings nothing matched.
 * @return 0, or -1 with a pending error.
 */

static int parse_into(struct sp_args *p, const struct sp_strv *args, sp_val *ns,
		      struct sp_strv **extras)
{
	struct parse_state *st = SP_NEW(struct parse_state);
	int64_t n = (int64_t)args->len, i, start_index = 0, max_index = -1, next, end;
	char *pattern = static_cast<char*>(sp_alloc_atomic((size_t)n + 1));
	struct sp_strv *required = sp_strv_new(), *names;
	const struct sp_args_group *g;
	struct sp_args_arg *a;
	bool after_dashes = false, used;
	sp_val *value;
	size_t k, j;

	st->parser = p;
	st->ns = ns;
	st->args = args;
	st->opt_at = SP_NEW_N(struct opt_tuple *, n + 1);
	st->seen = sp_vec_new();
	st->seen_non_default = sp_vec_new();
	st->extras = sp_strv_new();
	st->positionals = positional_actions(p);
	*extras = st->extras;

	for (i = 0; i < n; i++) {
		if (after_dashes) {
			pattern[i] = 'A';
		} else if (!strcmp(args->items[i], "--")) {
			pattern[i] = '-';
			after_dashes = true;
		} else {
			st->opt_at[i] = parse_optional(p, args->items[i]);

			if (sp_err())
				return -1;

			pattern[i] = st->opt_at[i] ? 'O' : 'A';

			if (st->opt_at[i])
				max_index = i;
		}
	}

	st->pattern = pattern;

	while (start_index <= max_index) {
		for (next = start_index; !st->opt_at[next]; next++)
			;

		if (start_index != next) {
			end = consume_positionals(st, start_index);

			if (end < 0)
				return -1;

			if (end > start_index) {
				start_index = end;
				continue;
			}
		}

		if (!st->opt_at[start_index]) {
			sp_strv_extend(st->extras, sp_strv_slice(args, start_index, next));
			start_index = next;
		}

		start_index = consume_optional(st, start_index);

		if (start_index < 0)
			return -1;
	}

	end = consume_positionals(st, start_index);

	if (end < 0)
		return -1;

	sp_strv_extend(st->extras, sp_strv_slice(args, end, SP_END));

	for (k = 0; k < p->actions->len; k++) {
		a = static_cast<sp_args_arg*>(p->actions->items[k]);

		if (sp_vec_index(st->seen, a) >= 0)
			continue;

		if (a->required) {
			sp_strv_push(required, sp_or(action_name(a), "None"));
		} else if (spv_is_str(a->dflt) && spv_has(ns, a->dest) &&
			   spv_get(ns, a->dest) == a->dflt) {
			/* A default given as a string goes through the type too. */

			value = get_value(a, a->dflt);

			if (sp_err())
				return -1;

			spv_set(ns, a->dest, value);
		}
	}

	if (required->len) {
		sp_args_error(p, "the following arguments are required: %s", sp_join(", ", required));

		return -1;
	}

	for (k = 0; k < p->mutex_groups->len; k++) {
		g = static_cast<const sp_args_group*>(p->mutex_groups->items[k]);

		if (!g->required)
			continue;

		used = false;
		names = sp_strv_new();

		for (j = 0; j < g->actions->len; j++) {
			a = static_cast<sp_args_arg*>(g->actions->items[j]);
			used = used || sp_vec_index(st->seen_non_default, a) >= 0;

			if (!is_suppress(a->help))
				sp_strv_push(names, sp_or(action_name(a), "None"));
		}

		if (!used) {
			sp_args_error(p, "one of the arguments %s is required", sp_join(" ", names));

			return -1;
		}
	}

	return 0;
}

/**
 * @brief Parses with a fresh namespace holding the defaults.
 *
 * @param p       The parser.
 * @param args    The command-line strings.
 * @param extras  Receives the strings nothing matched.
 * @return The namespace; NULL with a pending error. A mistake becomes the
 *         usage and error lines and a SystemExit unless the parser does not
 *         exit.
 */

static sp_val *parse_known(struct sp_args *p, const struct sp_strv *args, struct sp_strv **extras)
{
	sp_val *ns = spv_dict(), *value, *unknown;
	const struct sp_args_arg *a;
	const char *key;
	char *msg;
	size_t i;

	if (p->build_err_type)
		return static_cast<sp_val*>(sp_raise(p->build_err_type, "%s", p->build_err_msg));

	for (i = 0; i < p->actions->len; i++) {
		a = static_cast<const sp_args_arg*>(p->actions->items[i]);

		if (!is_suppress(a->dest) && !spv_has(ns, a->dest) && !is_suppress_val(a->dflt))
			spv_set(ns, a->dest, a->dflt);
	}

	SPV_DICT_FOREACH(p->defaults, key, value) {
		if (!spv_has(ns, key))
			spv_set(ns, key, value);
	}

	if (parse_into(p, args ? args : sp_strv_new(), ns, extras) < 0) {
		if (p->exit_on_error && sp_err_is(&ArgumentError)) {
			msg = sp_strdup(sp_err_msg());
			sp_args_error(p, "%s", msg);
		}

		return NULL;
	}

	if (spv_has(ns, UNRECOGNIZED_ARGS_ATTR)) {
		unknown = spv_pop_key(ns, UNRECOGNIZED_ARGS_ATTR);
		sp_strv_extend(*extras, spv_to_strv(unknown));
	}

	return ns;
}

/**
 * @brief Parses what it knows and hands back the strings it does not.
 *
 * @param parser  The parser.
 * @param args    The strings, without the program name.
 * @param extras  Receives the unrecognised strings, in order.
 * @return The namespace; NULL with a pending error, as sp_args_parse().
 */

sp_val *sp_args_parse_known(struct sp_args *parser, const struct sp_strv *args,
			    struct sp_strv **extras)
{
	struct sp_strv *unknown = NULL;
	sp_val *ns = parse_known(parser, args, &unknown);

	if (extras)
		*extras = ns ? unknown : NULL;

	return ns;
}

/**
 * @brief Parses a list of command-line strings; an unknown one is a mistake.
 *
 * @param parser  The parser.
 * @param args    The strings, without the program name.
 * @return The namespace; NULL with a pending error.
 * @exception SystemExit status 2 after a mistake, 0 after help or version.
 * @exception ArgumentError a mistake, when the parser does not exit.
 */

sp_val *sp_args_parse(struct sp_args *parser, const struct sp_strv *args)
{
	struct sp_strv *extras = NULL;
	sp_val *ns = parse_known(parser, args, &extras);

	if (!ns)
		return NULL;

	if (extras->len)
		return static_cast<sp_val*>(sp_args_error(parser, "unrecognized arguments: %s", sp_join(" ", extras)));

	return ns;
}

/**
 * @brief Parses a main()'s arguments: argv[1] and the following.
 *
 * @param parser  The parser.
 * @param argc    Number of items of argv.
 * @param argv    The program name, then its arguments.
 * @return The namespace; NULL with a pending error, as sp_args_parse().
 */

sp_val *sp_args_parse_argv(struct sp_args *parser, int argc, char **argv)
{
	struct sp_strv *args = sp_strv_new();
	int i;

	for (i = 1; i < argc; i++)
		sp_strv_push(args, argv[i]);

	return sp_args_parse(parser, args);
}

/*
 * Types, choices and namespace access.
 */

/**
 * @brief Conversion to an integer, as written in base 10.
 *
 * @param ctx   Unused.
 * @param text  The string.
 * @return The integer; NULL with a pending ValueError.
 */

static sp_val *type_int(void *ctx, const char *text)
{
	int64_t value = sp_to_int(text);

	return sp_err() ? NULL : spv_int(value);
}

/**
 * @brief Conversion to a float.
 *
 * @param ctx   Unused.
 * @param text  The string.
 * @return The number; NULL with a pending ValueError.
 */

static sp_val *type_float(void *ctx, const char *text)
{
	double value = sp_to_float(text);

	return sp_err() ? NULL : spv_float(value);
}

/**
 * @brief Conversion that keeps the string.
 *
 * @param ctx   Unused.
 * @param text  The string.
 * @return The string as a value.
 */

static sp_val *type_str(void *ctx, const char *text)
{
	return spv_str(text);
}

/**
 * @brief Conversion to a file path in its normal form.
 *
 * Repeated and trailing slashes and "." components go; ".." stays, and so do
 * exactly two leading slashes. The empty path is ".".
 *
 * @param ctx   Unused.
 * @param text  The string.
 * @return The path as a string value.
 */

static sp_val *type_path(void *ctx, const char *text)
{
	struct sp_strv *parts = sp_split(text, "/"), *kept = sp_strv_new();
	size_t slashes = strspn(text, "/"), i;
	const char *root = slashes == 2 ? "//" : slashes ? "/" : "";

	for (i = 0; i < parts->len; i++) {
		if (parts->items[i][0] && strcmp(parts->items[i], "."))
			sp_strv_push(kept, parts->items[i]);
	}

	if (!kept->len)
		return spv_str(root[0] ? root : ".");

	return spv_str(sp_cat(root, sp_join("/", kept), NULL));
}

const struct sp_args_type sp_args_type_int = { "int", type_int, NULL };
const struct sp_args_type sp_args_type_float = { "float", type_float, NULL };
const struct sp_args_type sp_args_type_str = { "str", type_str, NULL };
const struct sp_args_type sp_args_type_path = { "Path", type_path, NULL };

/**
 * @brief A list of string choices, for struct sp_args_opt.
 *
 * @param first  The first choice, followed by the others and a NULL.
 * @return The list.
 */

sp_val *sp_args_choices(const char *first, ...)
{
	sp_val *list = spv_list();
	const char *item;
	va_list ap;

	va_start(ap, first);

	for (item = first; item; item = va_arg(ap, const char *))
		spv_append(list, spv_str(item));

	va_end(ap);

	return list;
}

/**
 * @brief Whether the namespace has this key at all.
 *
 * False only for a key no argument declares, or one whose default is
 * suppressed and that was not given.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @return true when the key is there, whatever its value.
 */

bool sp_args_has(const sp_val *ns, const char *dest)
{
	return spv_has(ns, dest);
}

/**
 * @brief The value of a namespace key.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @return The value; NULL when it is None or the key is absent.
 */

sp_val *sp_args_get(const sp_val *ns, const char *dest)
{
	return spv_get(ns, dest);
}

/**
 * @brief A string argument.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @return The string; NULL when the value is None or not a string.
 */

const char *sp_args_get_str(const sp_val *ns, const char *dest)
{
	return spv_get_str(ns, dest);
}

/**
 * @brief An integer argument.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @param dflt  Returned when the value is None or not a number.
 * @return The integer.
 */

int64_t sp_args_get_int(const sp_val *ns, const char *dest, int64_t dflt)
{
	return spv_get_int(ns, dest, dflt);
}

/**
 * @brief A float argument.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @param dflt  Returned when the value is None or not a number.
 * @return The number.
 */

double sp_args_get_float(const sp_val *ns, const char *dest, double dflt)
{
	return spv_get_float(ns, dest, dflt);
}

/**
 * @brief A flag, or the truth of any other value.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @return false when the value is None, False, 0, "" or an empty list.
 */

bool sp_args_get_bool(const sp_val *ns, const char *dest)
{
	return spv_truthy(spv_get(ns, dest));
}

/**
 * @brief A list argument, as strings.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @return The items; NULL when the value is None or not a list.
 */

struct sp_strv *sp_args_get_strv(const sp_val *ns, const char *dest)
{
	const sp_val *value = spv_get(ns, dest);

	return spv_is_list(value) ? spv_to_strv(value) : NULL;
}

/**
 * @brief An opaque default set with sp_args_set_default(), such as the
 *        function that handles a subcommand.
 *
 * @param ns    The namespace.
 * @param dest  The key.
 * @return The pointer; NULL when the value is not one.
 */

void *sp_args_get_ptr(const sp_val *ns, const char *dest)
{
	return spv_as_ptr(spv_get(ns, dest));
}
