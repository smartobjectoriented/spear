/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The project's own checks: its bench, build verification, normative check.
 *
 * They exercise code the model has just written, so they run where the
 * model's own commands run: in the sandbox, under their own time limit.
 */

#ifndef CLI_PROJECT_CHECKS_H
#define CLI_PROJECT_CHECKS_H

#include <common/sp.h>

class AgentContext;
class CancellationToken;
class CheckRun;
class ToolRuntimeCommandRunner;

/**
 * @brief Gives the directory that holds the acceptance benches.
 *
 * Benches belong to the harness, not to the trees they judge: a bench a
 * project owns is a bench the assistant can edit. Resolved on first use from
 * SPEAR_BENCH_DIR, else the shipped `benches` resource directory.
 *
 * @return The directory's path.
 */

const char *project_checks_bench_dir(void);

/**
 * @brief Gives the acceptance command the session's project declares.
 *
 * @return The "bench" entry of the project's declaration as it is written
 *         there, or NULL when there is none: test sp_err() to tell that from
 *         a failure to load the declarations.
 */

sp_val *project_checks_project_bench(void);

/**
 * @brief Reads one declared command, several, or none as a list.
 *
 * @param value  A string, a list (each item taken as its text), or anything else.
 * @return The commands; empty for anything that is neither a string nor a list.
 */

Strv *project_checks_as_list(const sp_val *value);

/**
 * @brief Resolves the declared bench to something runnable.
 *
 * A bare name that exists in the bench directory becomes its absolute path;
 * anything else is passed through as a shell command.
 *
 * @return The command, or NULL when the project declares no bench: test
 *         sp_err() to tell that from a failure.
 * @exception TypeError when the declaration is neither empty nor a string.
 */

char *project_checks_bench_command(void);

/**
 * @brief Gives the time limit of a project verification, in seconds.
 *
 * SPEAR_PROJECT_VERIFY_TIMEOUT, else 900: a build is minutes, not the seconds
 * a tool call gets.
 *
 * @return The limit; 0 with a pending error on the first call when the
 *         variable is not an integer.
 * @exception ValueError when SPEAR_PROJECT_VERIFY_TIMEOUT is not an integer.
 */

int64_t project_checks_project_verify_timeout(void);

/**
 * @brief Tells whether a `tests/` package may be taken as how the tree is tested.
 *
 * Off for real trees, which say how they are verified; on for the benchmark
 * fixtures (SPEAR_INFER_TEST_COMMAND set to 1, true, yes or on).
 *
 * @return The setting.
 */

bool project_checks_infer_test_command(void);

/**
 * @brief Gives the command runner of the project's verifications.
 *
 * Its own runner because its own ceiling: the sandbox and the runner both
 * carry project_checks_project_verify_timeout(). Built on first use.
 *
 * @return The runner; NULL with a pending error.
 */

ToolRuntimeCommandRunner *project_checks_project_verify_runner(void);

/**
 * @brief Tells whether the operator accepted running verifications on the host.
 *
 * SPEAR_PROJECT_VERIFY_ON_HOST set to 1, true, yes or on. It is the
 * operator's call, made in advance, and never a fallback for a sandbox that
 * cannot be established.
 *
 * @return The setting.
 */

bool project_checks_project_verify_on_host(void);

/**
 * @brief Runs one of the project's own verification commands, confined.
 *
 * "not_run" is the closed door: nothing ran, nothing is claimed, and the turn
 * is left unjudged instead of being told its build is broken.
 *
 * @param command  The shell command; an empty one passes without running.
 * @param detail   Receives "" on success, the summarised output of a failure,
 *                 or why nothing ran.
 * @return "passed", "failed" or "not_run"; NULL with a pending error.
 */

const char *project_checks_verify_project_command(const char *command, const char **detail);

/**
 * @brief Executes a declared check in a sandbox where the source is read-only.
 *
 * Never infers exit 0 from the status alone and never falls back to the host.
 * A check is completed only with a trustworthy exit status: 0, or a positive
 * one other than 126 and 127 from a command that ran. Everything else is
 * blocked, with the reason.
 *
 * @param command       The shell command.
 * @param cancellation  Token of the turn, or NULL.
 * @return The run; NULL with a pending error.
 */

CheckRun *project_checks_run_task_contract_check(const char *command,
							 CancellationToken *cancellation);

/**
 * @brief Runs a project check bound to a normative provision, confined.
 *
 * The outcome is kept apart from the infrastructure: a command that could not
 * be found or started, or that timed out, is an ERROR and says nothing about
 * the provision.
 *
 * @param command    The shell command.
 * @param exit_code  Receives the exit status as an int, or NULL when there is none.
 * @param output     Receives the command's output, or why nothing ran.
 * @return "PASSED", "FAILED", "NOT_RUN" or "ERROR"; NULL with a pending error.
 */

const char *project_checks_run_normative_check(const char *command, sp_val **exit_code,
					       const char **output);

/**
 * @brief Runs the project's acceptance command and records the verdict.
 *
 * Run by the harness and never offered to the model: it is the judge. The
 * bench directory is mounted beside the workspace for the run, the run is
 * traced as a verification, and inside a turn its evidence is recorded in the
 * agent runtime.
 *
 * @param agent_context  The turn's agent context, or NULL outside any turn.
 * @return A bool, true only on a clean exit; NULL when there is no verdict (no
 *         bench declared, no workspace, no sandbox): test sp_err() to tell
 *         that from a failure.
 */

sp_val *project_checks_run_project_bench(AgentContext *agent_context);

/**
 * @brief Appends a turn's final answer to the benchmark's answer sink.
 *
 * Off unless SPEAR_BENCH_ANSWER_FILE names a file. Losing the sink costs the
 * benchmark an oracle, never the turn: a write error is ignored.
 *
 * @param text  The answer; nothing is written for an empty one.
 */

void project_checks_record_bench_answer(const char *text);

#endif
