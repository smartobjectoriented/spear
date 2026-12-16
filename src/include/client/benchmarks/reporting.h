/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Compact JSON/Markdown aggregation for benchmark manifests. */

#ifndef BENCHMARKS_REPORTING_H
#define BENCHMARKS_REPORTING_H

#include <common/sp.h>

/**
 * @brief Aggregates manifest rows, overall and per configuration and task class.
 *
 * The result holds "n", "successes", "functionally_correct", "success_rate",
 * "functional_rate" and "groups": one entry per "<configuration>/<task
 * class>", sorted, with its own counts, rates and the mean and median wall
 * time (None when no row of the group carries a numeric duration). The
 * functional rate is reported beside the success rate: the gap between them
 * is runs that produced the right file without doing the task.
 *
 * Each row gains a "task_success" key, taken from "success", when it has
 * none: older manifests carry only the latter.
 *
 * @param rows  List of manifest rows (dicts); modified as said above.
 * @return The summary dict; NULL with a pending error on failure.
 * @exception AttributeError when a row's "configuration" is not a dict.
 */

sp_val *reporting_aggregate(sp_val *rows);

/**
 * @brief Writes summary.json and summary.md for a set of manifest rows.
 *
 * The directory is created when missing. The JSON file is the aggregate,
 * indented by two with sorted keys; the Markdown file is a table of the
 * groups.
 *
 * @param rows       List of manifest rows (dicts); see reporting_aggregate().
 * @param output     Directory to write into.
 * @param json_path  Receives the path of summary.json. May be NULL.
 * @param md_path    Receives the path of summary.md. May be NULL.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the directory or a file cannot be written.
 */

int reporting_write_report(sp_val *rows, const char *output, const char **json_path,
			   const char **md_path);

#endif
