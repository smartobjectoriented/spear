/* SPDX-License-Identifier: Apache-2.0 */
/* Advisory exploration monitor; it never changes authorization or verdicts. */

#ifndef EXPLORATION_EXPLORATION_MONITOR_H
#define EXPLORATION_EXPLORATION_MONITOR_H

#include <common/sp.h>

/** Actions without an observed change before the first advisory. */

#define EXPLORATION_MONITOR_DEFAULT_THRESHOLD 24

/** Largest spacing between two advisories. */

#define EXPLORATION_MONITOR_DEFAULT_MAX_GAP 256

/** Result identities remembered to recognise a repeated result. */

#define EXPLORATION_MONITOR_MAX_IDENTITIES 256

/**
 * @brief Tells whether a call only inspects.
 *
 * A diagnostic heuristic: the classification never affects progress.
 *
 * @param name       Tool name.
 * @param arguments  Arguments of the call, a dict.
 * @return true for a read or search tool, and for a command whose program
 *         only shows or searches files.
 */

bool exploration_monitor_is_inspection(const char *name, const sp_val *arguments);

/**
 * @brief Activity since the last observed change or relevant verification.
 */

struct exploration_advisory {
	int64_t actions;
	int64_t inspections;
	int64_t failures;
	int64_t repeated_results;
	int64_t recent_distinct_results;
};

/**
 * @brief Allocates an empty advisory.
 *
 * @return A zeroed advisory.
 */

struct exploration_advisory *exploration_advisory_new(void);

/**
 * @brief Words the advisory for the model.
 *
 * @param self  Advisory.
 * @return The diagnostic text.
 */

char *exploration_advisory_diagnostic(const struct exploration_advisory *self);

/**
 * @brief Counts actions that changed nothing and spaces the advisories out.
 */

struct exploration_monitor {
	bool implementation_task;
	int64_t threshold;
	int64_t max_gap;
	int64_t actions;
	int64_t inspections;
	int64_t failures;
	int64_t repeated;
	struct sp_strv *results; /**< internal: digests of recent results, oldest first */
	int64_t gap;             /**< internal: spacing to the advisory after the next */
	int64_t next;            /**< internal: action count of the next advisory */
};

/**
 * @brief Creates a monitor.
 *
 * @param implementation_task  Whether the task asks for a change; the monitor
 *                             stays silent otherwise.
 * @param threshold            Actions before the first advisory, at least 2;
 *                             EXPLORATION_MONITOR_DEFAULT_THRESHOLD by default.
 * @param max_gap              Largest spacing, at least threshold;
 *                             EXPLORATION_MONITOR_DEFAULT_MAX_GAP by default.
 * @return The monitor; NULL with a pending error on failure.
 * @exception ValueError when the spacing is invalid.
 */

struct exploration_monitor *exploration_monitor_new(bool implementation_task, int64_t threshold,
						    int64_t max_gap);

/**
 * @brief Records one action and says when the exploration deserves a remark.
 *
 * A mutation or a successful relevant verification starts the count again.
 *
 * @param self          Monitor.
 * @param name          Tool name.
 * @param arguments     Arguments of the call, a dict.
 * @param result        Text the model read.
 * @param ok            Whether the call succeeded.
 * @param mutation      Whether a change was observed.
 * @param verification  Whether the call is a relevant verification.
 * @return An advisory when one is due, else NULL.
 */

struct exploration_advisory *exploration_monitor_observe(struct exploration_monitor *self,
							 const char *name, const sp_val *arguments,
							 const char *result, bool ok,
							 bool mutation, bool verification);

/**
 * @brief Reports aggregate metrics only: never commands, paths or digests.
 *
 * @param self  Monitor.
 * @return A dict with the keys actions, inspections, failures,
 *         repeated_results and recent_distinct_results.
 */

sp_val *exploration_monitor_to_dict(const struct exploration_monitor *self);

#endif
