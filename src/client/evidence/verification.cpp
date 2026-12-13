/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Grounded, generation-aware verification policy.
 *
 * The policy classifies observed command and tool results. It never consumes
 * assistant claims, and successful inspection commands do not verify changes.
 */

#include <client/evidence/verification.h>

#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>

/* A lone & (not &&, nor the & of 2>&1, &> or |&) runs a list in the background. */

#define BACKGROUND "(?<![&>|])&(?![&>])"

#define UNIT                                                                              \
	"(?:^|[/ ])(?:pytest|unittest|nosetests|jest|vitest|rspec|go test|cargo test|ctest)" \
	"(?:\\s|$)"
#define INTEGRATION "\\b(?:integration|e2e|end[-_ ]to[-_ ]end)\\b"

/*
 * A build of the whole tree exercises whatever is in the tree, so it needs no
 * argument about relevance. A compiler invoked directly does: see
 * direct_invocation().
 */

#define BUILD_TREE                                                                        \
	"(?:^|[/ ])(?:make|ninja|cmake --build|cargo build|go build|mvn|gradle|"         \
	"npm run build|pnpm build|yarn build)(?:\\s|$)"

/*
 * bitbake and a project's build.sh are the build in a BitBake tree. Only as
 * the program a stage runs: `grep bitbake` and `cat build.sh` build nothing.
 */

#define BUILD_PROGRAM "(?:^|&&|\\|\\||[;|])\\s*(?:\\S*/)?(?:bitbake|build\\.sh)(?:\\s|$)"

/* A compiler invoked directly is the most basic build check there is. */

#define COMPILER "(?:^|[/ ])(?:gcc|g\\+\\+|cc|c\\+\\+|clang|clang\\+\\+)(?:\\s|$)"
#define LINT                                                                              \
	"(?:^|[/ ])(?:ruff|flake8|pylint|eslint|stylelint|shellcheck|golangci-lint)(?:\\s|$)"
#define STATIC_ANALYSIS                                                                   \
	"(?:^|[/ ])(?:mypy|pyright|tsc|clang-tidy|cppcheck|cargo check)(?:\\s|$)"
#define EXECUTION                                                                         \
	"(?:^|[;&|]\\s*)(?:python\\d*|node|ruby|perl|java|dotnet run|cargo run|go run|"  \
	"\\./[^ ]+)(?:\\s|$)"
#define QUOTED "'[^']*'|\\\"(?:\\\\.|[^\\\"\\\\])*\\\""
#define TARGETED "(?:^|[/ ])(?:diff|cmp|grep|rg)(?:\\s|$)"

/* The selector syntaxes that narrow a test run to part of the suite. */

#define TEST_SELECTOR "::|\\b-k\\s|--test\\s|test_[\\w./-]+|[\\w./-]+_test\\."

/**
 * @brief An interpreter, and the files a run of it is about.
 */

struct interpreter_language {
	const char *pattern;
	const char *extensions[8];
};

static const char *const general[] = {
	"pwd", "ls", "dir", "find", "tree", "stat", "du", "df",
	"git status", "git diff", "git log", "git show",
};

static const struct interpreter_language interpreter_languages[] = {
	{ "^python\\d*$", { ".py", ".pyi", NULL } },
	{ "^node$", { ".js", ".mjs", ".cjs", ".ts", ".tsx", ".jsx", NULL } },
	{ "^ruby$", { ".rb", NULL } },
	{ "^perl$", { ".pl", ".pm", NULL } },
	{ "^java$", { ".java", NULL } },
	{ "^cargo$", { ".rs", NULL } },
	{ "^go$", { ".go", NULL } },
	{ "^dotnet$", { ".cs", ".fs", ".vb", NULL } },
};

static const char *const category_names[] = {
	"build", /* VERIFICATION_CATEGORY_BUILD */
	"unit_test", /* VERIFICATION_CATEGORY_UNIT_TEST */
	"integration_test", /* VERIFICATION_CATEGORY_INTEGRATION_TEST */
	"lint", /* VERIFICATION_CATEGORY_LINT */
	"static_analysis", /* VERIFICATION_CATEGORY_STATIC_ANALYSIS */
	"execution", /* VERIFICATION_CATEGORY_EXECUTION */
	"targeted_inspection", /* VERIFICATION_CATEGORY_TARGETED_INSPECTION */
	"general_inspection", /* VERIFICATION_CATEGORY_GENERAL_INSPECTION */
	"unrelated", /* VERIFICATION_CATEGORY_UNRELATED */
	"unknown", /* VERIFICATION_CATEGORY_UNKNOWN */
};
static_assert(VERIFICATION_CATEGORY_BUILD == 0 && VERIFICATION_CATEGORY_UNIT_TEST == 1 &&
	      VERIFICATION_CATEGORY_INTEGRATION_TEST == 2 && VERIFICATION_CATEGORY_LINT == 3 &&
	      VERIFICATION_CATEGORY_STATIC_ANALYSIS == 4 && VERIFICATION_CATEGORY_EXECUTION == 5 &&
	      VERIFICATION_CATEGORY_TARGETED_INSPECTION == 6 &&
	      VERIFICATION_CATEGORY_GENERAL_INSPECTION == 7 &&
	      VERIFICATION_CATEGORY_UNRELATED == 8 && VERIFICATION_CATEGORY_UNKNOWN == 9,
	      "the table follows the order of its enum");

static const char *const coverage_names[] = {
	"full", /* VERIFICATION_COVERAGE_FULL */
	"partial", /* VERIFICATION_COVERAGE_PARTIAL */
	"none", /* VERIFICATION_COVERAGE_NONE */
	"unknown", /* VERIFICATION_COVERAGE_UNKNOWN */
};
static_assert(VERIFICATION_COVERAGE_FULL == 0 && VERIFICATION_COVERAGE_PARTIAL == 1 &&
	      VERIFICATION_COVERAGE_NONE == 2 && VERIFICATION_COVERAGE_UNKNOWN == 3,
	      "the table follows the order of its enum");

static const char *const status_names[] = {
	"not_required", /* COMPLETION_VERIFICATION_STATUS_NOT_REQUIRED */
	"verified", /* COMPLETION_VERIFICATION_STATUS_VERIFIED */
	"partially_verified", /* COMPLETION_VERIFICATION_STATUS_PARTIALLY_VERIFIED */
	"unverified", /* COMPLETION_VERIFICATION_STATUS_UNVERIFIED */
	"failed", /* COMPLETION_VERIFICATION_STATUS_FAILED */
};
static_assert(COMPLETION_VERIFICATION_STATUS_NOT_REQUIRED == 0 &&
	      COMPLETION_VERIFICATION_STATUS_VERIFIED == 1 &&
	      COMPLETION_VERIFICATION_STATUS_PARTIALLY_VERIFIED == 2 &&
	      COMPLETION_VERIFICATION_STATUS_UNVERIFIED == 3 &&
	      COMPLETION_VERIFICATION_STATUS_FAILED == 4,
	      "the table follows the order of its enum");

static enum verification_category direct_invocation(enum verification_category category,
						    enum verification_coverage best,
						    const char *normalized,
						    const struct sp_strv *changed_paths,
						    const struct sp_set *extensions,
						    enum verification_coverage *coverage);

static bool names_a_changed_path(const char *normalized, const struct sp_strv *changed_paths);

static bool touches_language(const struct sp_strv *changed_paths, const struct sp_set *extensions);

static const struct sp_set *execution_languages(const char *normalized);

static char *normalize(const char *command);

static bool matches_hint(const char *command, const struct sp_strv *hints);

static char *summary_of(enum verification_category category, enum verification_coverage coverage,
			enum verification_outcome outcome);

/**
 * @brief Finds a wire value in a table of names.
 *
 * @param names  The table.
 * @param count  Number of names.
 * @param value  Text to find; NULL matches nothing.
 * @return The index, or -1.
 */

static int name_index(const char *const *names, size_t count, const char *value)
{
	size_t i;

	if (!value)
		return -1;

	for (i = 0; i < count; i++) {
		if (strcmp(names[i], value) == 0)
			return (int)i;
	}

	return -1;
}

/**
 * @brief The category's wire value, e.g. "unit_test".
 *
 * @param category  Category to name.
 * @return A static string.
 */

const char *verification_category_str(enum verification_category category)
{
	return category_names[category];
}

/**
 * @brief Reads a category from its wire value.
 *
 * @param value     Text to read; NULL matches nothing.
 * @param category  Receives the category when the text names one.
 * @return false when the text names no category, and then *category is untouched.
 */

bool verification_category_parse(const char *value, enum verification_category *category)
{
	int found = name_index(category_names, SP_ARRAY_LEN(category_names), value);

	if (found < 0)
		return false;

	*category = (enum verification_category)found;

	return true;
}

/**
 * @brief The coverage's wire value, e.g. "partial".
 *
 * @param coverage  Coverage to name.
 * @return A static string.
 */

const char *verification_coverage_str(enum verification_coverage coverage)
{
	return coverage_names[coverage];
}

/**
 * @brief Reads a coverage from its wire value.
 *
 * @param value     Text to read; NULL matches nothing.
 * @param coverage  Receives the coverage when the text names one.
 * @return false when the text names no coverage, and then *coverage is untouched.
 */

bool verification_coverage_parse(const char *value, enum verification_coverage *coverage)
{
	int found = name_index(coverage_names, SP_ARRAY_LEN(coverage_names), value);

	if (found < 0)
		return false;

	*coverage = (enum verification_coverage)found;

	return true;
}

/**
 * @brief The status's wire value, e.g. "partially_verified".
 *
 * @param status  Status to name.
 * @return A static string.
 */

const char *completion_verification_status_str(enum completion_verification_status status)
{
	return status_names[status];
}

/**
 * @brief Reads a status from its wire value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param status  Receives the status when the text names one.
 * @return false when the text names no status, and then *status is untouched.
 */

bool completion_verification_status_parse(const char *value,
					  enum completion_verification_status *status)
{
	int found = name_index(status_names, SP_ARRAY_LEN(status_names), value);

	if (found < 0)
		return false;

	*status = (enum completion_verification_status)found;

	return true;
}

/**
 * @brief Gives the categories that never stand as evidence that a change works.
 *
 * An inspection, an unrelated command and a command nothing recognised all
 * observe something, but none of them observes the change: they are
 * recorded, and they never count.
 *
 * @return The shared set of wire values ("general_inspection", "unrelated",
 *         "unknown"), never modified.
 */

const struct sp_set *verification_non_verifying_categories(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("general_inspection", "unrelated", "unknown", NULL);

	return set;
}

/**
 * @brief Gives the coverages that say something about the change.
 *
 * @return The shared set of wire values ("full", "partial"), never modified.
 */

const struct sp_set *verification_meaningful_coverage(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("full", "partial", NULL);

	return set;
}

/**
 * @brief Tells whether a (category, coverage) pair says anything about the change.
 *
 * This is the module-level form, on wire values; it is what a stored
 * verification record carries. verification_evidence_proves_change() asks the
 * same question of an evidence.
 *
 * @param category  Wire value of a category.
 * @param coverage  Wire value of a coverage.
 * @return true when the category verifies and the coverage is full or partial.
 */

bool verification_evidence_proves_change_for(const char *category, const char *coverage)
{
	return !sp_set_has(verification_non_verifying_categories(), category) &&
	       sp_set_has(verification_meaningful_coverage(), coverage);
}

/**
 * @brief Creates an evidence from its required members.
 *
 * The other members take their defaults: no action, command, result
 * reference or summary, no affected path, not a project bench.
 *
 * @param verification_id      Identifier of the evidence.
 * @param category             What kind of check it was.
 * @param coverage             How much of the change it covered.
 * @param executed             Whether the check actually ran.
 * @param outcome              What it said.
 * @param mutation_generation  Generation of changes it was observed on.
 * @return The evidence.
 */

struct verification_evidence *verification_evidence_new(const char *verification_id,
							enum verification_category category,
							enum verification_coverage coverage,
							bool executed,
							enum verification_outcome outcome,
							int64_t mutation_generation)
{
	struct verification_evidence *self = SP_NEW(struct verification_evidence);

	self->verification_id = verification_id;
	self->category = category;
	self->coverage = coverage;
	self->executed = executed;
	self->outcome = outcome;
	self->mutation_generation = mutation_generation;
	self->affected_paths = sp_strv_new();

	return self;
}

/**
 * @brief Tells whether this evidence can stand as verification of the change.
 *
 * An unrecognised command that exits zero exits zero; it does not say the
 * change works. Callers that report an outcome -- a trace event, a counter,
 * a completion gate -- must ask this first.
 *
 * @param self  Evidence to judge.
 * @return true when its category verifies and its coverage is full or partial.
 */

bool verification_evidence_proves_change(const struct verification_evidence *self)
{
	return verification_evidence_proves_change_for(verification_category_str(self->category),
						       verification_coverage_str(self->coverage));
}

/**
 * @brief Creates an evaluation.
 *
 * @param status               The verdict.
 * @param mutation_generation  Generation it is about.
 * @param evidence             Records it rests on, struct verification_record *;
 *                             NULL for none.
 * @param reason               Why; NULL reads as "".
 * @return The evaluation.
 */

struct completion_evaluation *completion_evaluation_new(enum completion_verification_status status,
							int64_t mutation_generation,
							struct sp_vec *evidence,
							const char *reason)
{
	struct completion_evaluation *self = SP_NEW(struct completion_evaluation);

	self->status = status;
	self->mutation_generation = mutation_generation;
	self->evidence = evidence ? evidence : sp_vec_new();
	self->reason = reason ? reason : "";

	return self;
}

/**
 * @brief Tells whether the evaluation is a verified completion.
 *
 * @param self  Evaluation to read.
 * @return true when the status is VERIFIED.
 */

bool completion_evaluation_meaningfully_verified(const struct completion_evaluation *self)
{
	return self->status == COMPLETION_VERIFICATION_STATUS_VERIFIED;
}

/**
 * @brief Creates hints that declare nothing.
 *
 * @return The hints, with four empty lists.
 */

struct verification_hints *verification_hints_new(void)
{
	struct verification_hints *self = SP_NEW(struct verification_hints);

	self->build_commands = sp_strv_new();
	self->test_commands = sp_strv_new();
	self->lint_commands = sp_strv_new();
	self->acceptance_commands = sp_strv_new();

	return self;
}

/**
 * @brief Reads one list of commands out of a project's declaration.
 *
 * @param raw   The project's dict, or NULL.
 * @param name  Key to read.
 * @return The commands: the string itself, or the non-blank items of a list
 *         taken as text; empty for anything else.
 */

static struct sp_strv *hint_values(const sp_val *raw, const char *name)
{
	struct sp_strv *found = sp_strv_new();
	const sp_val *value = spv_get(raw, name);
	sp_val *item;

	if (spv_is_str(value)) {
		sp_strv_push(found, spv_as_str(value));

		return found;
	}

	SPV_LIST_FOREACH(value, item) {
		char *text = spv_to_str(item);

		if (!sp_empty(sp_strip(text)))
			sp_strv_push(found, text);
	}

	return found;
}

/**
 * @brief Reads the hints out of a project's declaration.
 *
 * Each of "build_commands", "test_commands", "lint_commands" and
 * "acceptance_commands" may be one string or a list; list items are taken as
 * text and the blank ones dropped. Anything else declares nothing.
 *
 * @param raw  The project's dict; NULL declares nothing.
 * @return The hints.
 */

struct verification_hints *verification_hints_from_project(const sp_val *raw)
{
	struct verification_hints *self = SP_NEW(struct verification_hints);

	self->build_commands = hint_values(raw, "build_commands");
	self->test_commands = hint_values(raw, "test_commands");
	self->lint_commands = hint_values(raw, "lint_commands");
	self->acceptance_commands = hint_values(raw, "acceptance_commands");

	return self;
}

/**
 * @brief Creates a policy.
 *
 * @param hints  The project's own commands; NULL for none.
 * @return The policy.
 */

struct verification_policy *verification_policy_new(struct verification_hints *hints)
{
	struct verification_policy *self = SP_NEW(struct verification_policy);

	self->hints = hints ? hints : verification_hints_new();

	return self;
}

/**
 * @brief Tells whether a pattern is found anywhere in a text.
 *
 * @param pattern  Pattern source.
 * @param flags    Bitwise or of SP_RE_*.
 * @param text     Subject.
 * @return true when it matches.
 */

static bool found_in(const char *pattern, int flags, const char *text)
{
	return sp_re_search(sp_re_compile(pattern, flags), text) != NULL;
}

/**
 * @brief Gives the C family: the files a compiler invoked directly is about.
 *
 * Build files sit in it because editing a Makefile and running a compiler is
 * one workflow, not two.
 *
 * @return The shared set of suffixes and file names.
 */

static const struct sp_set *c_family(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of(".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".hxx", ".s",
				".inc", ".mk", ".cmake", "makefile", "cmakelists.txt", NULL);

	return set;
}

/**
 * @brief Gives the files a program built in the tree is about.
 *
 * @return The shared set: the C family and the other compiled languages.
 */

static const struct sp_set *compiled(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_union(c_family(), sp_set_of(".rs", ".go", ".zig", ".d", ".m", ".mm",
							 ".asm", NULL));

	return set;
}

/**
 * @brief Tells whether a normalised command only looks around.
 *
 * @param normalized  Normalised command.
 * @return true when it is an inspection command, alone or with arguments.
 */

static bool general_inspection(const char *normalized)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(general); i++) {
		if (strcmp(normalized, general[i]) == 0 ||
		    sp_startswith(normalized, sp_cat(general[i], " ", NULL)))
			return true;
	}

	return false;
}

/**
 * @brief Tells what a command verifies, and how much of the change it covers.
 *
 * Project-supplied hints are consulted before the built-in patterns, so a
 * project's own build or test command always wins over a guess. A command
 * sent to the background classifies as unknown: whatever it would have
 * shown, it has not shown it yet.
 *
 * @param self           Policy.
 * @param command        Command line as it was run; NULL reads as "".
 * @param project_bench  The command is the project's bench; false by default.
 * @param changed_paths  Files changed so far; NULL for none. A compiler or an
 *                       interpreter invoked directly is judged against them.
 * @param coverage       Receives the coverage; may be NULL.
 * @return The category.
 */

enum verification_category verification_policy_classify_command(
	const struct verification_policy *self, const char *command, bool project_bench,
	const struct sp_strv *changed_paths, enum verification_coverage *coverage)
{
	const struct verification_hints *hints = self->hints;
	enum verification_coverage unused;
	char *normalized = normalize(command);

	if (!coverage)
		coverage = &unused;

	*coverage = VERIFICATION_COVERAGE_UNKNOWN;

	if (!normalized)
		return VERIFICATION_CATEGORY_UNKNOWN;

	/*
	 * A command sent to the background returns at once with the shell's
	 * 0: whatever it would have shown, it has not shown it yet.
	 */

	if (found_in(BACKGROUND, 0, command))
		return VERIFICATION_CATEGORY_UNKNOWN;

	if (project_bench || matches_hint(normalized, hints->acceptance_commands)) {
		*coverage = VERIFICATION_COVERAGE_FULL;

		return VERIFICATION_CATEGORY_INTEGRATION_TEST;
	}

	if (matches_hint(normalized, hints->test_commands)) {
		*coverage = VERIFICATION_COVERAGE_FULL;

		return VERIFICATION_CATEGORY_UNIT_TEST;
	}

	if (matches_hint(normalized, hints->build_commands)) {
		*coverage = VERIFICATION_COVERAGE_FULL;

		return VERIFICATION_CATEGORY_BUILD;
	}

	if (matches_hint(normalized, hints->lint_commands)) {
		*coverage = VERIFICATION_COVERAGE_PARTIAL;

		return VERIFICATION_CATEGORY_LINT;
	}

	/*
	 * Looking around is not verifying: these carry no coverage, which is
	 * what stops `ls` from being recorded as evidence that a change works.
	 */

	if (general_inspection(normalized)) {
		*coverage = VERIFICATION_COVERAGE_NONE;

		return VERIFICATION_CATEGORY_GENERAL_INSPECTION;
	}

	if (found_in(INTEGRATION, SP_RE_I, normalized) && found_in(UNIT, SP_RE_I, normalized)) {
		*coverage = VERIFICATION_COVERAGE_FULL;

		return VERIFICATION_CATEGORY_INTEGRATION_TEST;
	}

	/*
	 * A test run narrowed to one test proves less than the whole suite,
	 * so the selector syntaxes downgrade it to partial coverage.
	 */

	if (found_in(UNIT, SP_RE_I, normalized)) {
		*coverage = found_in(TEST_SELECTOR, 0, normalized) ? VERIFICATION_COVERAGE_PARTIAL :
								     VERIFICATION_COVERAGE_FULL;

		return VERIFICATION_CATEGORY_UNIT_TEST;
	}

	if (found_in(BUILD_TREE, SP_RE_I, normalized) ||
	    found_in(BUILD_PROGRAM, SP_RE_I, normalized)) {
		*coverage = VERIFICATION_COVERAGE_FULL;

		return VERIFICATION_CATEGORY_BUILD;
	}

	if (found_in(COMPILER, SP_RE_I, normalized))
		return direct_invocation(VERIFICATION_CATEGORY_BUILD, VERIFICATION_COVERAGE_FULL,
					 normalized, changed_paths, c_family(), coverage);

	if (found_in(LINT, SP_RE_I, normalized)) {
		*coverage = VERIFICATION_COVERAGE_PARTIAL;

		return VERIFICATION_CATEGORY_LINT;
	}

	if (found_in(STATIC_ANALYSIS, SP_RE_I, normalized)) {
		*coverage = VERIFICATION_COVERAGE_PARTIAL;

		return VERIFICATION_CATEGORY_STATIC_ANALYSIS;
	}

	/*
	 * Outside quoted text: `grep "a\|interp b" f` runs grep, and the word
	 * inside its pattern must not read as a run of that interpreter.
	 */

	if (found_in(EXECUTION, SP_RE_I,
		     normalize(sp_re_sub(sp_re_compile(QUOTED, 0), "''", command, 0))))
		return direct_invocation(VERIFICATION_CATEGORY_EXECUTION,
					 VERIFICATION_COVERAGE_PARTIAL, normalized, changed_paths,
					 execution_languages(normalized), coverage);

	/*
	 * "Targeted" means targeted at the change. A diff or a grep of
	 * something else is inspection with nothing to say about it.
	 */

	if (found_in(TARGETED, SP_RE_I, normalized)) {
		if (changed_paths && changed_paths->len &&
		    names_a_changed_path(normalized, changed_paths))
			*coverage = VERIFICATION_COVERAGE_PARTIAL;

		return VERIFICATION_CATEGORY_TARGETED_INSPECTION;
	}

	return VERIFICATION_CATEGORY_UNKNOWN;
}

/**
 * @brief Builds the evidence of an observed tool result.
 *
 * A command that was refused or never started is recorded as not run rather
 * than as a failure of the code.
 *
 * @param self           Policy.
 * @param envelope       Result of the call.
 * @param arguments      Arguments of the call, a dict; "command" is read.
 * @param state          Working state, for the changed files and the generation.
 * @param project_bench  The call is the project's bench; false by default.
 * @return The evidence; NULL, without an error, when the result proves
 *         nothing: the tool is not a command tool, or an unrecognised command
 *         failed.
 */

struct verification_evidence *verification_policy_evidence_for_tool(
	const struct verification_policy *self, struct tool_result_envelope *envelope,
	const sp_val *arguments, struct working_state *state, bool project_bench)
{
	struct verification_evidence *evidence;
	enum verification_category category;
	enum verification_coverage coverage;
	enum verification_outcome outcome;
	struct sp_set *changed;
	const char *command;
	bool executed;

	if (!sp_set_has(tool_registry_command_tools(), envelope->tool_name) && !project_bench)
		return NULL;

	command = spv_has(arguments, "command") ? spv_to_str(spv_get(arguments, "command")) : "";
	changed = sp_set_union(sp_set_union(state->modified_files, state->created_files),
			       state->deleted_files);
	category = verification_policy_classify_command(self, command, project_bench,
							sp_set_sorted(changed), &coverage);

	/*
	 * A command that was refused or never started did not observe
	 * anything, so it is recorded as not run rather than as a failure of
	 * the code.
	 */

	executed = envelope->status != TOOL_RESULT_STATUS_DENIED &&
		   envelope->status != TOOL_RESULT_STATUS_CANCELLED &&
		   envelope->status != TOOL_RESULT_STATUS_INVALID_ARGUMENTS &&
		   envelope->status != TOOL_RESULT_STATUS_UNKNOWN_TOOL;
	outcome = executed && envelope->success ? VERIFICATION_OUTCOME_PASSED :
		  executed ? VERIFICATION_OUTCOME_FAILED : VERIFICATION_OUTCOME_NOT_RUN;

	/*
	 * An unrecognised command that failed says nothing about the change:
	 * it may simply have been the wrong command.
	 */

	if (category == VERIFICATION_CATEGORY_UNKNOWN && !envelope->success)
		return NULL;

	evidence = verification_evidence_new(sp_cat("verification_", sp_uuid4_hex(), NULL), category,
					     coverage, executed, outcome,
					     state->mutation_generation);
	evidence->action_id = envelope->action_id;
	evidence->command = sp_empty(command) ? NULL : command;
	evidence->result_reference = envelope->result_reference;
	evidence->affected_paths = sp_strv_copy(envelope->affected_paths);
	evidence->project_bench = project_bench;
	evidence->summary = summary_of(category, coverage, outcome);

	return evidence;
}

/**
 * @brief Builds the evidence of a run of the project's bench.
 *
 * Always an integration test of full coverage.
 *
 * @param self              Policy.
 * @param state             Working state, for the generation.
 * @param executed          Whether the bench ran.
 * @param passed            Whether it passed; ignored when it did not run.
 * @param action_id         Action that ran it, or NULL.
 * @param result_reference  Stored result, or NULL.
 * @param summary           What to record; NULL or "" for the standard summary.
 * @return The evidence.
 */

struct verification_evidence *verification_policy_project_bench_evidence(
	const struct verification_policy *self, struct working_state *state, bool executed,
	bool passed, const char *action_id, const char *result_reference, const char *summary)
{
	enum verification_outcome outcome = !executed ? VERIFICATION_OUTCOME_NOT_RUN :
					    passed ? VERIFICATION_OUTCOME_PASSED :
						     VERIFICATION_OUTCOME_FAILED;
	struct verification_evidence *evidence =
		verification_evidence_new(sp_cat("verification_", sp_uuid4_hex(), NULL),
					  VERIFICATION_CATEGORY_INTEGRATION_TEST,
					  VERIFICATION_COVERAGE_FULL, executed, outcome,
					  state->mutation_generation);

	evidence->action_id = action_id;
	evidence->result_reference = result_reference;
	evidence->project_bench = true;
	evidence->summary = !sp_empty(summary) ?
				    summary :
				    summary_of(VERIFICATION_CATEGORY_INTEGRATION_TEST,
					       VERIFICATION_COVERAGE_FULL, outcome);

	return evidence;
}

/**
 * @brief Tells whether two verification records hold the same values.
 *
 * @param a  One record.
 * @param b  The other.
 * @return true when every member is equal.
 */

static bool same_record(const struct verification_record *a, const struct verification_record *b)
{
	return a == b ||
	       (sp_streq(a->verification_id, b->verification_id) && sp_streq(a->kind, b->kind) &&
		a->executed == b->executed && a->outcome == b->outcome &&
		sp_streq(a->action_id, b->action_id) && sp_streq(a->summary, b->summary) &&
		sp_streq(a->event_id, b->event_id) && sp_streq(a->timestamp, b->timestamp) &&
		sp_streq(a->category, b->category) && sp_streq(a->coverage, b->coverage) &&
		a->mutation_generation == b->mutation_generation &&
		sp_streq(a->result_reference, b->result_reference) &&
		sp_streq(a->command, b->command) && a->project_bench == b->project_bench);
}

/**
 * @brief Tells whether the current generation of changes is verified.
 *
 * Only evidence from this generation counts: every mutation invalidates what
 * came before it. A failure stands unless something passed after it, and
 * VERIFIED needs one passing check of full coverage; any number of partial
 * ones do not add up to it.
 *
 * @param self   Policy.
 * @param state  Working state holding the recorded verifications.
 * @return The evaluation.
 */

struct completion_evaluation *verification_policy_evaluate_completion(
	const struct verification_policy *self, struct working_state *state)
{
	int64_t generation = state->mutation_generation;
	struct sp_vec *current = sp_vec_new();
	struct sp_vec *meaningful = sp_vec_new();
	struct sp_vec *passed = sp_vec_new();
	bool any_failed = false, any_full = false;
	size_t i;

	if (generation == 0)
		return completion_evaluation_new(COMPLETION_VERIFICATION_STATUS_NOT_REQUIRED,
						 generation, NULL, "no grounded mutation");

	for (i = 0; state->verifications && i < state->verifications->len; i++) {
		struct verification_record *item =
			SP_VEC_AT(struct verification_record, state->verifications, i);

		if (item->mutation_generation != generation)
			continue;

		sp_vec_push(current, item);

		if (!verification_evidence_proves_change_for(item->category, item->coverage))
			continue;

		sp_vec_push(meaningful, item);

		if (item->outcome == VERIFICATION_OUTCOME_FAILED)
			any_failed = true;
	}

	/*
	 * A failure stands unless something passed after it: re-running a
	 * check is how a fix is demonstrated, and the later result is the
	 * current one.
	 */

	if (any_failed) {
		struct verification_record *latest =
			SP_VEC_AT(struct verification_record, meaningful, meaningful->len - 1);
		bool later_pass = false;
		size_t at = 0;

		while (!same_record(SP_VEC_AT(struct verification_record, meaningful, at), latest))
			at++;

		for (i = at + 1; i < meaningful->len; i++) {
			if (SP_VEC_AT(struct verification_record, meaningful, i)->outcome ==
			    VERIFICATION_OUTCOME_PASSED)
				later_pass = true;
		}

		if (latest->outcome == VERIFICATION_OUTCOME_FAILED && !later_pass)
			return completion_evaluation_new(COMPLETION_VERIFICATION_STATUS_FAILED,
							 generation, meaningful,
							 "latest meaningful verification failed");
	}

	for (i = 0; i < meaningful->len; i++) {
		struct verification_record *item =
			SP_VEC_AT(struct verification_record, meaningful, i);

		if (item->outcome != VERIFICATION_OUTCOME_PASSED)
			continue;

		sp_vec_push(passed, item);

		if (sp_streq(item->coverage, "full"))
			any_full = true;
	}

	/*
	 * VERIFIED needs one check of full coverage; any number of partial
	 * ones do not add up to it.
	 */

	if (any_full)
		return completion_evaluation_new(COMPLETION_VERIFICATION_STATUS_VERIFIED, generation,
						 passed, "full current-generation evidence passed");

	if (passed->len)
		return completion_evaluation_new(
			COMPLETION_VERIFICATION_STATUS_PARTIALLY_VERIFIED, generation, passed,
			"only partial current-generation evidence passed");

	return completion_evaluation_new(COMPLETION_VERIFICATION_STATUS_UNVERIFIED, generation,
					 current, "no meaningful current-generation evidence");
}

/**
 * @brief Tells how much a directly invoked tool proves about the current change.
 *
 * The best coverage is reserved for a command that names a changed file. A
 * tool that handles the kind of file that changed but names none of them may
 * have touched the change and may not: partial. A tool that handles neither
 * the files nor their language exercised something else entirely, and that
 * is not weak evidence, it is none.
 *
 * @param category       Category the command would have.
 * @param best           Coverage it would have at best.
 * @param normalized     Normalised command.
 * @param changed_paths  Files changed so far; none means nothing to be
 *                       unrelated to.
 * @param extensions     File names and suffixes the tool is about.
 * @param coverage       Receives the coverage.
 * @return The category.
 */

static enum verification_category direct_invocation(enum verification_category category,
						    enum verification_coverage best,
						    const char *normalized,
						    const struct sp_strv *changed_paths,
						    const struct sp_set *extensions,
						    enum verification_coverage *coverage)
{
	if (!changed_paths || !changed_paths->len) {
		*coverage = best;

		return category;
	}

	if (names_a_changed_path(normalized, changed_paths)) {
		*coverage = best;

		return category;
	}

	if (touches_language(changed_paths, extensions)) {
		*coverage = VERIFICATION_COVERAGE_PARTIAL;

		return category;
	}

	*coverage = VERIFICATION_COVERAGE_NONE;

	return VERIFICATION_CATEGORY_UNRELATED;
}

/**
 * @brief Tells whether a command token is one of the changed files.
 *
 * Token equality rather than substring containment: `gcc adder.c` must not
 * count as naming `add.c`, and a command mentioning `src` must not count as
 * naming everything under it.
 *
 * @param normalized     Normalised command.
 * @param changed_paths  Files changed so far.
 * @return true when a token, without its leading "./", is a changed path or
 *         its file name.
 */

static bool names_a_changed_path(const char *normalized, const struct sp_strv *changed_paths)
{
	struct sp_strv *tokens = sp_strv_unique(sp_split(normalized, NULL));
	size_t i, j;

	for (i = 0; changed_paths && i < changed_paths->len; i++) {
		char *candidate = sp_lstrip_chars(sp_lower(changed_paths->items[i]), "./");
		const char *name = sp_strv_at(sp_rsplit_n(candidate, "/", 1), -1);

		for (j = 0; j < tokens->len; j++) {
			char *token = sp_lstrip_chars(tokens->items[j], "./");

			if (sp_streq(token, candidate) || sp_streq(token, name))
				return true;
		}
	}

	return false;
}

/**
 * @brief Tells whether a changed file is of a kind a tool handles.
 *
 * @param changed_paths  Files changed so far.
 * @param extensions     File names and suffixes the tool is about.
 * @return true when one changed file's name or suffix is among them.
 */

static bool touches_language(const struct sp_strv *changed_paths, const struct sp_set *extensions)
{
	size_t i;

	for (i = 0; changed_paths && i < changed_paths->len; i++) {
		const char *name =
			sp_strv_at(sp_rsplit_n(sp_lower(changed_paths->items[i]), "/", 1), -1);
		ssize_t dot = sp_rfind(name, ".");
		const char *suffix = dot >= 0 ? name + dot : "";

		if (sp_set_has(extensions, name) || (*suffix && sp_set_has(extensions, suffix)))
			return true;
	}

	return false;
}

/**
 * @brief Gives the files the interpreter or program in a command is about.
 *
 * @param normalized  Normalised command.
 * @return The suffixes of the first interpreter named, or what a compiler
 *         produces for a program run from the tree or for anything else.
 */

static const struct sp_set *execution_languages(const char *normalized)
{
	struct sp_strv *tokens = sp_split(normalized, NULL);
	size_t i, j, k;

	for (i = 0; i < tokens->len; i++) {
		const char *token = tokens->items[i];
		const char *program;

		if (sp_startswith(token, "./"))
			return compiled();

		program = sp_strv_at(sp_rsplit_n(token, "/", 1), -1);

		for (j = 0; j < SP_ARRAY_LEN(interpreter_languages); j++) {
			const struct interpreter_language *known = &interpreter_languages[j];
			struct sp_set *extensions;

			if (!sp_re_match(sp_re_compile(known->pattern, 0), program))
				continue;

			extensions = sp_set_new();

			for (k = 0; known->extensions[k]; k++)
				sp_set_add(extensions, known->extensions[k]);

			return extensions;
		}
	}

	return compiled();
}

/**
 * @brief Gives one spelling of a command, so patterns and hints compare alike.
 *
 * Unbalanced quotes make the shell lexer refuse; whitespace splitting is a
 * good enough fallback for a classifier that only ever reads the command.
 *
 * @param command  Command line; NULL reads as "".
 * @return The words joined by one space, in lower case.
 */

static char *normalize(const char *command)
{
	struct sp_strv *words = sp_shlex_split(command ? command : "");

	if (!words) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();
		words = sp_split(command, NULL);
	}

	return sp_lower(sp_strip(sp_join(" ", words)));
}

/**
 * @brief Tells whether a command is one of the project's declared commands.
 *
 * @param command  Normalised command.
 * @param hints    Declared commands; blank ones are skipped.
 * @return true when the command is a hint or starts with one and a space.
 */

static bool matches_hint(const char *command, const struct sp_strv *hints)
{
	size_t i;

	for (i = 0; hints && i < hints->len; i++) {
		const char *hint = hints->items[i];
		char *spelled;

		if (sp_empty(sp_strip(hint)))
			continue;

		spelled = normalize(hint);

		if (sp_streq(command, spelled) || sp_startswith(command, sp_cat(spelled, " ", NULL)))
			return true;
	}

	return false;
}

/**
 * @brief Writes the one-line summary of an evidence.
 *
 * @param category  Its category.
 * @param coverage  Its coverage.
 * @param outcome   Its outcome.
 * @return "<category> <outcome> (<coverage> coverage)".
 */

static char *summary_of(enum verification_category category, enum verification_coverage coverage,
			enum verification_outcome outcome)
{
	return sp_fmt("%s %s (%s coverage)", verification_category_str(category),
		      verification_outcome_str(outcome), verification_coverage_str(coverage));
}
