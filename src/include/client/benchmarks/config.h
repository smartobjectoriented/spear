/* SPDX-License-Identifier: Apache-2.0 */
/* Serializable benchmark configurations; production defaults are unchanged. */

#ifndef BENCHMARKS_CONFIG_H
#define BENCHMARKS_CONFIG_H

#include <common/sp.h>

/**
 * @brief One ablation: which parts of the harness a benchmark run keeps on.
 *
 * Immutable once built. Every switch but the name reaches the child run as
 * an environment variable SPEAR_BENCH_<FIELD IN CAPITALS>, "1" or "0".
 */

struct ablation_config {
	const char *name;      /**< Default "full". */
	bool explorer;         /**< Default true, as every switch below. */
	bool reviewer;
	bool planning;
	bool compaction;
	bool selected_memory;
	bool role_aware_tools;
	bool review_repair;
};

/**
 * @brief Builds the configuration with every part on, named "full".
 *
 * @return A new configuration the caller may adjust before sharing it.
 */

struct ablation_config *ablation_config_new(void);

/**
 * @brief Gives the configuration as a dict, for a manifest row.
 *
 * @param self  The configuration.
 * @return A dict with the eight fields under their names, in declaration order.
 */

sp_val *ablation_config_to_val(const struct ablation_config *self);

/**
 * @brief Gives the named configurations a campaign can select.
 *
 * In order: full, production-default, no-explorer, no-reviewer, no-planning,
 * no-compaction, full-tools, no-memory, no-repair.
 *
 * @return The shared table, name -> struct ablation_config *; not to be modified.
 */

const struct sp_map *config_configurations(void);

/**
 * @brief Looks a configuration up by name.
 *
 * @param name  One of the keys of config_configurations().
 * @return The shared configuration; NULL with a pending error when unknown.
 * @exception ValueError "unknown benchmark configuration: <name>".
 */

const struct ablation_config *config_get_configuration(const char *name);

#endif
