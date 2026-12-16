/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * spear-status: what this session runs on, answered by SPEAR itself.
 *
 * The sandbox starts every command with a cleared environment and binds
 * only what the command names, so a turn cannot see its own model, mode,
 * bridge or supervisor from the shell. The control plane answers this
 * command from the session's own process instead, and never hands it to a
 * shell. It states no credential: endpoints and file locations, never keys
 * or tokens.
 */

#ifndef HARNESS_RUNTIME_STATUS_H
#define HARNESS_RUNTIME_STATUS_H

#include <common/sp.h>
#include <client/harness/control_plane.h>

class RuntimeStatusDoor;

/**
 * @brief The facts a session states about itself.
 *
 * The dict may hold code, mode, model, endpoint, thinking, workspace, cwd,
 * sandbox and state_dir; an empty or missing entry is left out of the
 * answer.
 *
 * @param ctx  The caller's context.
 * @return The facts, a dict; NULL with a pending error on failure.
 */

typedef sp_val *(*runtime_status_facts_fn)(void *ctx);

/** Name of the command the control plane answers. */

#define RUNTIME_STATUS_COMMAND "spear-status"

/** The prompt section that tells the model the command exists. */

#define RUNTIME_STATUS_HINT                                                              \
	"\n\n## SPEAR runtime\n\n`spear-status` in the terminal, on its own, prints this " \
	"session's runtime: execution mode, model and endpoint, sandbox, workspace, "      \
	"the bridge session and the local supervisor's state. Files outside the "          \
	"workspace are readable by absolute path; credentials are never shown.\n"

/**
 * @brief Answers spear-status from the facts the session hands it.
 */

class RuntimeStatusDoor : public ControlPlaneDoor {
public:
	runtime_status_facts_fn facts; /**< Asked at every run. */
	void *ctx;                     /**< Passed back to facts. */

	/**
	 * @brief Builds the door.
	 *
	 * @param facts  Source of the session's facts.
	 * @param ctx    Context passed to facts.
	 * @return The door.
	 */

	static RuntimeStatusDoor *create(runtime_status_facts_fn facts, void *ctx);

	/**
	 * @brief Answers one spear-status command.
	 *
	 * The command must stand on its own, without arguments: anything else is
	 * answered with exit code 2 and the reason. Otherwise the answer lists the
	 * session's facts, its state directory, and what the bridge and the local
	 * supervisor show from here.
	 *
	 * @param command  The command line as the model wrote it.
	 * @param text     Receives the output, or the reason for a refusal.
	 * @return The exit code, 0 or 2; -1 with a pending error when the facts
	 *         could not be obtained.
	 */

	int64_t run(const char *command, const char **text) override;
};

#endif
