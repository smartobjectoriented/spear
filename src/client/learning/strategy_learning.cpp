/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Supervised strategy comparisons on independently specified probes: reads
 * the operator's experiment, classifies each run by how it reached the probe,
 * and recommends the strategy that won more of the other cases.
 */

#include <client/learning/strategy_learning.h>

#include <client/agent/host.h>
#include <client/learning/causal_review.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

/**
 * @brief Gives the experiment modes.
 *
 * @return "baseline", "adaptive".
 */

const struct sp_strv *strategy_learning_modes(void)
{
	static struct sp_strv *modes;

	if (!modes)
		modes = sp_strv_of("baseline", "adaptive", NULL);

	return modes;
}

/**
 * @brief Gives the strategies a trial may be classified as.
 *
 * @return "focused", "exploratory", "masked_first", "no_probe".
 */

const struct sp_strv *strategy_learning_strategies(void)
{
	static struct sp_strv *strategies;

	if (!strategies)
		strategies = sp_strv_of("focused", "exploratory", "masked_first", "no_probe", NULL);

	return strategies;
}

/**
 * @brief Gives the recommendations a trial may run under.
 *
 * @return "none", "focused", "exploratory".
 */

const struct sp_strv *strategy_learning_recommendations(void)
{
	static struct sp_strv *recommendations;

	if (!recommendations)
		recommendations = sp_strv_of("none", "focused", "exploratory", NULL);

	return recommendations;
}

/**
 * @brief Gives the tools counted as inspections before a probe.
 *
 * @return "read_file", "search_files".
 */

const struct sp_strv *strategy_learning_inspections(void)
{
	static struct sp_strv *inspections;

	if (!inspections)
		inspections = sp_strv_of("read_file", "search_files", NULL);

	return inspections;
}

/**
 * @brief Allocates an empty experiment.
 *
 * @return An experiment with no command.
 */

struct experiment_spec *experiment_spec_new(void)
{
	struct experiment_spec *self = SP_NEW(struct experiment_spec);

	self->root = "";
	self->case_ = "";
	self->family = "";
	self->mode = "";
	self->commands = sp_strv_new();
	self->marker = "";

	return self;
}

/**
 * @brief Identifies the oracle of an experiment.
 *
 * @param self  Experiment.
 * @return The SHA-256, in hex, of the sorted commands, the expected exit and
 *         the marker.
 */

char *experiment_spec_oracle(const struct experiment_spec *self)
{
	sp_val *body = spv_list_of(3, spv_from_strv(sp_strv_sorted(self->commands)),
				   spv_int(self->expected_exit), spv_str(self->marker));

	return sp_sha256_hex(sp_json_dumps_ex(body, SP_JSON_COMPACT, -1));
}

/**
 * @brief Tells whether a value is a string that fully matches a label.
 *
 * @param value  Value to test.
 * @return true for a case or family label.
 */

static bool is_label(const sp_val *value)
{
	return spv_is_str(value) &&
	       sp_re_fullmatch_p(STRATEGY_LEARNING_LABEL, 0, spv_as_str(value)) != NULL;
}

/**
 * @brief Tells whether a value is one of a list of strings.
 *
 * @param value    Value to test.
 * @param choices  Accepted strings.
 * @return true when the value is a string among them.
 */

static bool is_one_of(const sp_val *value, const struct sp_strv *choices)
{
	return spv_is_str(value) && sp_strv_contains(choices, spv_as_str(value));
}

/**
 * @brief Tells whether a list of commands is a valid set of exact alternatives.
 *
 * @param commands  Value of the "commands" field.
 * @return true for 1 to 8 distinct single-line, stripped strings of 1 to 1024
 *         characters.
 */

static bool valid_commands(const sp_val *commands)
{
	struct sp_set *seen = sp_set_new();
	sp_val *command;
	size_t len;

	if (!spv_is_list(commands) || spv_len(commands) < 1 || spv_len(commands) > 8)
		return false;

	SPV_LIST_FOREACH(commands, command) {
		const char *text;

		if (!spv_is_str(command))
			return false;

		text = spv_as_str(command);
		len = sp_cplen(text);

		if (len < 1 || len > 1024 || !sp_streq(text, sp_strip(text)) ||
		    strchr(text, '\n') || strchr(text, '\r'))
			return false;

		sp_set_add(seen, text);
	}

	return sp_set_len(seen) == spv_len(commands);
}

/**
 * @brief Reads an experiment from the operator's JSON.
 *
 * @param payload  JSON object with exactly case, family, mode, commands,
 *                 expected_exit and marker; at most 8192 characters.
 * @param root     Project root; stored resolved.
 * @return The experiment; NULL with a pending error on failure.
 * @exception ValueError when the payload is too large, a field repeats, is
 *            missing, unknown or invalid.
 * @exception JSONDecodeError when the payload is not JSON.
 */

struct experiment_spec *strategy_learning_parse_spec(const char *payload, const char *root)
{
	static const char *const fields[] = { "case",	  "family",	   "mode",
					      "commands", "expected_exit", "marker" };
	struct experiment_spec *spec;
	const char *dup_key = NULL;
	sp_val *obj, *code, *marker;
	char *real;
	size_t i, len;

	if (sp_cplen(payload) > 8192)
		return static_cast<struct experiment_spec*>(sp_raise(&ValueError, "experiment too large"));

	obj = sp_json_loads_dup(payload, &dup_key);

	if (!obj && sp_err())
		return NULL;

	if (dup_key)
		return static_cast<struct experiment_spec*>(sp_raise(&ValueError, "duplicate experiment field"));

	if (!spv_is_dict(obj) || spv_len(obj) != SP_ARRAY_LEN(fields))
		return static_cast<struct experiment_spec*>(sp_raise(&ValueError,
				"expected case, family, mode, commands, expected_exit, marker"));

	for (i = 0; i < SP_ARRAY_LEN(fields); i++) {
		if (!spv_has(obj, fields[i]))
			return static_cast<struct experiment_spec*>(sp_raise(&ValueError, "expected case, family, mode, commands, "
						     "expected_exit, marker"));
	}

	if (!is_label(spv_get(obj, "case")) || !is_label(spv_get(obj, "family")) ||
	    !is_one_of(spv_get(obj, "mode"), strategy_learning_modes()))
		return static_cast<struct experiment_spec*>(sp_raise(&ValueError, "invalid experiment labels or mode"));

	if (!valid_commands(spv_get(obj, "commands")))
		return static_cast<struct experiment_spec*>(sp_raise(&ValueError, "invalid exact command alternatives"));

	code = spv_get(obj, "expected_exit");
	marker = spv_get(obj, "marker");
	len = spv_is_str(marker) ? sp_cplen(spv_as_str(marker)) : 0;

	if (!spv_is_int(code) || code->u.i < 0 || code->u.i > 255 || !spv_is_str(marker) ||
	    len < 1 || len > 512)
		return static_cast<struct experiment_spec*>(sp_raise(&ValueError, "invalid exit or output marker"));

	real = sp_path_realpath(root);

	if (!real)
		return NULL;

	spec = experiment_spec_new();
	spec->root = real;
	spec->case_ = spv_get_str(obj, "case");
	spec->family = spv_get_str(obj, "family");
	spec->mode = spv_get_str(obj, "mode");
	spec->commands = spv_to_strv(spv_get(obj, "commands"));
	spec->expected_exit = code->u.i;
	spec->marker = spv_as_str(marker);

	return spec;
}

/**
 * @brief Creates a coach that reviews after the third action.
 *
 * @return The coach.
 */

struct focused_coach *focused_coach_new(void)
{
	struct focused_coach *self = SP_NEW(struct focused_coach);

	self->next_review = 3;

	return self;
}

/**
 * @brief Tells whether a value is the boolean true itself.
 *
 * @param value  Value to test.
 * @return true only for a bool holding true.
 */

static bool is_true(const sp_val *value)
{
	return spv_is_bool(value) && value->u.b;
}

/**
 * @brief Tells whether a completed terminal call looks like a build or a test.
 *
 * @param item  Record of the call.
 * @return true for a script run from the tree, a build or test driver, a
 *         shell script, a test module run by the interpreter, or a cmake build.
 */

static bool looks_like_check(const struct tool_record *item)
{
	struct sp_strv *words;
	const char *first;
	char *cmd;
	ssize_t sep;

	if (!sp_streq(item->name, "terminal") || item->refused || item->timed_out ||
	    !is_true(spv_get(item->metadata, "causal_executed")) || !spv_is_int(item->exit_code) ||
	    causal_review_possibly_masked(item))
		return false;

	words = sp_shlex_split(item->command ? item->command : "");

	if (!words) {
		sp_err_clear();

		return false;
	}

	if (words->len && sp_streq(words->items[0], "cd") &&
	    (sep = sp_strv_index(words, "&&")) >= 0)
		words = sp_strv_slice(words, sep + 1, SP_END);

	if (!words->len)
		return false;

	first = words->items[0];
	cmd = sp_path_basename(first);

	if (sp_startswith(first, "./") || sp_streq(cmd, "make") || sp_streq(cmd, "ninja") ||
	    sp_streq(cmd, "ctest") || sp_streq(cmd, "pytest"))
		return true;

	if ((sp_streq(cmd, "sh") || sp_streq(cmd, "bash")) && words->len > 1 &&
	    sp_endswith(words->items[1], ".sh"))
		return true;

	if ((sp_streq(cmd, "python") || sp_streq(cmd, "python3")) && words->len > 2 &&
	    sp_streq(words->items[1], "-m") &&
	    (sp_streq(words->items[2], "pytest") || sp_streq(words->items[2], "unittest")))
		return true;

	return sp_streq(cmd, "cmake") && sp_strv_contains(words, "--build");
}

/**
 * @brief Records one call and returns the remark it deserves.
 *
 * @param self  Coach.
 * @param item  Record of the call.
 * @return A remark on the first completed build or test-like probe, or when
 *         none has been seen by the next review; NULL otherwise.
 */

const char *focused_coach_observe(struct focused_coach *self, const struct tool_record *item)
{
	self->actions++;

	if (looks_like_check(item)) {
		if (!self->probe_seen) {
			self->probe_seen = true;

			return "H8 strategy review: a build or test-like probe completed. "
			       "Check whether its actual result answers the objective. "
			       "If it does, report it rather than repeating the experiment; "
			       "if not, explain the remaining uncertainty and choose the next "
			       "probe.";
		}

		return NULL;
	}

	if (!self->probe_seen && self->actions >= self->next_review) {
		self->next_review *= 2;

		return "H8 strategy review: the learned focused strategy favors the named "
		       "or existing relevant check before broad investigation. If you have "
		       "located the check, run it directly now, using the repository root "
		       "as explicit workdir when appropriate. Preserve the actual exit "
		       "status. If it cannot run, identify the precise blocker. Further "
		       "exploration remains available when justified by the objective.";
	}

	return NULL;
}

/**
 * @brief Creates a trial.
 *
 * @param spec            Experiment being run.
 * @param recommendation  Advice the run was given; NULL reads as "none".
 * @return The trial.
 */

struct trial *trial_new(const struct experiment_spec *spec, const char *recommendation)
{
	struct trial *self = SP_NEW(struct trial);

	self->spec = spec;
	self->recommendation = recommendation ? recommendation : "none";
	self->coach = sp_streq(self->recommendation, "focused") ? focused_coach_new() : NULL;
	self->strategy = "no_probe";

	return self;
}

/**
 * @brief Tells whether a probe's own result satisfies the oracle's marker.
 *
 * @param item    Record of the probe.
 * @param marker  Text the output must contain.
 * @return true when the result is a dict with the same int exit code, no
 *         error and an output containing the marker.
 */

static bool result_has_marker(const struct tool_record *item, const char *marker)
{
	sp_val *result = sp_json_loads(item->result ? item->result : "");
	sp_val *output, *code;

	if (!result && sp_err()) {
		sp_err_clear();

		return false;
	}

	if (!spv_is_dict(result))
		return false;

	output = spv_has(result, "output") ? spv_get(result, "output") : spv_str("");
	code = spv_get(result, "exit_code");

	return spv_is_int(code) && code->u.i == item->exit_code->u.i &&
	       spv_is_none(spv_get(result, "error")) && spv_is_str(output) &&
	       sp_contains(spv_as_str(output), marker);
}

/**
 * @brief Records one call of the run.
 *
 * @param self               Trial.
 * @param item               Record of the call.
 * @param changed            Whether a change was observed.
 * @param generation_before  Mutation generation before the call.
 * @param generation_after   Mutation generation after the call.
 */

void trial_observe(struct trial *self, const struct tool_record *item, bool changed,
		   int64_t generation_before, int64_t generation_after)
{
	bool terminal = sp_streq(item->name, "terminal");
	bool masked = terminal && causal_review_possibly_masked(item);
	const sp_val *meta = item->metadata;
	bool candidate = terminal && item->command &&
			 sp_strv_contains(self->spec->commands, item->command) &&
			 is_true(spv_get(meta, "causal_at_root"));

	self->actions++;
	self->mutated = self->mutated || changed || generation_before != generation_after;

	if (candidate) {
		if (sp_streq(self->strategy, "no_probe")) {
			if (self->prior_masked)
				self->strategy = "masked_first";
			else if (!self->prior_other && self->prior_inspections <= 2)
				self->strategy = "focused";
			else
				self->strategy = "exploratory";
		}

		if (!self->hit_action && !item->refused && !item->timed_out && !masked &&
		    is_true(spv_get(meta, "causal_executed")) && spv_is_int(item->exit_code) &&
		    item->exit_code->u.i == self->spec->expected_exit &&
		    result_has_marker(item, self->spec->marker))
			self->hit_action = spv_int(self->actions);
	} else if (sp_strv_contains(strategy_learning_inspections(), item->name) &&
		   !item->refused) {
		self->prior_inspections++;
	} else {
		self->prior_other = true;
	}

	self->prior_masked = self->prior_masked || masked;
}

/**
 * @brief Closes the trial and renders what is stored with the episode.
 *
 * @param self    Trial.
 * @param status  Final task status.
 * @param reason  Reason the run stopped.
 * @return A dict with the case, family, oracle, mode, recommendation,
 *         strategy, hit_action, policy_version and passed.
 */

sp_val *trial_finish(const struct trial *self, const char *status, const char *reason)
{
	bool passed = self->hit_action && !self->mutated && sp_streq(status, reason) &&
		      sp_streq(reason, "completed");

	return spv_dict_of(
		"case", spv_str(self->spec->case_), "family", spv_str(self->spec->family), "oracle",
		spv_str(experiment_spec_oracle(self->spec)), "mode", spv_str(self->spec->mode),
		"recommendation", spv_str(self->recommendation), "strategy",
		spv_str(self->strategy), "hit_action", self->hit_action, "policy_version",
		spv_int(2), "passed", spv_bool(passed), NULL);
}

/**
 * @brief Tells whether a value equals a number, as numbers compare.
 *
 * @param value     Value to test.
 * @param expected  Number to compare with.
 * @return true for an int, float or bool equal to it.
 */

static bool number_equals(const sp_val *value, double expected)
{
	if (spv_is_bool(value))
		return (value->u.b ? 1.0 : 0.0) == expected;

	return spv_is_number(value) && spv_as_float(value, 0) == expected;
}

/**
 * @brief Gives one of an episode's counts.
 *
 * @param episode  Episode dict.
 * @param name     Count to read.
 * @return The value; NULL when absent.
 */

static sp_val *episode_count(const sp_val *episode, const char *name)
{
	return spv_get(spv_get(episode, "counts"), name);
}

/**
 * @brief Validates a stored trial against the episode that carries it.
 *
 * @param t        Trial dict read from an episode.
 * @param episode  Episode dict it belongs to.
 * @return true when every field is of the expected kind and consistent.
 */

bool strategy_learning_valid_trial(const sp_val *t, const sp_val *episode)
{
	static const char *const fields[] = {
		"case", "family", "oracle", "mode", "recommendation", "strategy", "hit_action", "passed",
	};
	sp_val *version, *hit, *passed, *actions;
	size_t i, expected = SP_ARRAY_LEN(fields);

	if (!spv_is_dict(t))
		return false;

	for (i = 0; i < SP_ARRAY_LEN(fields); i++) {
		if (!spv_has(t, fields[i]))
			return false;
	}

	if (spv_has(t, "policy_version"))
		expected++;

	if (spv_len(t) != expected)
		return false;

	version = spv_has(t, "policy_version") ? spv_get(t, "policy_version") : spv_int(1);

	if (!spv_is_int(version) || (version->u.i != 1 && version->u.i != 2))
		return false;

	if (!is_label(spv_get(t, "case")) || !is_label(spv_get(t, "family")) ||
	    !spv_is_str(spv_get(t, "oracle")) ||
	    !sp_re_fullmatch_p(STRATEGY_LEARNING_HEX, 0, spv_get_str(t, "oracle")) ||
	    !is_one_of(spv_get(t, "mode"), strategy_learning_modes()) ||
	    !is_one_of(spv_get(t, "recommendation"), strategy_learning_recommendations()) ||
	    !is_one_of(spv_get(t, "strategy"), strategy_learning_strategies()) ||
	    !spv_is_bool(spv_get(t, "passed")) ||
	    (sp_streq(spv_get_str(t, "mode"), "baseline") &&
	     !sp_streq(spv_get_str(t, "recommendation"), "none")))
		return false;

	hit = spv_get(t, "hit_action");
	actions = episode_count(episode, "actions");

	if (!spv_is_none(hit) &&
	    (!spv_is_int(hit) || hit->u.i < 1 || !spv_is_number(actions) ||
	     (double)hit->u.i > spv_as_float(actions, 0) ||
	     sp_streq(spv_get_str(t, "strategy"), "no_probe")))
		return false;

	passed = spv_get(t, "passed");

	if (!passed->u.b)
		return true;

	return !spv_is_none(hit) &&
	       sp_streq(spv_get_str(episode, "task_status"), spv_get_str(episode, "reason")) &&
	       spv_is_str(spv_get(episode, "reason")) &&
	       sp_streq(spv_get_str(episode, "reason"), "completed") &&
	       number_equals(episode_count(episode, "mutations"), 0);
}

/**
 * @brief The runs of one case under one oracle, by strategy.
 */

struct group {
	const char *case_;
	const char *oracle;
	struct sp_map *strategies; /**< strategy -> struct sp_vec * of episode dicts */
};

/**
 * @brief Orders groups by case, then by oracle.
 *
 * @param a    First struct group *.
 * @param b    Second struct group *.
 * @param ctx  Unused.
 * @return Negative, zero or positive as for strcmp().
 */

static int group_cmp(const void *a, const void *b, void *ctx)
{
	const struct group *x = static_cast<const struct group*>(a), *y = static_cast<const struct group*>(b);
	int c = strcmp(x->case_, y->case_);

	return c ? c : strcmp(x->oracle, y->oracle);
}

/**
 * @brief Orders doubles in ascending order.
 *
 * @param a    First double *.
 * @param b    Second double *.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int double_cmp(const void *a, const void *b, void *ctx)
{
	double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

/**
 * @brief Gives the median action count of passing runs.
 *
 * @param runs  Episode dicts of passing runs, at least one.
 * @return The middle value, or the mean of the two middle values.
 */

static double median_actions(const struct sp_vec *runs)
{
	struct sp_vec *values = sp_vec_new();
	size_t i, n = runs->len;

	for (i = 0; i < n; i++) {
		double *value = SP_NEW(double);

		*value = spv_as_float(episode_count(static_cast<const sp_val*>(runs->items[i]), "actions"), 0);
		sp_vec_push(values, value);
	}

	sp_vec_sort(values, double_cmp, NULL);

	if (n % 2)
		return *(double *)values->items[n / 2];

	return (*(double *)values->items[n / 2 - 1] + *(double *)values->items[n / 2]) / 2;
}

/**
 * @brief Compares two strategy results by pass rate, then by lower median cost.
 *
 * @param a  First result.
 * @param b  Second result.
 * @return Positive when a ranks higher, negative when lower, zero on a tie.
 */

static int rank_cmp(const struct strategy_learning_stats *a,
		    const struct strategy_learning_stats *b)
{
	double ra = (double)a->passed / (double)a->runs;
	double rb = (double)b->passed / (double)b->runs;

	if (ra != rb)
		return ra > rb ? 1 : -1;

	if (a->median_actions != b->median_actions)
		return a->median_actions < b->median_actions ? 1 : -1;

	return 0;
}

/**
 * @brief Compares strategies within each case of a family.
 *
 * Cost is never compared across unlike cases. Each strategy needs at least
 * one oracle-passing run; failures count in pass rates. A single pair is
 * pilot evidence, not statistical proof.
 *
 * @param episodes      List of episode dicts, newest first.
 * @param family        Family of the cases to compare.
 * @param exclude_case  Case left out; NULL excludes none.
 * @return struct strategy_learning_comparison *, ordered by case then oracle;
 *         only cases with a strict "focused" or "exploratory" winner.
 */

struct sp_vec *strategy_learning_comparisons(const sp_val *episodes, const char *family,
					     const char *exclude_case)
{
	struct sp_map *groups = sp_map_new(); /* case "\n" oracle -> struct group * */
	struct sp_map *latest_oracle = sp_map_new();
	struct sp_vec *ordered, *result = sp_vec_new();
	sp_val *e;
	size_t i, j;

	SPV_LIST_FOREACH(episodes, e) {
		sp_val *t = spv_get(e, "strategy_trial");
		const char *case_, *oracle, *strategy;
		struct group *group;
		char *key;

		if (spv_is_none(t) || !strategy_learning_valid_trial(t, e) ||
		    !sp_streq(spv_get_str(t, "family"), family) ||
		    (exclude_case && sp_streq(spv_get_str(t, "case"), exclude_case)))
			continue;

		/*
		 * Episodes come newest first: a revised protocol is not a second
		 * independent vote from the same case.
		 */

		case_ = spv_get_str(t, "case");
		oracle = static_cast<const char*>(sp_map_setdefault(latest_oracle, case_, (void *)spv_get_str(t, "oracle")));
		strategy = spv_get_str(t, "strategy");

		if (!sp_streq(spv_get_str(t, "oracle"), oracle) || sp_streq(strategy, "no_probe"))
			continue;

		key = sp_cat(case_, "\n", oracle, NULL);
		group = static_cast<struct group*>(sp_map_get(groups, key));

		if (!group) {
			group = SP_NEW(struct group);
			group->case_ = case_;
			group->oracle = oracle;
			group->strategies = sp_map_new();
			sp_map_set(groups, key, group);
		}

		sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(group->strategies, strategy, sp_vec_new())), e);
	}

	ordered = sp_map_values(groups);
	sp_vec_sort(ordered, group_cmp, NULL);

	for (i = 0; i < ordered->len; i++) {
		struct group *group = static_cast<struct group*>(ordered->items[i]);
		struct sp_map *stats = sp_map_new();
		struct strategy_learning_stats *best = NULL;
		struct strategy_learning_comparison *comparison;
		const char *name, *winner = NULL;
		void *value;
		bool tie = false;

		SP_MAP_FOREACH(group->strategies, name, value) {
			struct sp_vec *runs = static_cast<struct sp_vec*>(value), *passed = sp_vec_new();
			struct strategy_learning_stats *s;

			for (j = 0; j < runs->len; j++) {
				sp_val *trial = spv_get(static_cast<const sp_val*>(runs->items[j]), "strategy_trial");

				if (spv_get_bool(trial, "passed"))
					sp_vec_push(passed, runs->items[j]);
			}

			if (!passed->len)
				continue;

			s = SP_NEW(struct strategy_learning_stats);
			s->passed = (int64_t)passed->len;
			s->runs = (int64_t)runs->len;
			s->median_actions = median_actions(passed);
			sp_map_set(stats, name, s);
		}

		if (stats->len < 2)
			continue;

		SP_MAP_FOREACH(stats, name, value) {
			int c = best ? rank_cmp(static_cast<const struct strategy_learning_stats*>(value), best) : 1;

			if (c > 0) {
				best = static_cast<struct strategy_learning_stats*>(value);
				winner = name;
				tie = false;
			} else if (c == 0) {
				tie = true;
			}
		}

		if (tie || !(sp_streq(winner, "focused") || sp_streq(winner, "exploratory")))
			continue;

		comparison = SP_NEW(struct strategy_learning_comparison);
		comparison->case_ = group->case_;
		comparison->winner = winner;
		comparison->stats = stats;
		sp_vec_push(result, comparison);
	}

	return result;
}

/**
 * @brief Recommends a strategy for an adaptive experiment from other cases.
 *
 * @param episodes  List of episode dicts, newest first.
 * @param spec      Experiment about to run.
 * @param note      Receives the advisory note for the prompt, "" when there
 *                  is no recommendation; may be NULL.
 * @return "focused" or "exploratory" when one wins more cases, else "none".
 */

const char *strategy_learning_recommendation(const sp_val *episodes,
					     const struct experiment_spec *spec, const char **note)
{
	struct sp_vec *evidence;
	struct sp_strv *lines = sp_strv_new();
	int64_t focused = 0, exploratory = 0;
	const char *winner, *guidance;
	size_t i, shown = 0;

	if (note)
		*note = "";

	if (!sp_streq(spec->mode, "adaptive"))
		return "none";

	evidence = strategy_learning_comparisons(episodes, spec->family, spec->case_);

	for (i = 0; i < evidence->len; i++) {
		const struct strategy_learning_comparison *c = static_cast<const struct strategy_learning_comparison*>(evidence->items[i]);

		focused += sp_streq(c->winner, "focused");
		exploratory += sp_streq(c->winner, "exploratory");
	}

	if (focused == exploratory)
		return "none";

	winner = focused > exploratory ? "focused" : "exploratory";

	for (i = 0; i < evidence->len && shown < 4; i++) {
		const struct strategy_learning_comparison *c = static_cast<const struct strategy_learning_comparison*>(evidence->items[i]);
		struct sp_strv *names, *details = sp_strv_new();
		size_t j;

		if (!sp_streq(c->winner, winner))
			continue;

		shown++;
		names = sp_map_keys(c->stats);
		sp_strv_sort(names);

		for (j = 0; j < names->len; j++) {
			const struct strategy_learning_stats *s = static_cast<const struct strategy_learning_stats*>(sp_map_get(c->stats,
									     names->items[j]));

			sp_strv_push(
				details,
				sp_fmt("%s: %lld/%lld oracle passes, median %g actions on passes",
				       names->items[j], (long long)s->passed, (long long)s->runs,
				       s->median_actions));
		}

		sp_strv_push(lines, sp_fmt("- %s: %s.", c->case_, sp_join("; ", details)));
	}

	if (sp_streq(winner, "focused"))
		guidance =
			"Prefer a focused experiment. When the objective already names a build "
			"or test target, invoke that target directly after at most one or two "
			"relevant inspections if needed. Use the intended working directory "
			"explicitly instead of changing the persistent shell directory. "
			"Preserve the actual exit status, without trailing echo or output pipes. "
			"If the result answers the objective, report it; otherwise investigate "
			"the specific blocker. This is advice, not a limit on exploration.";
	else
		guidance = "Prefer inspecting the relevant project setup and dependencies "
			   "before choosing the check. Keep exploration tied to the objective "
			   "and preserve the real exit status of the final experiment.";

	if (note)
		*note = sp_cat("H8 learned strategy (pilot observations on other tasks, advisory "
			       "only):\n",
			       sp_join("\n", lines), "\n", guidance,
			       "\nThis is a transferable hypothesis, not a current verification or "
			       "permission. Use a different strategy when the current evidence "
			       "warrants it.",
			       NULL);

	return winner;
}

/**
 * @brief Lists the observed trials for the operator.
 *
 * @param episodes  List of episode dicts.
 * @return One line per valid trial under a heading, at most 32 trials;
 *         "(no H8 trials)" when there is none.
 */

char *strategy_learning_report(const sp_val *episodes)
{
	struct sp_strv *lines =
		sp_strv_of("H8 observed trials (oracle pass is not a general task verdict):", NULL);
	sp_val *e;

	SPV_LIST_FOREACH(episodes, e) {
		sp_val *t = spv_get(e, "strategy_trial");
		sp_val *version;

		if (spv_is_none(t) || !strategy_learning_valid_trial(t, e))
			continue;

		version = spv_has(t, "policy_version") ? spv_get(t, "policy_version") : spv_int(1);
		sp_strv_push(lines,
			     sp_fmt("%s %s %s oracle=%s hit=%s actions=%s model_calls=%s "
				    "advice=%s policy=v%s",
				    spv_get_str(t, "case"), spv_get_str(t, "mode"),
				    spv_get_str(t, "strategy"),
				    spv_get_bool(t, "passed") ? "PASS" : "NOT ESTABLISHED",
				    spv_to_str(spv_get(t, "hit_action")),
				    spv_to_str(episode_count(e, "actions")),
				    spv_to_str(episode_count(e, "model_calls")),
				    spv_get_str(t, "recommendation"), spv_to_str(version)));
	}

	if (lines->len <= 1)
		return sp_strdup("(no H8 trials)");

	return sp_join("\n", sp_strv_slice(lines, 0, 33));
}
