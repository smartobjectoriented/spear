/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a turn changed and what shows that the change works.
 *
 * Read from the tool log and from the project's own build and test commands:
 * the verification runs, the requirement matrix, the notes an answer carries
 * when its change is unverified, and the work-order sections still open.
 */

#include <client/evidence/agent_verification.h>

#include <common/sp_hash.h>
#include <common/sp_re.h>

#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_notes.h>
#include <client/completion/verdict.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/project_build.h>
#include <client/evidence/verification.h>
#include <client/harness/safeguards/command_policy.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>
#include <client/normative/requirement_set.h>
#include <client/state/tracing.h>
#include <client/task/task_contract_integration.h>
#include <client/task/work_order.h>
#include <client/task/work_phase.h>
#include <client/task/working_state.h>

/* rag_chat appends this to a command result whose status was not zero. */

#define EXIT_CODE "\\(exit (\\d+)\\)"

/*
 * Compiling the files that were touched, and nothing else: a compiler asked
 * not to produce a program. A legitimate step on the way, and not a result.
 */

#define SYNTAX_ONLY                                                                       \
	"^\\s*(?:\\S*/)?(?:g?cc|clang|c\\+\\+|g\\+\\+|clang\\+\\+)\\b[^|;&]*"            \
	"(?:\\s-fsyntax-only\\b|\\s-c\\b)"

/*
 * What a turn says when it believes it has finished. Matched only to compare
 * it against the ledger: the prose is never the record.
 */

#define CLAIMS_DONE                                                                       \
	"\\b(?:implementation|it|this|everything|all\\s+(?:of\\s+)?(?:the\\s+)?"          \
	"(?:requirements?|clauses?|rules?))\\s+(?:is|are|now)\\s+"                        \
	"(?:complete|compliant|satisfied|done)\\b"                                        \
	"|\\bfully\\s+(?:compliant|implemented|satisfied)\\b"                             \
	"|\\ball\\s+(?:the\\s+)?requirements?\\s+(?:are\\s+)?(?:met|satisfied)\\b"        \
	"|\\bsatisfies\\s+all\\b|\\bimplementation\\s+is\\s+complete\\b"

/**
 * @brief Splits a tool log entry into its head line and its output.
 *
 * @param entry   The entry.
 * @param head    Receives the first line.
 * @param output  Receives what follows the first newline, or "".
 * @return The tool's name: the head up to its first space.
 */

static const char *split_entry(const char *entry, char **head, char **output)
{
	sp_partition(entry, "\n", head, output);

	return sp_strv_at(sp_split_n(*head, " ", 1), 0);
}

/**
 * @brief Lists the files a turn's write tools changed.
 *
 * An entry counts when it starts with the name of a write tool, names a
 * "path" in its arguments and its output starts with "OK".
 *
 * @param tool_log  Tool log of the turn: per call, a head line (the tool's
 *                  name and its JSON arguments) then the output.
 * @return The paths, first occurrences in order.
 */

struct sp_strv *agent_verification_changed_files(const struct sp_strv *tool_log)
{
	struct sp_strv *result = sp_strv_new();
	size_t i;

	for (i = 0; tool_log && i < tool_log->len; i++) {
		char *head, *output;
		const char *name = split_entry(tool_log->items[i], &head, &output);
		struct sp_match *match;

		if (!sp_strv_contains(agent_notes_write_tools(), name))
			continue;

		match = sp_re_search_p("\"path\"\\s*:\\s*\"([^\"]+)\"", 0, head);

		if (match && sp_startswith(output, "OK"))
			sp_strv_push(result, sp_match_group(match, 1));
	}

	return sp_strv_unique(result);
}

/**
 * @brief Gives the categories that establish that a change works.
 *
 * Inspection is not among them: a turn that edited files, listed a directory
 * and stopped had run something after the change and had verified nothing.
 *
 * @return The shared set of category wire values ("build", "unit_test",
 *         "integration_test", "lint", "static_analysis", "execution"), never
 *         modified. Test with verification_category_str().
 */

const struct sp_set *agent_verification_verifying(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("build", "unit_test", "integration_test", "lint", "static_analysis",
				"execution", NULL);

	return set;
}

/**
 * @brief Gives the command as it was run, not as the log's JSON spelled it.
 *
 * @param command  The command as quoted in the log.
 * @return The command with its JSON escapes resolved, or as given when they
 *         do not parse.
 */

static const char *unescaped(const char *command)
{
	sp_val *value = sp_json_loads(sp_cat("\"", command, "\"", NULL));

	if (!value) {
		if (!sp_err_is(&ValueError))
			return command;

		sp_err_clear();

		return command;
	}

	return spv_is_str(value) ? spv_as_str(value) : command;
}

/**
 * @brief Tells whether the boundary refused a command: it did not run, so it proved nothing.
 *
 * @param output  The command's output.
 * @return true when it starts, past blanks, with "ERROR" or "REFUSED".
 */

static bool refused(const char *output)
{
	char *text = sp_lstrip(output);

	return sp_startswith(text, "ERROR") || sp_startswith(text, "REFUSED");
}

/**
 * @brief Lists every command after the last write that verifies anything, and its result.
 *
 * Configuring a build is not building it, so a run counts as passed only
 * when its own output carries no failing exit code. What changed is passed
 * to the classifier, because a command that exercises none of it verifies
 * none of it.
 *
 * @param tool_log  Tool log of the turn.
 * @param policy    Classifier; NULL for the default one.
 * @return One struct agent_verification_run * per verifying command.
 */

static struct sp_vec *verification_runs(const struct sp_strv *tool_log,
					const struct verification_policy *policy)
{
	struct sp_strv *changed = agent_verification_changed_files(tool_log);
	struct sp_vec *runs = sp_vec_new();
	int64_t last_change = -1;
	size_t i;

	if (!policy)
		policy = verification_policy_new(NULL);

	for (i = 0; tool_log && i < tool_log->len; i++) {
		char *head, *output;
		const char *name = split_entry(tool_log->items[i], &head, &output);

		if (sp_strv_contains(agent_notes_write_tools(), name) &&
		    sp_startswith(output, "OK")) {
			last_change = (int64_t)i;
			runs = sp_vec_new();
		} else if (sp_set_has(tool_registry_command_tools(), name) && last_change >= 0) {
			struct sp_match *found;
			const char *command;
			enum verification_category category;

			/*
			 * The command itself, not the JSON around it: the
			 * classifier anchors on the start of the string.
			 */

			found = sp_re_search_p("\"command\"\\s*:\\s*\"(.*)\"\\s*\\}?\\s*$", 0, head);
			command = found ? unescaped(sp_match_group(found, 1)) : "";

			/*
			 * A here-document body is data the command writes, not
			 * commands it runs.
			 */

			category = verification_policy_classify_command(
				policy, command_policy_strip_heredoc_bodies(command), false,
				changed, NULL);

			if (sp_set_has(agent_verification_verifying(),
				       verification_category_str(category))) {
				struct agent_verification_run *run =
					SP_NEW(struct agent_verification_run);
				const char *code = sp_match_group(sp_re_search_p(EXIT_CODE, 0, output),
								  1);

				run->command = command;
				run->passed = !refused(output) && (!code || sp_streq(code, "0"));
				sp_vec_push(runs, run);
			}
		}
	}

	return runs;
}

/**
 * @brief Tells whether the turn changed a file and ran nothing at all after it.
 *
 * Deliberately loose: this drives the mid-turn nudge, and a turn that ran
 * something has at least been pointed at the question. What that something
 * established is settled at the end, by
 * agent_verification_unverified_write_note().
 *
 * @param tool_log  Tool log of the turn.
 * @return true when a write succeeded and no command tool ran after the last one.
 */

bool agent_verification_unverified_change(const struct sp_strv *tool_log)
{
	int64_t last_change = -1;
	bool ran_after = false;
	size_t i;

	for (i = 0; tool_log && i < tool_log->len; i++) {
		char *head, *output;
		const char *name = split_entry(tool_log->items[i], &head, &output);

		if (sp_strv_contains(agent_notes_write_tools(), name) &&
		    sp_startswith(output, "OK")) {
			last_change = (int64_t)i;
			ran_after = false;
		} else if (sp_set_has(tool_registry_command_tools(), name) && last_change >= 0) {
			ran_after = true;
		}
	}

	return last_change >= 0 && !ran_after;
}

/**
 * @brief Tells whether every verification the turn ran was a compile of loose files.
 *
 * Such a command is a compiler asked not to produce a program: it links
 * nothing, runs nothing, and says nothing about the program the change was
 * made to.
 *
 * @param runs  The runs, struct agent_verification_run *; NULL for none.
 * @return false for no run, or when one of them is anything else.
 */

bool agent_verification_syntax_only_verification(const struct sp_vec *runs)
{
	size_t i;

	if (!runs || !runs->len)
		return false;

	for (i = 0; i < runs->len; i++) {
		const struct agent_verification_run *run = static_cast<const struct agent_verification_run*>(runs->items[i]);

		if (!sp_re_search_p(SYNTAX_ONLY, SP_RE_I, run->command))
			return false;
	}

	return true;
}

/**
 * @brief Gives how a disposition reads in the closing table.
 *
 * @param disposition  Its wire spelling.
 * @return The label, or the spelling itself when it has none.
 */

static const char *disposition_label(const char *disposition)
{
	static const char *const labels[][2] = {
		{ "satisfied_already", "already satisfied" },
		{ "change_planned", "CHANGE PLANNED, NOT MADE" },
		{ "change_implemented", "changed" },
		{ "explicitly_out_of_scope", "out of scope" },
		{ "undetermined", "UNDETERMINED" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(labels); i++) {
		if (sp_streq(labels[i][0], disposition))
			return labels[i][1];
	}

	return disposition;
}

/**
 * @brief Lists the requirements explicitly excluded from the supported profile.
 *
 * @param requirements  The set.
 * @return Vector of struct requirement *, in item order.
 */

static struct sp_vec *out_of_scope(const struct requirement_set *requirements)
{
	const char *excluded = disposition_str(DISPOSITION_EXPLICITLY_OUT_OF_SCOPE);
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < requirements->items->len; i++) {
		struct requirement *item = static_cast<struct requirement*>(requirements->items->items[i]);

		if (sp_streq(item->disposition, excluded))
			sp_vec_push(found, item);
	}

	return found;
}

/**
 * @brief Tells whether a ledger carries any requirement in scope.
 *
 * @param phase  The ledger; may be NULL.
 * @return The requirement set, or NULL when there is nothing to report.
 */

static struct requirement_set *carried(struct work_phase_ledger *phase)
{
	if (!phase || !phase->requirements || !requirement_set_len(phase->requirements))
		return NULL;

	return phase->requirements;
}

/**
 * @brief Gives the turn's status in the requirement ledger's own words.
 *
 * Three readings and no fourth: there is work left, everything reviewed is
 * closed with stated exclusions, or everything reviewed is closed and
 * validated.
 *
 * @param phase  The turn's lifecycle ledger; may be NULL.
 * @return "" when no requirement is carried, else "implementation work
 *         incomplete", "supported profile validated, with exclusions" or
 *         "reviewed requirements satisfied"; NULL with a pending error on
 *         failure.
 */

const char *agent_verification_requirement_status(struct work_phase_ledger *phase)
{
	struct requirement_set *requirements = carried(phase);

	if (!requirements)
		return "";

	if (requirement_set_open_items(requirements)->len ||
	    work_phase_ledger_unvalidated_requirements(phase)->len)
		return "implementation work incomplete";

	if (out_of_scope(requirements)->len)
		return "supported profile validated, with exclusions";

	return "reviewed requirements satisfied";
}

/**
 * @brief Joins the printed keys of requirements.
 *
 * @param items  Vector of struct requirement *.
 * @param limit  How many to take; SIZE_MAX for all.
 * @param sep    Separator.
 * @param with_origin  Writes "key (origin)" instead of the key alone.
 * @return The joined keys.
 */

static char *joined_keys(const struct sp_vec *items, size_t limit, const char *sep,
			 bool with_origin)
{
	struct sp_strv *keys = sp_strv_new();
	size_t i;

	for (i = 0; i < items->len && i < limit; i++) {
		const struct requirement *item = static_cast<const struct requirement*>(items->items[i]);

		sp_strv_push(keys, with_origin ? sp_fmt("%s (%s)", item->key, item->origin) :
						 item->key);
	}

	return sp_join(sep, keys);
}

/**
 * @brief Writes the canonical record: one line per requirement, and one status.
 *
 * Built from the ledger rather than from the answer, and printed whether the
 * news is good or bad. When the answer claims completion over a ledger that
 * says otherwise, the record contradicts it by name.
 *
 * @param phase   The turn's lifecycle ledger; may be NULL.
 * @param answer  The turn's answer, searched for a claim of completion;
 *                NULL reads as "".
 * @return The note, starting with two newlines, or "" when no requirement is
 *         carried; NULL with a pending error on failure.
 */

const char *agent_verification_requirement_matrix_note(struct work_phase_ledger *phase,
						       const char *answer)
{
	struct requirement_set *requirements = carried(phase);
	struct sp_strv *lines = sp_strv_new();
	struct sp_set *unvalidated = sp_set_new();
	struct sp_vec *unproven, *unfinished, *carried_only, *excluded;
	const char *status;
	sp_val *gaps;
	size_t i;

	if (!requirements)
		return "";

	sp_strv_push(lines, "");
	sp_strv_push(lines, "");
	sp_strv_push(lines, sp_fmt("REQUIREMENT MATRIX — %zu requirement(s) carried from the "
				   "previous turn. This is the record; any summary above that "
				   "disagrees with it is wrong.",
				   requirement_set_len(requirements)));

	unproven = work_phase_ledger_unvalidated_requirements(phase);

	for (i = 0; i < unproven->len; i++)
		sp_set_add(unvalidated, ((struct requirement *)unproven->items[i])->key);

	for (i = 0; i < requirements->items->len; i++) {
		struct requirement *item = static_cast<struct requirement*>(requirements->items->items[i]);
		const char *label = disposition_label(item->disposition);
		const char *where = !sp_empty(item->source_id) ? item->source_id :
				    !sp_empty(item->section)   ? item->section :
								 "—";
		int64_t said = requirement_set_stated_revisions(requirements, item);
		struct sp_buf *line = sp_buf_new();

		if (sp_set_has(unvalidated, item->key))
			label = sp_cat(label, ", NOT VALIDATED", NULL);

		sp_buf_addf(line, "- %s [%s] — %s", item->key, where, label);

		if (said > 1)
			sp_buf_addf(line, " (revised %lldx)", (long long)said);

		if (!sp_empty(item->trigger))
			sp_buf_addf(line, " | condition: %s", sp_cpslice(item->trigger, 0, 90));

		if (!sp_empty(item->note))
			sp_buf_addf(line, ": %s", sp_cpslice(item->note, 0, 120));

		sp_strv_push(lines, sp_buf_str(line));
	}

	unfinished = requirement_set_open_items(requirements);
	status = agent_verification_requirement_status(phase);

	if (unfinished->len) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_fmt("%zu of them are not closed: %s. This turn is not "
					   "finished.",
					   unfinished->len, joined_keys(unfinished, SIZE_MAX, ", ",
									false)));
	}

	if (sp_set_len(unvalidated)) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_fmt("%zu changed requirement(s) have no test that reaches "
					   "the changed path: %s. A suite that passed without "
					   "exercising them proves nothing about them.",
					   sp_set_len(unvalidated),
					   sp_join(", ", sp_set_sorted(unvalidated))));
	}

	carried_only = requirement_set_excluded(requirements);

	if (carried_only->len) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_fmt("Also retrieved and NOT in scope for this turn (%zu), "
					   "recorded so the choice is visible: %s",
					   carried_only->len,
					   joined_keys(carried_only, 8, ", ", true)));
	}

	gaps = work_phase_ledger_branch_gaps(phase);

	if (spv_len(gaps)) {
		struct sp_strv *keys = sp_strv_sorted(spv_keys(gaps));
		struct sp_strv *shown = sp_strv_new();

		for (i = 0; i < keys->len && i < 6; i++)
			sp_strv_push(shown, sp_fmt("%s — %s", keys->items[i],
						   spv_to_str(spv_get(gaps, keys->items[i]))));

		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_fmt("Tested on one side of the condition only: %s. An "
					   "implementation can pass these and still ignore the "
					   "condition.",
					   sp_join("; ", shown)));
	}

	excluded = out_of_scope(requirements);

	if (excluded->len) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_fmt("Explicitly excluded from the supported profile: %s. The "
					   "result is not compliance with the whole document and "
					   "must not be reported as such.",
					   joined_keys(excluded, SIZE_MAX, ", ", false)));
	}

	sp_strv_push(lines, "");
	sp_strv_push(lines, sp_fmt("STATUS (from the ledger): %s.", status));

	if ((unfinished->len || sp_set_len(unvalidated)) &&
	    sp_re_search_p(CLAIMS_DONE, SP_RE_I, answer ? answer : "")) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, "The answer above claims this work is complete. The ledger "
				    "says it is not, and the ledger is what was measured: take the "
				    "matrix, not the claim.");
	}

	return sp_join("\n", lines);
}

/**
 * @brief Lists the files the turn changed.
 *
 * From the agent core's structured evidence when the turn ran there, from
 * the tool log otherwise.
 *
 * @param context   Task the turn belongs to.
 * @param tool_log  Tool log of the turn.
 * @return The paths; NULL with a pending error on failure.
 */

struct sp_strv *agent_verification_turn_changed_files(struct agent_context *context,
						      const struct sp_strv *tool_log)
{
	if (context->core_evidence)
		return verdict_changed_files(context->core_evidence);

	return agent_verification_changed_files(tool_log);
}

/**
 * @brief Gives what to append when a turn changed files and never showed they work.
 *
 * The last word on a writing turn is deterministic and comes from the tool
 * log: what changed, whether anything verified it, and what that
 * verification said. It applies on every exit path, the budget's included.
 *
 * @param tool_log          Tool log of the turn.
 * @param project_runs      The harness's own runs of the project's commands,
 *                          struct agent_verification_project_run *; NULL for none.
 * @param project_commands  How the tree builds and tests itself; may be NULL.
 * @return The note, starting with two newlines, or "" when the log names no
 *         changed file or the change stands verified.
 */

const char *agent_verification_unverified_write_note(const struct sp_strv *tool_log,
						     const struct sp_vec *project_runs,
						     struct project_commands *project_commands)
{
	/*
	 * Anchored on files the log actually names: a mutation this cannot
	 * name is one it cannot describe either.
	 */

	struct sp_strv *changed = agent_verification_changed_files(tool_log);

	if (!changed->len)
		return "";

	return agent_verification_write_note(changed, verification_runs(tool_log, NULL),
					     project_runs, project_commands);
}

/**
 * @brief The same note, on facts already established.
 *
 * Stays quiet when the harness ran one of the project's commands to a pass
 * or a failure: that outcome is reported elsewhere, in its own words. Order
 * decides otherwise: what stands is the last verification to run.
 *
 * @param changed           Files that changed.
 * @param runs              Verification runs after the last change,
 *                          struct agent_verification_run *; NULL for none.
 * @param project_runs      struct agent_verification_project_run *; NULL for none.
 * @param project_commands  How the tree builds and tests itself; may be NULL.
 * @return The note, starting with two newlines, or "".
 */

const char *agent_verification_write_note(const struct sp_strv *changed,
					  const struct sp_vec *runs,
					  const struct sp_vec *project_runs,
					  struct project_commands *project_commands)
{
	const struct agent_verification_run *last;
	char *files;
	size_t i;

	/*
	 * The harness's own run of the project's commands counts too, and a
	 * command that failed is reported elsewhere in its own words, so this
	 * note stays quiet rather than saying the same thing less precisely.
	 */

	for (i = 0; project_runs && i < project_runs->len; i++) {
		const struct agent_verification_project_run *run = static_cast<const struct agent_verification_project_run*>(project_runs->items[i]);

		if (sp_streq(run->status, "passed") || sp_streq(run->status, "failed"))
			return "";
	}

	files = sp_join(", ", changed);

	if (!runs || !runs->len)
		return sp_fmt("\n\n⚠ UNVERIFIED: %s changed, and nothing was run afterwards that "
			      "could show the change works — no build, no test, no lint. Treat the "
			      "change above as unverified.",
			      files);

	/*
	 * Order decides: what stands is the last verification, and a failure
	 * still counts when nothing after it passed.
	 */

	last = static_cast<const struct agent_verification_run*>(runs->items[runs->len - 1]);

	if (last->passed) {
		/*
		 * A compile of the files that were touched is not a
		 * verification of the program they belong to, when the tree
		 * declares what one would be. Reported rather than demanded.
		 */

		struct sp_strv *declared = project_commands ?
						   project_commands_verifies(project_commands) :
						   sp_strv_new();

		if (declared->len && agent_verification_syntax_only_verification(runs))
			return sp_fmt("\n\n⚠ UNVERIFIED: %s changed, and the only thing run "
				      "afterwards compiled the files in isolation. That is not the "
				      "project's own verification: `%s` was never run, so the change "
				      "above is unproven at the level the project tests itself.",
				      files, sp_cpslice(sp_strv_at(declared, -1), 0, 120));

		return "";
	}

	return sp_fmt("\n\n⚠ UNVERIFIED: %s changed, and the last verification to run did not "
		      "pass: `%s`. The change above is not shown to work as written.",
		      files, sp_cpslice(last->command, 0, 120));
}

/**
 * @brief Writes the message that sends a turn back to verify its change.
 *
 * @param tool_log  Tool log of the turn.
 * @return The message, naming the changed files or "a file".
 */

char *agent_verification_verify_demand(const struct sp_strv *tool_log)
{
	char *files = sp_join(", ", agent_verification_changed_files(tool_log));

	return sp_fmt("You changed %s and ran nothing afterwards, so nothing shows the change "
		      "works. Verify it now with bash: build it, and run it if it can run here — "
		      "including the cases that could reasonably fail, not only the one the user "
		      "named. Then conclude, naming what you actually observed. If it genuinely "
		      "cannot be built or run here, say that plainly instead of reporting it as "
		      "working.",
		      sp_empty(files) ? "a file" : files);
}

/**
 * @brief Gives the completion states a turn may still be argued out of.
 *
 * Either nothing covered the change, or what covered it did not pass.
 *
 * @return The shared set of status wire values ("unverified",
 *         "partially_verified", "failed"), never modified. Test with
 *         completion_verification_status_str().
 */

const struct sp_set *agent_verification_needs_verification(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("unverified", "partially_verified", "failed", NULL);

	return set;
}

/**
 * @brief Maps the status of a project run to a verification outcome.
 *
 * @param status  "passed", "failed" or anything else.
 * @return The outcome; not run for an unknown status.
 */

static enum verification_outcome project_outcome(const char *status)
{
	if (sp_streq(status, "passed"))
		return VERIFICATION_OUTCOME_PASSED;

	if (sp_streq(status, "failed"))
		return VERIFICATION_OUTCOME_FAILED;

	return VERIFICATION_OUTCOME_NOT_RUN;
}

/**
 * @brief Records what the project's own build and tests said about this turn.
 *
 * Full coverage, because these are the commands the project declared as its
 * verification. A run that could not be performed is recorded as not run,
 * which is not a pass. Recorded once per generation of changes, and not at
 * all when the commands are not the project's declared ones or the turn has
 * already ended.
 *
 * @param context   Task the runs belong to.
 * @param commands  How the tree builds and tests itself; may be NULL.
 * @param runs      struct agent_verification_project_run *; NULL for none.
 * @return 0, or -1 with a pending error when the state refused a record.
 */

int agent_verification_record_project_verification(struct agent_context *context,
						   struct project_commands *commands,
						   const struct sp_vec *runs)
{
	struct working_state *state = context->working_state;
	size_t i;

	if (!runs || !runs->len || !commands || !project_commands_configured(commands))
		return 0;

	if (!context->verification_policy || !state)
		return 0;

	/*
	 * A turn that has already ended accepts no further state events. The
	 * verification still happened; there is no longer a completion for it
	 * to settle.
	 */

	if (state->terminal_status != TERMINAL_STATUS_RUNNING)
		return 0;

	/*
	 * Recorded once per generation, like the run itself: the completion
	 * gate and the end of the turn both ask, and the working state must
	 * not carry it twice.
	 */

	if (spv_is_int(context->project_verification_recorded) &&
	    spv_as_int(context->project_verification_recorded, 0) == state->mutation_generation)
		return 0;

	context->project_verification_recorded = spv_int(state->mutation_generation);

	for (i = 0; i < runs->len; i++) {
		const struct agent_verification_project_run *run = static_cast<const struct agent_verification_project_run*>(runs->items[i]);
		const char *kind = project_build_kind(run->command);
		struct verification_evidence *evidence = verification_evidence_new(
			sp_cat("verification_", sp_uuid4_hex(), NULL),
			sp_streq(kind, "test") ? VERIFICATION_CATEGORY_UNIT_TEST :
						 VERIFICATION_CATEGORY_BUILD,
			VERIFICATION_COVERAGE_FULL, !sp_streq(run->status, "not_run"),
			project_outcome(run->status), state->mutation_generation);
		char *summary = sp_fmt("project %s %s", kind, run->status);

		if (!sp_empty(run->output))
			summary = sp_fmt("%s: %s", summary,
					 sp_cpslice(sp_strv_at(sp_splitlines(run->output, false), 0),
						    0, 120));

		evidence->action_id = tracing_new_action_id("project_verify");
		evidence->command = run->command;
		evidence->summary = summary;

		if (recording_mixin_record_verification(context, evidence) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Builds one run of a project command.
 *
 * @param command  The command.
 * @param status   "passed", "failed" or "not_run".
 * @param output   What went wrong, or "".
 * @return The run.
 */

static struct agent_verification_project_run *project_run(const char *command, const char *status,
							  const char *output)
{
	struct agent_verification_project_run *run = SP_NEW(struct agent_verification_project_run);

	run->command = command;
	run->status = status;
	run->output = output ? output : "";

	return run;
}

/**
 * @brief Runs the project's own verification, once per generation of changes.
 *
 * Nothing can have changed between two calls at the same generation, so the
 * first answer is kept on the context until something is written. The
 * commands run in order through the context's confined verifier and stop at
 * the first that does not pass; without a verifier nothing is run and the
 * command is reported "not_run". The lifecycle ledger, when engaged, is told
 * each outcome.
 *
 * @param context   Task whose tree is verified.
 * @param tool_log  Tool log of the turn.
 * @return One struct agent_verification_project_run * per command; empty
 *         when the turn changed nothing, the tree declares no command or
 *         lacks what its build requires; NULL with a pending error on failure.
 */

struct sp_vec *agent_verification_project_build_runs(struct agent_context *context,
						      const struct sp_strv *tool_log)
{
	struct project_commands *commands = context->project_commands;
	const char *root = !sp_empty(context->project_root) ? context->project_root : ".";
	struct work_phase_ledger *phase = context->work_phase;
	struct sp_strv *changed, *verifies;
	struct sp_vec *runs;
	sp_val *generation;
	sp_val *cached = context->project_verification;
	size_t i;

	/*
	 * A coding turn's source epoch also counts what its commands wrote,
	 * which the working state's generation does not see.
	 */

	if (!commands)
		return sp_vec_new();

	changed = agent_verification_turn_changed_files(context, tool_log);

	if (!changed)
		return NULL;

	if (!changed->len && !(context->core_source_changed && context->core_source_changed->len))
		return sp_vec_new();

	/*
	 * A tree without what the build needs cannot be judged by it: running
	 * the command only reports the absence.
	 */

	if (project_commands_missing(commands, root)->len)
		return sp_vec_new();

	generation = spv_list_of(2,
				 spv_int(context->working_state ?
						 context->working_state->mutation_generation :
						 0),
				 context->core_source_epoch);

	if (spv_is_list(cached) && spv_eq(spv_at(cached, 0), generation))
		return static_cast<struct sp_vec*>(spv_as_ptr(spv_at(cached, 1)));

	runs = sp_vec_new();
	verifies = project_commands_verifies(commands);

	for (i = 0; i < verifies->len; i++) {
		const char *command = verifies->items[i];
		const char *status, *output = "";

		/*
		 * A declared task contract replaces the auto-probed generic
		 * checks; configured project commands are never suppressed.
		 */

		if (task_contract_integration_should_suppress_generic_check(context, command))
			continue;

		/* Already taken, at this exact state, with a pass. */

		if (phase && phase->engaged && work_phase_ledger_already_validated(phase, command)) {
			sp_vec_push(runs, project_run(command, "passed", ""));
			continue;
		}

		if (context->project_verifier) {
			status = context->project_verifier(context->project_verifier_ctx, command,
							   &output);

			if (!status)
				return NULL;
		} else {
			/*
			 * No verifier: the caller has no execution boundary to
			 * offer, so nothing is run rather than run somewhere
			 * unexamined.
			 */

			status = "not_run";
			output = "no confined runner for project verification";
		}

		sp_vec_push(runs, project_run(command, status, output));

		/* The commands are ordered: the tests do not run against a tree that did not build. */

		if (!sp_streq(status, "passed"))
			break;
	}

	/*
	 * The lifecycle's test phase is about the project's own verification,
	 * and this is where it happens, once per generation, for every caller.
	 */

	if (phase && phase->engaged) {
		for (i = 0; i < runs->len; i++) {
			const struct agent_verification_project_run *run = static_cast<const struct agent_verification_project_run*>(runs->items[i]);

			work_phase_ledger_note_validation(phase, run->command, run->status, NULL);
		}
	}

	context->project_verification = spv_list_of(2, generation, spv_ptr(runs, "sp_vec"));

	return runs;
}

/**
 * @brief Finds the first of the project's own commands that did not pass.
 *
 * @param context   Task whose tree is verified.
 * @param tool_log  Tool log of the turn.
 * @param command   Receives the command, or "" when all passed.
 * @param output    Receives its output, or "".
 * @return 0, or -1 with a pending error.
 */

int agent_verification_project_build_gap(struct agent_context *context,
					 const struct sp_strv *tool_log, const char **command,
					 const char **output)
{
	struct sp_vec *runs = agent_verification_project_build_runs(context, tool_log);
	size_t i;

	*command = "";
	*output = "";

	if (!runs)
		return -1;

	for (i = 0; i < runs->len; i++) {
		const struct agent_verification_project_run *run = static_cast<const struct agent_verification_project_run*>(runs->items[i]);

		if (!sp_streq(run->status, "passed")) {
			*command = run->command;
			*output = run->output;

			return 0;
		}
	}

	return 0;
}

/**
 * @brief Tells whether the user asked for the code to change and nothing changed.
 *
 * False as soon as the turn modified something or called a write tool at
 * all. The request is the user's own words, and the evidence is the tool
 * log: neither is a guess about intent.
 *
 * @param question    The user's request; NULL reads as "".
 * @param tool_log    Tool log of the turn.
 * @param did_modify  The turn is already known to have modified a file.
 * @param is_write    The turn's decided answer to "is this a write request",
 *                    a bool; NULL falls back to the request pattern alone.
 * @return true when a change was asked for and none was attempted.
 */

bool agent_verification_asked_to_write_and_did_not(const char *question,
						   const struct sp_strv *tool_log,
						   bool did_modify, const sp_val *is_write)
{
	size_t i;

	if (did_modify || agent_verification_changed_files(tool_log)->len)
		return false;

	for (i = 0; tool_log && i < tool_log->len; i++) {
		if (sp_strv_contains(agent_notes_write_tools(),
				     sp_strv_at(sp_split_n(tool_log->items[i], " ", 1), 0)))
			return false;
	}

	/*
	 * The turn's decided answer, when there is one; the pattern alone is
	 * only the fallback for callers with no context to decide from.
	 */

	return is_write ? spv_truthy(is_write) : agent_notes_is_write_request(question ? question : "");
}

/**
 * @brief What an acceptance check needs to run through the tool executor.
 */

struct acceptance_run {
	struct agent_context *context;
	sp_val *cache;		/**< The turn's execution cache. */
	sp_val *outputs;	/**< Check -> what it printed, for the failing ones. */
};

/**
 * @brief Gives a stable number for a command, to name its tool call.
 *
 * @param command  The command.
 * @return A number below 10^8.
 */

static uint64_t command_number(const char *command)
{
	uint64_t hash = 1469598103934665603ULL;
	const unsigned char *p;

	for (p = (const unsigned char *)command; *p; p++)
		hash = (hash ^ *p) * 1099511628211ULL;

	return hash % 100000000ULL;
}

/**
 * @brief Runs one acceptance check through the context's tool executor.
 *
 * A check that raised is a check that did not pass. What a failing check
 * printed is kept: told only that a section failed, a turn cannot see the
 * number that says what the fix is.
 *
 * @param ctx      A struct acceptance_run *.
 * @param command  The check's shell command.
 * @return true when it succeeded and did not report a non-zero exit.
 */

static bool run_acceptance(void *ctx, const char *command)
{
	struct acceptance_run *run = static_cast<struct acceptance_run*>(ctx);
	struct agent_context *context = run->context;
	struct tool_result_envelope *envelope = NULL;
	const char *text, *code;
	bool ok;

	if (context->tool_executor)
		envelope = context->tool_executor(
			context->tool_executor_ctx, context,
			sp_fmt("acceptance-%llu", (unsigned long long)command_number(command)), "bash",
			spv_dict_of("command", spv_str(command), NULL), run->cache);

	if (!envelope) {
		if (context->tool_executor && !sp_err_is(&Exception))
			return false;

		sp_err_clear();

		return false;
	}

	text = envelope->text ? envelope->text : "";
	code = sp_match_group(sp_re_search_p(EXIT_CODE, 0, text), 1);
	ok = envelope->success && (!code || sp_streq(code, "0"));

	if (!ok)
		spv_set_str(run->outputs, command,
			    sp_cpslice(sp_join(" ", sp_split(text, NULL)), 0, 200));

	return ok;
}

/**
 * @brief Finds the work order's sections this turn has not finished.
 *
 * An order that supplies acceptance checks is judged by running them through
 * the context's tool executor; each unmet section then carries the "output"
 * its check printed. One that supplies none falls back to the files the turn
 * changed.
 *
 * @param context   Task whose conversation holds the order.
 * @param tool_log  Tool log of the turn.
 * @param cache     The turn's execution cache, a dict handed to the executor.
 * @param order     Receives the order's text, or "" when there is none.
 * @param missing   Receives the unfinished sections, a list of dicts.
 * @return 0, or -1 with a pending error.
 */

int agent_verification_work_order_gap(struct agent_context *context,
				      const struct sp_strv *tool_log, sp_val *cache,
				      const char **order, sp_val **missing)
{
	struct acceptance_run run = { context, cache, spv_dict() };
	const char *text = work_order_find(context->conversation);
	sp_val *checks;
	sp_val *item;

	*order = "";
	*missing = spv_list();

	if (sp_empty(text))
		return 0;

	*order = text;
	checks = work_order_acceptance(text);

	if (!spv_len(checks)) {
		*missing = work_order_unaddressed(text, agent_verification_changed_files(tool_log));

		return 0;
	}

	*missing = work_order_unmet(text, run_acceptance, &run);

	if (!*missing) {
		*missing = spv_list();

		return -1;
	}

	SPV_LIST_FOREACH(*missing, item)
		spv_set_str(item, "output", spv_str_or(spv_get(run.outputs,
							       spv_get_str(item, "check")), ""));

	return 0;
}
