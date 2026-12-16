/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Reports, when a container starts, which standards the image carries, and
 * binds the only one when there is no ambiguity about which one is meant.
 */

#include <client/spear-standard/standard_check.h>

#include <client/cli/chat_settings.h>
#include <client/standard/standard_commands.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>

/**
 * @brief Name of the pending error's type, and clears it.
 *
 * @return The type name; "Exception" when none is pending.
 */

static const char *take_error_name(void)
{
	const struct sp_exc_type *type = sp_err_type();

	sp_err_clear();

	return type ? type->name : "Exception";
}

/**
 * @brief Entry point of spear-standard check.
 *
 * Never fails the start: a store that cannot be read is reported as
 * unavailable.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return 0.
 */

int StandardCheck::main(int argc, char **argv)
{
	StandardOperator *operator_;
	StandardStoreRevision *only, *entry;
	StandardBinding *bound;
	Vec *ingested;
	size_t i;

	if (sp_app_help(argc, argv,
			"\n"
			"Reports which standards the image carries and which one is bound, at\n"
			"container start."))
		return 0;

	operator_ = chat_settings_standard_operator();
	ingested = operator_->store->list_standards();
	if (!ingested) {
		printf("standards: store unavailable (%s)\n", take_error_name());

		return 0;
	}

	if (!ingested->len) {
		printf("standards: none in this image — normative answers are unavailable\n");

		return 0;
	}

	bound = operator_->active_binding();
	if (sp_err()) {
		sp_err_clear();
		bound = NULL;
	}

	if (bound) {
		printf("standards: bound %s %s for registered projects; other trees open unbound\n",
		       bound->standard_id, bound->revision);
	} else if (ingested->len == 1) {
		only = static_cast<StandardStoreRevision*>(ingested->items[0]);
		bound = operator_->use(only->standard_id, only->revision);
		if (bound)
			printf("standards: bound %s %s (the only one in this image)\n",
			       bound->standard_id, bound->revision);
		else
			printf("standards: %s %s present but could not be bound (%s)\n",
			       only->standard_id, only->revision, take_error_name());
	} else {
		printf("standards: %zu available, none bound — /standard use <id> <revision>\n",
		       ingested->len);
		for (i = 0; i < ingested->len; i++) {
			entry = static_cast<StandardStoreRevision*>(ingested->items[i]);
			printf("           %s %s\n", entry->standard_id, entry->revision);
		}
	}

	return 0;
}

