/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Serializable benchmark configurations; production defaults are unchanged. */

#ifndef BENCHMARKS_CONFIG_H
#define BENCHMARKS_CONFIG_H

#include <common/sp.h>

class AblationConfig;

/**
 * @brief One ablation: which parts of the harness a benchmark run keeps on.
 *
 * Immutable once built. Every switch but the name reaches the child run as
 * an environment variable SPEARKA_BENCH_<FIELD IN CAPITALS>, "1" or "0".
 */

class AblationConfig {
public:
	const char *name;      /**< Default "full". */
	bool explorer;         /**< Default true, as every switch below. */
	bool reviewer;
	bool planning;
	bool compaction;
	bool selected_memory;
	bool role_aware_tools;
	bool review_repair;

	/**
	 * @brief Builds the configuration with every part on, named "full".
	 *
	 * @return A new configuration the caller may adjust before sharing it.
	 */

	static AblationConfig *create();

	/**
	 * @brief Gives the configuration as a dict, for a manifest row.
	 *
	 * @return A dict with the eight fields under their names, in declaration order.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Gives the named configurations a campaign can select.
 *
 * In order: full, production-default, no-explorer, no-reviewer, no-planning,
 * no-compaction, full-tools, no-memory, no-repair.
 *
 * @return The shared table, name -> AblationConfig *; not to be modified.
 */

const Map *config_configurations(void);

/**
 * @brief Looks a configuration up by name.
 *
 * @param name  One of the keys of config_configurations().
 * @return The shared configuration; NULL with a pending error when unknown.
 * @exception ValueError "unknown benchmark configuration: <name>".
 */

const AblationConfig *config_get_configuration(const char *name);

#endif
