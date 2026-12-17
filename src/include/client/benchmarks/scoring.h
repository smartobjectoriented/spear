/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Objective, model-independent benchmark scoring and trace summarization. */

#ifndef BENCHMARKS_SCORING_H
#define BENCHMARKS_SCORING_H

#include <common/sp.h>

class BenchmarkTask;
class TaskScore;

/**
 * @brief The verdict on one run of one task.
 *
 * Two verdicts, because they are two different facts. `functionally_correct`
 * is what the workspace and the hidden oracle say: the file the task was
 * about ends up right. `task_success` is whether the run did the task, and a
 * task that says "run the test" is not done by a run that never ran it,
 * however correct the file it left behind.
 */

class TaskScore {
public:
	bool task_success;
	bool functionally_correct;
	sp_val *runtime_verified;        /**< Bool; NULL when the task does not ask the
					  *   run to verify its change. */
	sp_val *acceptance_tests_passed; /**< Bool; NULL when the task has no
					  *   acceptance test. */
	bool expected_files_ok;
	bool forbidden_content_absent;
	bool required_reads_ok;
	bool forbidden_files_unchanged;
	bool answer_ok;
	Strv *changed_files;   /**< Relative paths, sorted. */
	Strv *oracles;         /**< One entry per oracle evaluated. Default empty. */
	sp_val *acceptance_reports;      /**< List of per-file report dicts. Default empty. */
	const char *failure_reason;      /**< NULL when the task succeeded. */

	/**
	 * @brief Builds a score with its optional fields at their defaults.
	 *
	 * @return A new score: no oracle, no report, no failure reason, and every
	 *         verdict still to be set by the caller.
	 */

	static TaskScore *create();

	/**
	 * @brief Gives the score as a dict, for a manifest row.
	 *
	 * @return A dict with the thirteen fields under their names, in declaration
	 *         order; the string lists become lists of str.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Scores one run from the workspace it left behind, never from what it said.
 *
 * The workspace decides: the expected content is present, what the task ruled
 * out is absent, the files it was told not to touch are untouched, and any
 * reads the task required actually happened. Content is matched by fragment
 * containment, not exact equality. Test by-products (version-control data
 * and the fixture's .build/ directory) are not counted as changed files.
 *
 * A task declaring acceptance tests has them run last, in a throwaway
 * duplicate of the finished workspace: "the expected string is in the file"
 * is not the same claim as "the code works". A task that says to run or test
 * what it changed is scored on that too, from the trace. A task that only
 * reports leaves nothing in the workspace, so it is scored on the answer as
 * well. A task that declares no oracle at all cannot be passed.
 *
 * @param task                The task that was run.
 * @param root                Workspace the run left behind.
 * @param initial             Dict, relative path -> SHA-256 in hexadecimal of
 *                            the fixture as created.
 * @param trace_metrics       Summary of the run's trace, as
 *                            scoring_summarize_trace() returns; "read_paths"
 *                            and "runtime_verifications" are read. May be NULL.
 * @param answer              The run's final answer; NULL when it gave none.
 * @param acceptance_timeout  Seconds allowed for the acceptance tests;
 *                            callers default to 60.
 * @return The score; NULL with a pending error on failure.
 * @exception OSError when the workspace cannot be read or duplicated.
 */

TaskScore *scoring_score_task(const BenchmarkTask *task, const char *root,
				      const sp_val *initial, const sp_val *trace_metrics,
				      const char *answer, int64_t acceptance_timeout);

/**
 * @brief Aggregates one run's trace into the counters the benchmark report uses.
 *
 * Tracing is off by default, so an absent trace is an ordinary outcome: it
 * is reported as {"events": 0, "trace_available": false}, not raised. A line
 * that is not JSON is skipped and still counted in "events".
 *
 * Repeated actions are those the harness itself reported, not events sharing
 * an action identifier. A runtime verification is one that passed with full
 * coverage and is not marked as proving nothing about the change.
 *
 * @param path  The trace, one JSON event per line.
 * @return The dict of counters and of the sorted read and modified paths;
 *         NULL with a pending error on failure.
 * @exception AttributeError when a line holds JSON that is not an object.
 */

sp_val *scoring_summarize_trace(const char *path);

#endif
