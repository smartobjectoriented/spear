/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Switches that turn an integrity guard off, and who may throw them.
 *
 * A model may not set such a switch by any spelling: a command's environment,
 * an export, a declaration, a configuration line a write would add. Only the
 * listed switches are judged, plus any variable whose name a command builds
 * at run time, since what it sets cannot be read.
 */

#include <pthread.h>

#include <client/harness/safeguards/control_overrides.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#define AUTHORIZED_ENV "SPEAR_AUTHORIZED_OVERRIDES"

/*
 * A shell or bitbake assignment, with bitbake's operators and override
 * suffixes: NAME=1, NAME ?= "1", NAME:pn-buildroot = "1". The name goes
 * between the two halves.
 */

#define ASSIGNMENT_HEAD "\\b"
#define ASSIGNMENT_TAIL "(?::[\\w-]+)*\\s*(?:\\?\\?=|\\?=|:=|\\+=|=\\+|\\.=|=\\.|=)"

/* A builtin that sets or exports variables it names among its arguments. */

#define SETTERS                                                                    \
	"(?:^|[\\s;&|(`])(export|declare|typeset|readonly|local|read|env)\\b"     \
	"([^;&|\\n`)]*)"
#define PRINTF_V "\\bprintf\\s+(?:-\\w+\\s+)*-v\\s*(\\S+)"

static pthread_once_t overrides_once = PTHREAD_ONCE_INIT;
static struct sp_map *overrides;

/**
 * @brief Builds the table of judged switches.
 */

static void overrides_init(void)
{
	overrides = sp_map_new();
	sp_map_set(overrides, "IB_FORCE_ATTACH", (void *)("the attach guard"));
}

/**
 * @brief The judged switches: name -> the guard it turns off.
 *
 * @return A shared map whose values are `const char *`; not to be modified.
 */

const struct sp_map *control_overrides_overrides(void)
{
	pthread_once(&overrides_once, overrides_init);

	return overrides;
}

/**
 * @brief The switches the operator granted this session.
 *
 * Read from SPEAR_AUTHORIZED_OVERRIDES at every call: a comma-separated list
 * of names, blanks around a name ignored.
 *
 * @return The granted names; empty when the variable is unset.
 */

struct sp_set *control_overrides_authorized(void)
{
	const char *names = sp_env_get(AUTHORIZED_ENV, "");
	struct sp_strv *parts = sp_split(names, ",");
	struct sp_set *granted = sp_set_new();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		const char *name = sp_strip(parts->items[i]);

		if (*name)
			sp_set_add(granted, name);
	}

	return granted;
}

/**
 * @brief The switches the session may not set: the judged ones less the granted ones.
 *
 * @return Name -> the guard it turns off (`const char *`), in table order.
 */

static struct sp_map *guarded(void)
{
	const struct sp_map *all = control_overrides_overrides();
	struct sp_set *granted = control_overrides_authorized();
	struct sp_map *kept = sp_map_new();
	const char *name;
	void *guard;

	SP_MAP_FOREACH(all, name, guard) {
		if (!sp_set_has(granted, name))
			sp_map_set(kept, name, guard);
	}

	return kept;
}

/**
 * @brief The refusal for setting one switch.
 *
 * @param name   Switch.
 * @param guard  What the switch turns off.
 * @return The refusal text.
 */

static const char *refusal(const char *name, const char *guard)
{
	return sp_fmt("%s is a control-plane override: it turns off %s, and only the "
		      "operator may enable it. Nothing in this session can set it; if the guard "
		      "is wrong, say so and leave it to the operator",
		      name, guard);
}

/**
 * @brief Why a command may not run because it sets an override.
 *
 * The whole text is read, heredoc bodies included: a line written into a
 * configuration file or a script is the same switch, thrown later.
 *
 * @param command  Shell command text; NULL reads as "".
 * @return The refusal, or "" when the command sets no guarded switch and no
 *         variable whose name is built at run time.
 */

const char *control_overrides_command_refusal(const char *command)
{
	struct sp_map *switches = guarded();
	struct sp_vec *setters;
	struct sp_vec *printfs;
	const char *name;
	void *guard;
	size_t i;
	size_t j;

	command = command ? command : "";
	setters = sp_re_finditer_p(SETTERS, 0, command);
	printfs = sp_re_finditer_p(PRINTF_V, 0, command);

	SP_MAP_FOREACH(switches, name, guard) {
		if (!sp_re_search_p(sp_cat("\\b", name, "\\b", NULL), 0, command))
			continue;

		if (sp_re_search_p(sp_cat(ASSIGNMENT_HEAD, name, ASSIGNMENT_TAIL, NULL), 0,
				   command))
			return refusal(name, static_cast<const char*>(guard));

		for (i = 0; setters && i < setters->len; i++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(setters->items[i]);

			if (sp_re_search_p(sp_cat("(?:^|\\s)-?\\w*\\s*", name, "\\b", NULL), 0,
					   sp_match_group(match, 2)))
				return refusal(name, static_cast<const char*>(guard));
		}

		for (i = 0; printfs && i < printfs->len; i++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(printfs->items[i]);

			if (sp_streq(sp_strip_chars(sp_match_group(match, 1), "'\""), name))
				return refusal(name, static_cast<const char*>(guard));
		}
	}

	for (i = 0; setters && i < setters->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(setters->items[i]);
		struct sp_strv *words = sp_split(sp_match_group(match, 2), NULL);

		for (j = 0; j < words->len; j++) {
			const char *word = words->items[j];

			if (sp_startswith(word, "-"))
				continue;

			if (sp_re_match_p("^['\"]?[^=\\s'\"]*[$`]", 0, word))
				return sp_fmt("'%s' sets a variable whose name is built at run "
					      "time, so what it sets cannot be read here; name "
					      "the variable literally",
					      sp_match_group(match, 1));
		}
	}

	for (i = 0; printfs && i < printfs->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(printfs->items[i]);

		if (sp_re_search_p("[$`]", 0, sp_match_group(match, 1)))
			return "'printf -v' sets a variable whose name is built at run time, so "
			       "what it sets cannot be read here; name the variable literally";
	}

	return "";
}

/**
 * @brief Why a write that turns one content into another may not happen.
 *
 * Only an assignment the write adds counts: a class that declares the
 * switch's default stays editable.
 *
 * @param old   Content before the write; NULL reads as "".
 * @param new_  Content after the write; NULL reads as "".
 * @return The refusal, or "" when the write adds no assignment of a guarded
 *         switch.
 */

const char *control_overrides_content_refusal(const char *old, const char *new_)
{
	struct sp_map *switches = guarded();
	const char *name;
	void *guard;
	size_t i;

	SP_MAP_FOREACH(switches, name, guard) {
		struct sp_re *pattern = sp_re_compile(
			sp_cat("^.*", ASSIGNMENT_HEAD, name, ASSIGNMENT_TAIL, ".*$", NULL), SP_RE_M);
		struct sp_strv *lines = sp_re_findall(pattern, old ? old : "");
		struct sp_set *before = sp_set_new();

		for (i = 0; lines && i < lines->len; i++)
			sp_set_add(before, sp_strip(lines->items[i]));

		lines = sp_re_findall(pattern, new_ ? new_ : "");

		for (i = 0; lines && i < lines->len; i++) {
			if (!sp_set_has(before, sp_strip(lines->items[i])))
				return refusal(name, static_cast<const char*>(guard));
		}
	}

	return "";
}
