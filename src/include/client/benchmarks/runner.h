/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Command-line runner for real local-model trials and deterministic manifest
 * output.
 *
 * The --real path launches the normal chat program in an isolated fixture.
 * It therefore exercises the configured model back end and the security
 * boundary; it never substitutes a fake provider. --smoke only validates the
 * fixture, manifest and report plumbing and is not a quality measurement.
 */

#ifndef BENCHMARKS_RUNNER_H
#define BENCHMARKS_RUNNER_H

#include <common/sp.h>

class AblationConfig;
class BenchmarkTask;

/**
 * @brief Describes the model a campaign runs against, for the manifest.
 *
 * Read from SPEARKA_API_BASE, SPEARKA_MODEL_NAME, SPEARKA_TEMP, SPEARKA_MAX_TOKENS
 * and SPEARKA_CTX, with the chat program's defaults. Credential-like variables
 * and the rest of the environment are deliberately left out.
 *
 * @return The description dict; NULL with a pending error on failure.
 * @exception ValueError when one of the numeric variables is not a number.
 */

sp_val *runner_model_config(void);

/**
 * @brief Describes the host a campaign runs on, for the manifest.
 *
 * @return A dict with "host", "cpu_count", "platform" and "gpu"; the latter
 *         is what nvidia-smi reports within two seconds, "none reported" when
 *         it prints nothing and "unavailable" when it cannot be run.
 */

sp_val *runner_hardware_config(void);

/**
 * @brief Runs one repetition of one task and gives its manifest row.
 *
 * The fixture is created in a temporary directory, removed afterwards. With
 * `real`, the chat program is run in it non-interactively, restricted to that
 * single root, with the objective on its standard input; its trace, its
 * final answer, the task's memories, everything it accumulates and the
 * campaign's vector database all live under `output`, never in the fixture
 * and never in the operator's own state. The ablation switches reach the
 * child as SPEARKA_BENCH_* variables. A child that cannot be started, times
 * out or exits with a failure status is recorded in the row, not raised.
 *
 * Without `real`, nothing is launched and the untouched fixture is scored.
 *
 * @param task                The task.
 * @param configuration       The ablation to run it under.
 * @param output              Directory of the campaign.
 * @param repetition          Number of the repetition, from 1.
 * @param real                Whether to launch the model-backed chat program.
 * @param timeout             Seconds allowed for the child.
 * @param acceptance_timeout  Seconds allowed for the task's acceptance tests;
 *                            callers default to 60.
 * @return The row dict; NULL with a pending error on failure.
 * @exception OSError when the fixture or the campaign's files cannot be written.
 * @exception ValueError as runner_model_config().
 */

sp_val *runner_run_one(const BenchmarkTask *task,
		       const AblationConfig *configuration, const char *output,
		       int64_t repetition, bool real, int64_t timeout,
		       int64_t acceptance_timeout);

/**
 * @brief Gives the campaign's own vector database directory.
 *
 * One database for the whole campaign, never the production one: each
 * fixture is a fresh directory, so every run indexes into a collection of
 * its own, and those must not pile up in the operator's index.
 *
 * @param output  Directory of the campaign.
 * @return VectorStore::dir_in() of the output, made absolute.
 */

char *runner_campaign_db(const char *output);

/**
 * @brief Gives the commit the current directory's checkout is at.
 *
 * Outside a repository, or without git, the commit is unknown rather than a
 * reason to lose the run.
 *
 * @return The full commit hash, or "unknown".
 */

char *runner_commit(void);

/**
 * @brief Entry point of the benchmark runner.
 *
 * Options: --configuration/--config NAME, --task ID (repeatable),
 * --repetitions N, --output DIR, --real, --smoke, --timeout SECONDS,
 * --acceptance-timeout SECONDS, --resume, --report. One of --real, --smoke
 * or --report is required. Rows are appended to manifest.jsonl in the output
 * directory, one at a time, so an interrupted campaign keeps its results
 * and can be resumed; the summaries and campaign.json are written at the end.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 2 on a usage error.
 */

int runner_main(int argc, char **argv);

#endif
