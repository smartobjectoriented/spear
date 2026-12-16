/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Serializable benchmark configurations; production defaults are unchanged. */

#include <pthread.h>

#include <client/benchmarks/config.h>

static pthread_once_t once = PTHREAD_ONCE_INIT;
static Map *configurations;

/**
 * @brief Builds the configuration with every part on, named "full".
 *
 * @return A new configuration the caller may adjust before sharing it.
 */

AblationConfig *AblationConfig::create()
{
	AblationConfig *self = SP_NEW(AblationConfig);

	self->name = "full";
	self->explorer = true;
	self->reviewer = true;
	self->planning = true;
	self->compaction = true;
	self->selected_memory = true;
	self->role_aware_tools = true;
	self->review_repair = true;

	return self;
}

/**
 * @brief Gives the configuration as a dict, for a manifest row.
 *
 * @return A dict with the eight fields under their names, in declaration order.
 */

sp_val *AblationConfig::to_val() const
{
	return spv_dict_of("name", spv_str(this->name), "explorer", spv_bool(this->explorer),
			   "reviewer", spv_bool(this->reviewer), "planning",
			   spv_bool(this->planning), "compaction", spv_bool(this->compaction),
			   "selected_memory", spv_bool(this->selected_memory),
			   "role_aware_tools", spv_bool(this->role_aware_tools),
			   "review_repair", spv_bool(this->review_repair), NULL);
}

/**
 * @brief Builds a configuration with every part on but a new name.
 *
 * @param name  Name of the ablation.
 * @return The configuration, for the caller to switch parts off.
 */

static AblationConfig *named(const char *name)
{
	AblationConfig *config = AblationConfig::create();

	config->name = name;

	return config;
}

/**
 * @brief Fills the table of named configurations.
 */

static void build(void)
{
	AblationConfig *config;

	configurations = Map::create();
	configurations->set("full", AblationConfig::create());

	config = named("production-default");
	config->explorer = false;
	config->reviewer = false;
	config->review_repair = false;
	configurations->set(config->name, config);

	config = named("no-explorer");
	config->explorer = false;
	configurations->set(config->name, config);

	config = named("no-reviewer");
	config->reviewer = false;
	configurations->set(config->name, config);

	config = named("no-planning");
	config->planning = false;
	configurations->set(config->name, config);

	config = named("no-compaction");
	config->compaction = false;
	configurations->set(config->name, config);

	config = named("full-tools");
	config->role_aware_tools = false;
	configurations->set(config->name, config);

	config = named("no-memory");
	config->selected_memory = false;
	configurations->set(config->name, config);

	config = named("no-repair");
	config->review_repair = false;
	configurations->set(config->name, config);
}

/**
 * @brief Gives the named configurations a campaign can select.
 *
 * In order: full, production-default, no-explorer, no-reviewer, no-planning,
 * no-compaction, full-tools, no-memory, no-repair.
 *
 * @return The shared table, name -> AblationConfig *; not to be modified.
 */

const Map *config_configurations(void)
{
	pthread_once(&once, build);

	return configurations;
}

/**
 * @brief Looks a configuration up by name.
 *
 * @param name  One of the keys of config_configurations().
 * @return The shared configuration; NULL with a pending error when unknown.
 * @exception ValueError "unknown benchmark configuration: <name>".
 */

const AblationConfig *config_get_configuration(const char *name)
{
	const AblationConfig *config = static_cast<const AblationConfig*>(config_configurations()->get(name));

	if (!config)
		return static_cast<const AblationConfig*>(sp_raise(&ValueError, "unknown benchmark configuration: %s", name));

	return config;
}
