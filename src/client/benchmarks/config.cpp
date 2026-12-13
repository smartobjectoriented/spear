/* SPDX-License-Identifier: Apache-2.0 */
/* Serializable benchmark configurations; production defaults are unchanged. */

#include <pthread.h>

#include <client/benchmarks/config.h>

static pthread_once_t once = PTHREAD_ONCE_INIT;
static struct sp_map *configurations;

/**
 * @brief Builds the configuration with every part on, named "full".
 *
 * @return A new configuration the caller may adjust before sharing it.
 */

struct ablation_config *ablation_config_new(void)
{
	struct ablation_config *self = SP_NEW(struct ablation_config);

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
 * @param self  The configuration.
 * @return A dict with the eight fields under their names, in declaration order.
 */

sp_val *ablation_config_to_val(const struct ablation_config *self)
{
	return spv_dict_of("name", spv_str(self->name), "explorer", spv_bool(self->explorer),
			   "reviewer", spv_bool(self->reviewer), "planning",
			   spv_bool(self->planning), "compaction", spv_bool(self->compaction),
			   "selected_memory", spv_bool(self->selected_memory),
			   "role_aware_tools", spv_bool(self->role_aware_tools),
			   "review_repair", spv_bool(self->review_repair), NULL);
}

/**
 * @brief Builds a configuration with every part on but a new name.
 *
 * @param name  Name of the ablation.
 * @return The configuration, for the caller to switch parts off.
 */

static struct ablation_config *named(const char *name)
{
	struct ablation_config *config = ablation_config_new();

	config->name = name;

	return config;
}

/**
 * @brief Fills the table of named configurations.
 */

static void build(void)
{
	struct ablation_config *config;

	configurations = sp_map_new();
	sp_map_set(configurations, "full", ablation_config_new());

	config = named("production-default");
	config->explorer = false;
	config->reviewer = false;
	config->review_repair = false;
	sp_map_set(configurations, config->name, config);

	config = named("no-explorer");
	config->explorer = false;
	sp_map_set(configurations, config->name, config);

	config = named("no-reviewer");
	config->reviewer = false;
	sp_map_set(configurations, config->name, config);

	config = named("no-planning");
	config->planning = false;
	sp_map_set(configurations, config->name, config);

	config = named("no-compaction");
	config->compaction = false;
	sp_map_set(configurations, config->name, config);

	config = named("full-tools");
	config->role_aware_tools = false;
	sp_map_set(configurations, config->name, config);

	config = named("no-memory");
	config->selected_memory = false;
	sp_map_set(configurations, config->name, config);

	config = named("no-repair");
	config->review_repair = false;
	sp_map_set(configurations, config->name, config);
}

/**
 * @brief Gives the named configurations a campaign can select.
 *
 * In order: full, production-default, no-explorer, no-reviewer, no-planning,
 * no-compaction, full-tools, no-memory, no-repair.
 *
 * @return The shared table, name -> struct ablation_config *; not to be modified.
 */

const struct sp_map *config_configurations(void)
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

const struct ablation_config *config_get_configuration(const char *name)
{
	const struct ablation_config *config = static_cast<const struct ablation_config*>(sp_map_get(config_configurations(), name));

	if (!config)
		return static_cast<const struct ablation_config*>(sp_raise(&ValueError, "unknown benchmark configuration: %s", name));

	return config;
}
