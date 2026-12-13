/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tells the container's entrypoint whether the harness's own sandbox can run
 * a command here.
 */

#include "deploy/sandbox_probe.h"

#include "sp_fs.h"
#include "harness/sandbox/sandbox.h"
#include "harness/sandbox/workspace.h"
#include "harness/tool_primitives.h"

/**
 * @brief Entry point of spear-sandbox-probe.
 *
 * Runs /bin/true in the sandbox, on a temporary workspace removed afterwards.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return 0 when the command ran, 1 when it did not or the probe failed.
 */

int sandbox_probe_main(int argc, char **argv)
{
	struct sp_err_state *saved;
	struct workspace *workspace;
	struct tool_result *result = NULL;
	struct sp_strv *command;
	char *tmp;

	tmp = sp_fs_mkdtemp(NULL, NULL, NULL);
	if (!tmp)
		goto fail;

	workspace = workspace_from_path(tmp, false, NULL);
	if (workspace) {
		command = sp_strv_new();
		sp_strv_push(command, "/bin/true");
		result = bubblewrap_sandbox_run(bubblewrap_sandbox_new(NULL), workspace, command,
						NULL, NETWORK_BACKEND_CLOSED, NULL);
	}

	/* The directory goes whatever happened in it. */

	saved = sp_err_fetch();
	sp_fs_rmtree(tmp, true);
	sp_err_restore(saved);
	if (sp_err())
		goto fail;

	return tool_result_ok(result) ? 0 : 1;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

SP_PROGRAM("spear-sandbox-probe", sandbox_probe_main)
