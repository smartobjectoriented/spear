/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

#define AUTHORIZED_ENV "SPEARKA_AUTHORIZED_OVERRIDES"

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
static Map *overrides;

/**
 * @brief Builds the table of judged switches.
 */

static void overrides_init(void)
{
	overrides = Map::create();
	overrides->set("IB_FORCE_ATTACH", (void *)("the attach guard"));
}

/**
 * @brief The judged switches: name -> the guard it turns off.
 *
 * @return A shared map whose values are `const char *`; not to be modified.
 */

const Map *control_overrides_overrides(void)
{
	pthread_once(&overrides_once, overrides_init);

	return overrides;
}

/**
 * @brief The switches the operator granted this session.
 *
 * Read from SPEARKA_AUTHORIZED_OVERRIDES at every call: a comma-separated list
 * of names, blanks around a name ignored.
 *
 * @return The granted names; empty when the variable is unset.
 */

Set *control_overrides_authorized(void)
{
	const char *names = sp_env_get(AUTHORIZED_ENV, "");
	Strv *parts = sp_split(names, ",");
	Set *granted = Set::create();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		const char *name = sp_strip(parts->items[i]);

		if (*name)
			Set::add(granted, name);
	}

	return granted;
}

/**
 * @brief The switches the session may not set: the judged ones less the granted ones.
 *
 * @return Name -> the guard it turns off (`const char *`), in table order.
 */

static Map *guarded(void)
{
	const Map *all = control_overrides_overrides();
	Set *granted = control_overrides_authorized();
	Map *kept = Map::create();
	const char *name;
	void *guard;

	SP_MAP_FOREACH(all, name, guard) {
		if (!Set::has(granted, name))
			kept->set(name, guard);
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
	Map *switches = guarded();
	Vec *setters;
	Vec *printfs;
	const char *name;
	void *guard;
	size_t i;
	size_t j;

	command = command ? command : "";
	setters = Re::finditer_p(SETTERS, 0, command);
	printfs = Re::finditer_p(PRINTF_V, 0, command);

	SP_MAP_FOREACH(switches, name, guard) {
		if (!Re::search_p(sp_cat("\\b", name, "\\b", NULL), 0, command))
			continue;

		if (Re::search_p(sp_cat(ASSIGNMENT_HEAD, name, ASSIGNMENT_TAIL, NULL), 0,
				   command))
			return refusal(name, static_cast<const char*>(guard));

		for (i = 0; setters && i < setters->len; i++) {
			const Match *match = static_cast<const Match*>(setters->items[i]);

			if (Re::search_p(sp_cat("(?:^|\\s)-?\\w*\\s*", name, "\\b", NULL), 0,
					   Match::group(match, 2)))
				return refusal(name, static_cast<const char*>(guard));
		}

		for (i = 0; printfs && i < printfs->len; i++) {
			const Match *match = static_cast<const Match*>(printfs->items[i]);

			if (sp_streq(sp_strip_chars(Match::group(match, 1), "'\""), name))
				return refusal(name, static_cast<const char*>(guard));
		}
	}

	for (i = 0; setters && i < setters->len; i++) {
		const Match *match = static_cast<const Match*>(setters->items[i]);
		Strv *words = sp_split(Match::group(match, 2), NULL);

		for (j = 0; j < words->len; j++) {
			const char *word = words->items[j];

			if (sp_startswith(word, "-"))
				continue;

			if (Re::match_p("^['\"]?[^=\\s'\"]*[$`]", 0, word))
				return sp_fmt("'%s' sets a variable whose name is built at run "
					      "time, so what it sets cannot be read here; name "
					      "the variable literally",
					      Match::group(match, 1));
		}
	}

	for (i = 0; printfs && i < printfs->len; i++) {
		const Match *match = static_cast<const Match*>(printfs->items[i]);

		if (Re::search_p("[$`]", 0, Match::group(match, 1)))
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
	Map *switches = guarded();
	const char *name;
	void *guard;
	size_t i;

	SP_MAP_FOREACH(switches, name, guard) {
		Re *pattern = Re::compile(
			sp_cat("^.*", ASSIGNMENT_HEAD, name, ASSIGNMENT_TAIL, ".*$", NULL), SP_RE_M);
		Strv *lines = Re::findall(pattern, old ? old : "");
		Set *before = Set::create();

		for (i = 0; lines && i < lines->len; i++)
			Set::add(before, sp_strip(lines->items[i]));

		lines = Re::findall(pattern, new_ ? new_ : "");

		for (i = 0; lines && i < lines->len; i++) {
			if (!Set::has(before, sp_strip(lines->items[i])))
				return refusal(name, static_cast<const char*>(guard));
		}
	}

	return "";
}
