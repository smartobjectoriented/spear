/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Command-line parsing: positional and optional arguments, subcommands,
 * groups, and the usage, help and error texts generated from them.
 *
 * A parser is declared argument by argument, then applied to a list of
 * strings. The result is a namespace: a dict keyed by each argument's dest,
 * holding None (NULL) for an argument that was not given and has no default,
 * a list for the arguments that collect several values.
 *
 * A command-line mistake prints "usage: ..." and "prog: error: message" on
 * stderr and leaves a pending SystemExit carrying status 2; -h/--help prints
 * the help on stdout and leaves a pending SystemExit carrying status 0. The
 * program's main returns Args::exit_code() in both cases.
 *
 * A mistake in the declaration itself (an option declared twice, a const
 * without nargs '?') raises at once and is raised again by the next parse.
 */

#ifndef SP_ARGS_H
#define SP_ARGS_H

#include <common/sp_coll.h>
#include <common/sp_core.h>
#include <common/sp_str.h>
#include <common/sp_val.h>

class Args;
class ArgsGroup;

/**
 * @brief Converts one command-line string to the argument's value.
 *
 * @param ctx   The context given with the function.
 * @param text  The string as typed.
 * @return The value. On failure a pending ArgumentTypeError (its message is
 *         shown as is), or ValueError or TypeError ("invalid NAME value: 'text'").
 */

typedef sp_val *(*sp_args_type_fn)(void *ctx, const char *text);

/* A command-line mistake, when the parser does not exit on errors. */

SP_EXC_DECLARE(ArgumentError);

/* What a conversion function raises to give its own error message. */

SP_EXC_DECLARE(ArgumentTypeError);

/*
 * As a help text: leaves the argument out of the usage and of the help. As a
 * default, through spv_str(): leaves the dest out of the namespace when the
 * argument is not given.
 */

#define SP_ARGS_SUPPRESS "==SUPPRESS=="

/* Number of command-line strings an argument takes, besides a count N > 0. */

#define SP_ARGS_NARGS_OPTIONAL (-1)     /* '?': one or none; none gives const or the default */
#define SP_ARGS_NARGS_ZERO_OR_MORE (-2) /* '*': a list, possibly empty */
#define SP_ARGS_NARGS_ONE_OR_MORE (-3)  /* '+': a list of at least one */
#define SP_ARGS_NARGS_REMAINDER (-4)    /* everything that follows, options included */

/** What an argument does with its values once they are converted. */

enum sp_args_action {
	SP_ARGS_STORE,            /**< dest = value (the default action) */
	SP_ARGS_STORE_CONST,      /**< dest = const, the option takes no value */
	SP_ARGS_STORE_TRUE,       /**< dest = True; False when absent */
	SP_ARGS_STORE_FALSE,      /**< dest = False; True when absent */
	SP_ARGS_APPEND,           /**< dest is a list, one more item per occurrence */
	SP_ARGS_APPEND_CONST,     /**< dest is a list, const is added per occurrence */
	SP_ARGS_COUNT,            /**< dest counts the occurrences */
	SP_ARGS_HELP,             /**< prints the help and exits with status 0 */
	SP_ARGS_VERSION,          /**< prints the version text and exits with status 0 */
	SP_ARGS_EXTEND,           /**< dest is a list extended by each occurrence's values */
	SP_ARGS_BOOLEAN_OPTIONAL, /**< --flag gives True, the generated --no-flag False */
	SP_ARGS_PARSERS,          /**< internal: the subcommand argument */
};

/* Help layout variants; they combine with |. */

#define SP_ARGS_FMT_RAW_DESCRIPTION (1 << 0) /* description and epilog are not rewrapped */
#define SP_ARGS_FMT_RAW_TEXT (1 << 1)        /* no text at all is rewrapped */
#define SP_ARGS_FMT_DEFAULTS (1 << 2)        /* " (default: ...)" is added to the helps */
#define SP_ARGS_FMT_METAVAR_TYPE (1 << 3)    /* value placeholders are the type's name */

/** A conversion and the name error messages give it. */

struct sp_args_type {
	const char *name;   /**< as in "invalid int value: 'x'" */
	sp_args_type_fn fn;
	void *ctx;
};

/* Integer, float, unchanged string, and a file path in its normal form. */

extern const struct sp_args_type sp_args_type_int;
extern const struct sp_args_type sp_args_type_float;
extern const struct sp_args_type sp_args_type_str;
extern const struct sp_args_type sp_args_type_path;

/** How a parser is created; NULL or a zeroed structure gives the defaults. */

struct sp_args_parser_opt {
	const char *prog;        /**< program name; default: the running program's */
	const char *usage;       /**< replaces the generated usage; may hold %(prog)s */
	const char *description; /**< shown between the usage and the arguments */
	const char *epilog;      /**< shown after the arguments */
	int formatter;           /**< SP_ARGS_FMT_ flags */
	bool no_help;            /**< does not declare -h/--help */
	bool no_abbrev;          /**< long options must be typed in full */
	bool no_exit;            /**< a mistake raises ArgumentError instead of exiting */
	const char *help;        /**< subcommand only: its line in the parent's help */
	const Strv *aliases; /**< subcommand only: other names for it */
};

/** How an argument is declared; NULL or a zeroed structure gives the defaults. */

struct sp_args_opt {
	enum sp_args_action action;
	int nargs;                /**< 0: one value; N > 0: a list of N; or SP_ARGS_NARGS_ */
	sp_val *const_;           /**< value of STORE_CONST, APPEND_CONST and of a bare '?' option */
	sp_val *dflt;             /**< value when the argument is absent */
	bool dflt_set;            /**< dflt is given even though it is None */
	const struct sp_args_type *type; /**< conversion; NULL keeps the string */
	sp_val *choices;          /**< list of the allowed converted values */
	bool required;            /**< an option that must be given */
	const char *help;
	const char *metavar;      /**< placeholder of the value in usage and help */
	const Strv *metavar_tuple; /**< one placeholder per value, instead of metavar */
	const char *dest;         /**< namespace key; default: derived from the names */
	const char *version;      /**< text of SP_ARGS_VERSION; may hold %(prog)s */
};

/** How the subcommand argument is declared. */

struct sp_args_sub_opt {
	const char *title;       /**< gives the subcommands their own help section */
	const char *description; /**< text of that section */
	const char *prog;        /**< prefix of the subcommands' program names */
	const char *dest;        /**< namespace key receiving the subcommand's name */
	bool required;           /**< a subcommand must be given */
	const char *help;
	const char *metavar;
};

struct sp_args_arg;

/** A parser. */

class Args {
public:
	const char *prog;
	const char *usage;
	const char *description;
	const char *epilog;
	int formatter;
	bool allow_abbrev;
	bool exit_on_error;
	Vec *actions;              /**< struct sp_args_arg, in declaration order */
	Map *option_actions;       /**< option string -> struct sp_args_arg */
	Vec *groups;               /**< ArgsGroup: the help sections */
	Vec *mutex_groups;         /**< ArgsGroup */
	sp_val *defaults;                    /**< dict of the parser-level defaults */
	bool has_negative_number_optionals;
	ArgsGroup *positionals;
	ArgsGroup *optionals;
	ArgsGroup *subparsers;    /**< section of the subcommand argument, NULL without one */
	const struct sp_exc_type *build_err_type;
	const char *build_err_msg;

	/**
	 * @brief Creates a parser, with its -h/--help option unless opts says not to.
	 *
	 * @param opts  Program name, texts and behaviour; NULL for the defaults.
	 * @return The parser.
	 */

	static Args *create(const struct sp_args_parser_opt *opts);

	/**
	 * @brief Declares an argument.
	 *
	 * names holds one positional name ("plan"), or the option strings separated
	 * by spaces ("-o --output"). An option's dest is its first long name without
	 * the dashes and with '-' turned into '_'. An empty names with opts->dest
	 * declares a positional under that dest.
	 *
	 * @param names   Positional name or option strings.
	 * @param opts    The argument's properties; NULL for a plain stored string.
	 * @return The argument; NULL with a pending error when the declaration is wrong.
	 * @exception ValueError a malformed declaration.
	 * @exception TypeError a positional declared required.
	 * @exception ArgumentError an option string that is already declared.
	 */

	struct sp_args_arg *add(const char *names, const struct sp_args_opt *opts);

	/**
	 * @brief Creates a titled section of the help; arguments are added to it with
	 *        ArgsGroup::add().
	 *
	 * @param title        Heading of the section; may be NULL.
	 * @param description  Text under the heading; may be NULL.
	 * @return The group.
	 */

	ArgsGroup *add_group(const char *title, const char *description);

	/**
	 * @brief Creates a group of options of which at most one may be given.
	 *
	 * @param required  Exactly one of them must be given.
	 * @return The group.
	 */

	ArgsGroup *add_mutex(bool required);

	/**
	 * @brief Declares the subcommand argument; a parser has at most one.
	 *
	 * @param parser  The parser.
	 * @param opts    Its properties; NULL for the defaults.
	 * @return The subcommand argument, for Args::add_parser(); NULL with a
	 *         pending SystemExit when the parser already has one.
	 */

	static struct sp_args_arg *add_subparsers(Args *parser,
						  const struct sp_args_sub_opt *opts);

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

	static Args *add_parser(struct sp_args_arg *sub, const char *name,
					  const struct sp_args_parser_opt *opts);

	/**
	 * @brief Gives a namespace key a default, attached to this parser.
	 *
	 * The key need not be an argument's dest: a subcommand's parser uses this to
	 * record which function handles it (spv_ptr()). An argument already declared
	 * under that dest takes the value as its default.
	 *
	 * @param dest    The namespace key.
	 * @param value   Its default value.
	 */

	void set_default(const char *dest, sp_val *value);

	/**
	 * @brief Parses a list of command-line strings; an unknown one is a mistake.
	 *
	 * @param args    The strings, without the program name.
	 * @return The namespace; NULL with a pending error.
	 * @exception SystemExit status 2 after a mistake, 0 after help or version.
	 * @exception ArgumentError a mistake, when the parser does not exit.
	 */

	sp_val *parse(const Strv *args);

	/**
	 * @brief Parses a main()'s arguments: argv[1] and the following.
	 *
	 * @param argc    Number of items of argv.
	 * @param argv    The program name, then its arguments.
	 * @return The namespace; NULL with a pending error, as Args::parse().
	 */

	sp_val *parse_argv(int argc, char **argv);

	/**
	 * @brief Parses what it knows and hands back the strings it does not.
	 *
	 * @param args    The strings, without the program name.
	 * @param extras  Receives the unrecognised strings, in order.
	 * @return The namespace; NULL with a pending error, as Args::parse().
	 */

	sp_val *parse_known(const Strv *args, Strv **extras);

	/**
	 * @brief Reports a command-line mistake found after parsing.
	 *
	 * Prints the usage and "prog: error: message" on stderr.
	 *
	 * @param fmt     The message, printf style.
	 * @return NULL, always, with a pending SystemExit carrying status 2.
	 */

	void *error(const char *fmt, ...) SP_PRINTF(2, 3);

	/**
	 * @brief Ends the program from argument handling.
	 *
	 * @param status   The exit status.
	 * @param message  Printed on stderr first; may be NULL.
	 * @return NULL, always, with a pending SystemExit carrying the status.
	 */

	void *exit(int status, const char *message);

	/**
	 * @brief The exit status a main() returns when parsing gave NULL.
	 *
	 * @return The status carried by the pending SystemExit, which is cleared (0
	 *         when it carries none); 1, with the error left pending, for any other
	 *         error.
	 */

	static int exit_code();

	/**
	 * @brief The usage text: "usage: prog [-h] ...", wrapped to the terminal.
	 *
	 * @return The text, ended by a newline.
	 */

	char *format_usage();

	/**
	 * @brief The full help: usage, description, arguments by section, epilog.
	 *
	 * @return The text, ended by a newline.
	 */

	char *format_help();

	/**
	 * @brief Writes the usage text.
	 *
	 * @param file    Where to; NULL for stdout.
	 */

	void print_usage(FILE *file);

	/**
	 * @brief Writes the full help.
	 *
	 * @param file    Where to; NULL for stdout.
	 */

	void print_help(FILE *file);

	/**
	 * @brief The program name the parser prints.
	 *
	 * @return The name.
	 */

	const char *get_prog() const;

	/**
	 * @brief A list of string choices, for struct sp_args_opt.
	 *
	 * @param first  The first choice, followed by the others and a NULL.
	 * @return The list.
	 */

	static sp_val *choices(const char *first, ...) __attribute__((sentinel));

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

	static bool has(const sp_val *ns, const char *dest);

	/**
	 * @brief The value of a namespace key.
	 *
	 * @param ns    The namespace.
	 * @param dest  The key.
	 * @return The value; NULL when it is None or the key is absent.
	 */

	static sp_val *get(const sp_val *ns, const char *dest);

	/**
	 * @brief A string argument.
	 *
	 * @param ns    The namespace.
	 * @param dest  The key.
	 * @return The string; NULL when the value is None or not a string.
	 */

	static const char *get_str(const sp_val *ns, const char *dest);

	/**
	 * @brief An integer argument.
	 *
	 * @param ns    The namespace.
	 * @param dest  The key.
	 * @param dflt  Returned when the value is None or not a number.
	 * @return The integer.
	 */

	static int64_t get_int(const sp_val *ns, const char *dest, int64_t dflt);

	/**
	 * @brief A float argument.
	 *
	 * @param ns    The namespace.
	 * @param dest  The key.
	 * @param dflt  Returned when the value is None or not a number.
	 * @return The number.
	 */

	static double get_float(const sp_val *ns, const char *dest, double dflt);

	/**
	 * @brief A flag, or the truth of any other value.
	 *
	 * @param ns    The namespace.
	 * @param dest  The key.
	 * @return false when the value is None, False, 0, "" or an empty list.
	 */

	static bool get_bool(const sp_val *ns, const char *dest);

	/**
	 * @brief A list argument, as strings.
	 *
	 * @param ns    The namespace.
	 * @param dest  The key.
	 * @return The items; NULL when the value is None or not a list.
	 */

	static Strv *get_strv(const sp_val *ns, const char *dest);

	/**
	 * @brief An opaque default set with Args::set_default(), such as the
	 *        function that handles a subcommand.
	 *
	 * @param ns    The namespace.
	 * @param dest  The key.
	 * @return The pointer; NULL when the value is not one.
	 */

	static void *get_ptr(const sp_val *ns, const char *dest);
};

/** A help section, or a set of mutually exclusive arguments. */

class ArgsGroup {
public:
	Args *parser;
	ArgsGroup *container;     /**< mutually exclusive: the section listing its arguments */
	const char *title;
	const char *description;
	Vec *actions;              /**< struct sp_args_arg */
	bool mutex;
	bool required;

	/**
	 * @brief Creates a mutually exclusive group whose options are listed in a
	 *        titled group's section.
	 *
	 * @param required  Exactly one of them must be given.
	 * @return The mutually exclusive group.
	 */

	ArgsGroup *add_mutex(bool required);

	/**
	 * @brief Declares an argument in a group; as Args::add().
	 *
	 * @param names  Positional name or option strings.
	 * @param opts   The argument's properties; NULL for a plain stored string.
	 * @return The argument; NULL with a pending error when the declaration is wrong.
	 * @exception ValueError a malformed declaration, or a required argument in a
	 *            mutually exclusive group.
	 * @exception ArgumentError an option string that is already declared.
	 */

	struct sp_args_arg *add(const char *names, const struct sp_args_opt *opts);
};

#endif
