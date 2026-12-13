/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Stop a turn that keeps asking for what was already refused.
 *
 * Two calls are the same operation when they name the same tool, target and
 * refusal once spacing, quoting, a leading ./ and trailing slashes are set
 * aside, and the refusal's paths and numbers are masked. A refusal for a
 * missing capability is counted by the capability and the authorization
 * instead, whatever the command.
 */

#include <client/harness/safeguards/refusal_breaker.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#define MISSING "required capabilities are not allowed: ([a-z_:]+(?:, [a-z_:]+)*)"
#define PATH "(?:/[\\w.@+-]+)+/?"
#define NUMBER "\\d+"
#define CAPABILITY_TARGET "any command needing "

/**
 * @brief Reads a limit from the environment, once.
 *
 * @param name    Variable holding the limit.
 * @param dflt    Text read when the variable is unset.
 * @param cached  Where the limit is kept once read.
 * @param known   Whether *cached holds it.
 * @return The limit; 0 with a pending error on failure.
 * @exception ValueError when the variable is not an integer.
 */

static int64_t limit_from_env(const char *name, const char *dflt, int64_t *cached, bool *known)
{
	int64_t value;

	if (*known)
		return *cached;

	value = sp_to_int(sp_env_get(name, dflt));
	SP_PROPAGATE(0);
	*cached = value;
	*known = true;

	return value;
}

/**
 * @brief Refusals of one operation that stop a turn.
 *
 * Read once from SPEAR_REFUSAL_REPEATS; 5 when the variable is unset.
 *
 * @return The limit; 0 with a pending error on failure.
 * @exception ValueError when the variable is not an integer.
 */

int64_t refusal_breaker_limit(void)
{
	static int64_t cached;
	static bool known;

	return limit_from_env("SPEAR_REFUSAL_REPEATS", "5", &cached, &known);
}

/**
 * @brief Refusals for one missing capability that stop a turn.
 *
 * Read once from SPEAR_CAPABILITY_REFUSALS; 2 when the variable is unset.
 *
 * @return The limit; 0 with a pending error on failure.
 * @exception ValueError when the variable is not an integer.
 */

int64_t refusal_breaker_capability_limit(void)
{
	static int64_t cached;
	static bool known;

	return limit_from_env("SPEAR_CAPABILITY_REFUSALS", "2", &cached, &known);
}

/**
 * @brief The text form of an argument, "" when it is missing or empty.
 *
 * @param value  Argument value.
 * @return The text.
 */

static const char *text_or_empty(const sp_val *value)
{
	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief What a call aims at, with its spelling set aside.
 *
 * The command of a terminal call, else the path or the pattern, without
 * quotes, leading ./, trailing slashes and repeated spacing.
 *
 * @param name       Tool called.
 * @param arguments  The call's arguments; anything but a dict reads as none.
 * @return The normalised target.
 */

static const char *target(const char *name, const sp_val *arguments)
{
	const char *text;

	if (!spv_is_dict(arguments))
		arguments = NULL;

	if (sp_streq(name, "terminal")) {
		text = text_or_empty(spv_get(arguments, "command"));
	} else {
		const sp_val *value = spv_get(arguments, "path");

		if (!spv_truthy(value))
			value = spv_get(arguments, "pattern");

		text = text_or_empty(value);
	}

	text = sp_re_sub_p("[\"']", 0, "", text, 0);
	text = sp_re_sub_p("(?<![\\w.])\\./", 0, "", text, 0);
	text = sp_re_sub_p("/+(?=\\s|$)", 0, "", text, 0);

	return sp_join(" ", sp_split(text, NULL));
}

/**
 * @brief The first line of a refusal, its paths and numbers masked.
 *
 * @param result  The refusal the tool answered; NULL reads as "".
 * @return At most 160 characters.
 */

static const char *reason(const char *result)
{
	const char *stripped = sp_strip(result);
	const char *first = *stripped ? sp_splitlines(stripped, false)->items[0] : "";

	first = sp_re_sub_p(PATH, 0, "<path>", first, 0);
	first = sp_re_sub_p(NUMBER, 0, "#", first, 0);

	return sp_cpslice(first, 0, 160);
}

/**
 * @brief Builds an operation.
 *
 * @param name    Tool.
 * @param target  What the call aims at.
 * @param reason  Why it was refused.
 * @return The operation.
 */

static struct refusal_breaker_key *key_new(const char *name, const char *target,
					   const char *reason)
{
	struct refusal_breaker_key *key = SP_NEW(struct refusal_breaker_key);

	key->name = sp_or(name, "");
	key->target = target;
	key->reason = reason;

	return key;
}

/**
 * @brief The operation a refused call stands for.
 *
 * @param name       Tool called.
 * @param arguments  The call's arguments; anything but a dict reads as none.
 * @param result     The refusal the tool answered; NULL reads as "".
 * @return The operation.
 */

struct refusal_breaker_key *refusal_breaker_signature(const char *name, const sp_val *arguments,
						      const char *result)
{
	return key_new(name, target(name, arguments), reason(result));
}

/**
 * @brief Writes an authorization as a literal.
 *
 * The host hands the session's mode and the turn's limit as a pair, which is
 * written in parentheses; anything else is written as it is.
 *
 * @param authorization  What the call was authorized under; NULL is none.
 * @return The literal.
 */

static const char *authorization_repr(const sp_val *authorization)
{
	struct sp_buf *buf;
	const sp_val *item;
	size_t count = 0;

	if (!spv_is_list(authorization))
		return spv_repr(authorization);

	buf = sp_buf_new();
	sp_buf_addc(buf, '(');

	SPV_LIST_FOREACH(authorization, item) {
		if (count++)
			sp_buf_add(buf, ", ");

		sp_buf_add(buf, spv_repr(item));
	}

	sp_buf_add(buf, count == 1 ? ",)" : ")");

	return sp_strdup(sp_buf_str(buf));
}

/**
 * @brief The operation a capability refusal stands for.
 *
 * @param name           Tool called.
 * @param result         The refusal the tool answered; NULL reads as "".
 * @param authorization  What the call was authorized under: the session's
 *                       mode and the turn's own limit. NULL is none.
 * @return The operation; NULL, with no error, when the refusal is not for a
 *         missing capability.
 */

struct refusal_breaker_key *refusal_breaker_capability_signature(const char *name,
								 const char *result,
								 const sp_val *authorization)
{
	const struct sp_match *found = sp_re_search_p(MISSING, 0, result);

	if (!found)
		return NULL;

	return key_new(name, sp_cat(CAPABILITY_TARGET, sp_match_group(found, 1), NULL),
		       sp_cat("authorization ", authorization_repr(authorization), NULL));
}

/**
 * @brief The text an operation is counted under: equal for equal operations only.
 *
 * @param key  Operation.
 * @return The three fields as quoted literals.
 */

static const char *key_text(const struct refusal_breaker_key *key)
{
	return sp_fmt("(%s, %s, %s)", sp_repr(key->name), sp_repr(key->target),
		      sp_repr(key->reason));
}

/**
 * @brief Builds a breaker with nothing counted.
 *
 * @param limit             Refusals of one operation that trip it, at least
 *                          1; refusal_breaker_limit() by default.
 * @param capability_limit  Refusals for one capability that trip it, at least
 *                          1; refusal_breaker_capability_limit() by default.
 * @return The breaker.
 */

struct refusal_breaker *refusal_breaker_new(int64_t limit, int64_t capability_limit)
{
	struct refusal_breaker *self = SP_NEW(struct refusal_breaker);

	self->limit = limit > 1 ? limit : 1;
	self->capability_limit = capability_limit > 1 ? capability_limit : 1;
	self->counts = sp_map_new();
	self->tripped = NULL;
	self->refusal = "";

	return self;
}

/**
 * @brief Records one tool call.
 *
 * A call that was not refused, and any call after the breaker tripped,
 * counts nothing.
 *
 * @param self           Breaker.
 * @param name           Tool called.
 * @param arguments      The call's arguments; anything but a dict reads as none.
 * @param result         What the tool answered; NULL reads as "".
 * @param refused        Whether the call was refused.
 * @param authorization  What the call was authorized under; NULL by default.
 * @return true once the breaker has tripped.
 */

bool refusal_breaker_observe(struct refusal_breaker *self, const char *name,
			     const sp_val *arguments, const char *result, bool refused,
			     const sp_val *authorization)
{
	struct refusal_breaker_key *key;
	const char *text;
	int64_t limit;
	int64_t count;

	if (!refused || self->tripped)
		return self->tripped != NULL;

	key = refusal_breaker_capability_signature(name, result, authorization);
	limit = self->capability_limit;

	if (!key) {
		key = refusal_breaker_signature(name, arguments, result);
		limit = self->limit;
	}

	text = key_text(key);
	count = spv_as_int(static_cast<const sp_val*>(sp_map_get(self->counts, text)), 0) + 1;
	sp_map_set(self->counts, text, spv_int(count));

	if (count >= limit) {
		struct sp_strv *lines = sp_splitlines(sp_strip(result), false);

		self->tripped = key;
		self->refusal = sp_cpslice(lines->len ? lines->items[0] : "", 0, 800);
	}

	return self->tripped != NULL;
}

/**
 * @brief How many refusals were counted under an operation.
 *
 * @param self  Breaker.
 * @param key   Operation; NULL counts nothing.
 * @return The count, 0 for an operation never refused.
 */

int64_t refusal_breaker_count(const struct refusal_breaker *self,
			      const struct refusal_breaker_key *key)
{
	if (!key)
		return 0;

	return spv_as_int(static_cast<const sp_val*>(sp_map_get(self->counts, key_text(key))), 0);
}

/**
 * @brief What the turn says when it is stopped.
 *
 * @param self  A breaker that tripped.
 * @return The final answer; NULL with a pending error on failure.
 * @exception TypeError when the breaker has not tripped.
 */

char *refusal_breaker_conclusion(const struct refusal_breaker *self)
{
	const struct refusal_breaker_key *key = self->tripped;
	long long count;

	if (!key)
		return static_cast<char*>(sp_raise(&TypeError, "cannot unpack non-iterable NoneType object"));

	count = (long long)refusal_breaker_count(self, key);

	if (sp_startswith(key->target, CAPABILITY_TARGET))
		return sp_fmt("I stopped: %lld commands were refused for the "
			      "same missing capability (%s), and "
			      "nothing that decides it changed, so no other command could get it. The "
			      "refusal was: %s. The changes made before this point, if "
			      "any, are listed above; the remaining step needs what the refusal names "
			      "(a turn that allows it, or an operator decision).",
			      count, key->target + strlen(CAPABILITY_TARGET), self->refusal);

	return sp_fmt("I stopped: the same %s operation (%s) was "
		      "refused %lld times, and repeating it cannot change "
		      "that. The refusal was: %s. The changes made before this point, if "
		      "any, are listed above; the remaining step needs a different approach or "
		      "an operator decision.",
		      key->name, *key->target ? key->target : "no target", count, key->reason);
}
