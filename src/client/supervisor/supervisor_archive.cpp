/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Makes room in the supervisor's state directory for a new plan.
 */

#include <client/supervisor/supervisor_archive.h>

#include <common/sp_fs.h>
#include <common/sp_time.h>
#include <client/supervisor/local_supervisor.h>

/**
 * @brief Writes a state value the way the operator reads it.
 *
 * @param value  The value; NULL when the state does not hold it.
 * @return Its text; "None" for NULL.
 */

static const char *shown(const sp_val *value)
{
	return value ? spv_to_str(value) : "None";
}

/**
 * @brief Reads the state of the run the directory holds.
 *
 * @param conf  The supervisor's state directory.
 * @return The state; NULL, with no error pending, when it cannot be read or
 *         parsed.
 */

static sp_val *read_state(const char *conf)
{
	sp_val *state;
	char *text;

	text = sp_fs_read_text(sp_path_join(conf, "state.json", NULL));
	if (!text) {
		sp_err_clear();

		return NULL;
	}

	state = sp_json_loads(text);
	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	return state;
}

/**
 * @brief Entry point of spearka-chat supervisor archive.
 *
 *     spearka-chat supervisor archive CONF PLAN
 *
 * CONF is the supervisor's state directory, PLAN the plan about to start.
 * Nothing is moved when the state is unreadable or already holds that plan.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 when the new plan may start, 1 when the state holds another
 *         plan's run that is not over or the plan is invalid, 2 on a usage
 *         error.
 */

int SupervisorArchive::main(int argc, char **argv)
{
	static const char *const moved[] = { "state.json", "journal.jsonl" };
	const char *controller, *wanted;
	sp_val *state, *plan;
	char *kept, *from;
	size_t i;

	if (sp_app_help(argc, argv,
			"CONF PLAN\n"
			"\n"
			"Makes room in the supervisor's state CONF for the plan PLAN: the\n"
			"previous run is kept aside, unless it is not over."))
		return 0;

	if (argc != 3) {
		fprintf(stderr, "usage: spearka-chat supervisor archive CONF PLAN\n");

		return 2;
	}

	state = read_state(argv[1]);
	if (!state)
		return 0;

	plan = local_supervisor_load_plan(argv[2]);
	if (!plan)
		goto fail;

	wanted = local_supervisor_plan_fingerprint(plan);
	if (spv_eq(spv_get(state, "plan_fingerprint"), spv_str(wanted)))
		return 0;

	controller = shown(spv_get(state, "controller"));
	if (strcmp(controller, "done") && strcmp(controller, "blocked") &&
	    strcmp(controller, "stopped")) {
		fprintf(stderr, "spearka-chat supervisor: the state holds another plan's run, still %s: "
			"finish or stop it first\n", controller);

		return 1;
	}

	kept = sp_path_join(argv[1], "runs", sp_time_strftime("%Y%m%d-%H%M%S", sp_time_now(), true),
			    NULL);
	if (sp_fs_mkdir(kept, 0777, true, false) < 0)
		goto fail;

	for (i = 0; i < SP_ARRAY_LEN(moved); i++) {
		from = sp_path_join(argv[1], moved[i], NULL);
		if (sp_fs_exists(from) && sp_fs_rename(from, sp_path_join(kept, moved[i], NULL)) < 0)
			goto fail;
	}

	printf("spearka-chat supervisor: the previous run (%s) is kept in %s\n", controller, kept);

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

