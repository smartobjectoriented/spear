/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tells the container's entrypoint whether the harness's own sandbox can run
 * a command here.
 */

#include <client/spear-setup/sandbox_probe.h>

#include <common/sp_fs.h>
#include <client/harness/sandbox/sandbox.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>

/**
 * @brief Entry point of spear-setup sandbox-probe.
 *
 * Runs /bin/true in the sandbox, on a temporary workspace removed afterwards.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return 0 when the command ran, 1 when it did not or the probe failed.
 */

int SandboxProbe::main(int argc, char **argv)
{
	struct sp_err_state *saved;
	Workspace *workspace;
	ToolResult *result = NULL;
	Strv *command;
	char *tmp;

	if (sp_app_help(argc, argv,
			"\n"
			"Runs /bin/true in the sandbox: the status says whether it works here."))
		return 0;

	tmp = sp_fs_mkdtemp(NULL, NULL, NULL);
	if (!tmp)
		goto fail;

	workspace = Workspace::from_path(tmp, false, NULL);
	if (workspace) {
		command = Strv::create();
		command->push("/bin/true");
		result = (BubblewrapSandbox::create(NULL))->run(workspace, command,
						NULL, NETWORK_BACKEND_CLOSED, NULL);
	}

	/* The directory goes whatever happened in it. */

	saved = sp_err_fetch();
	sp_fs_rmtree(tmp, true);
	sp_err_restore(saved);
	if (sp_err())
		goto fail;

	return result->ok() ? 0 : 1;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

