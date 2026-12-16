/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Strict parser and presenter for the operator-only `/finetune` command. */

#ifndef CLI_FINETUNE_COMMANDS_H
#define CLI_FINETUNE_COMMANDS_H

#include <common/sp.h>

class FinetuneCommand;
class TrainingController;

/**
 * @brief Help text of the /finetune command.
 */

#define FINETUNE_COMMANDS_FINETUNE_HELP                 \
	"Fine-tuning operator commands:\n"              \
	"  /finetune status\n"                          \
	"  /finetune doctor [--remote]\n"               \
	"  /finetune ingest [path]\n"                   \
	"  /finetune prepare [sft|kto|dpo]\n"           \
	"  /finetune start [sft|kto|dpo] [--force]\n"   \
	"  /finetune stop [job-id]\n"                   \
	"  /finetune logs [job-id] [lines]\n"           \
	"  /finetune list\n"                            \
	"  /finetune inspect <job-id>"

/**
 * @brief A /finetune command that cannot be understood. Derives from ValueError.
 */

SP_EXC_DECLARE(FinetuneCommandError);

/**
 * @brief One parsed /finetune command.
 */

class FinetuneCommand {
public:
	const char *action; /**< "help", "status", "doctor", "ingest", "prepare", "start",
			     *   "stop", "logs", "list" or "inspect". */
	const char *method; /**< "sft", "kto" or "dpo". */
	bool force;         /**< Start despite the readiness verdict. */
	const char *job_id; /**< Job the action targets, or NULL; for "ingest", the
			     *   path to ingest. */
	int64_t lines;      /**< Log lines wanted. */
	bool remote;        /**< Probe the remote host too. */

	/**
	 * @brief Creates a command with the defaults.
	 *
	 * Method "sft", no force, no job, 100 lines, local only.
	 *
	 * @param action  The action.
	 * @return The command.
	 */

	static FinetuneCommand *create(const char *action);
};

/**
 * @brief Tells where the trajectory recorder writes, resolved as it resolves it.
 *
 * @return SPEAR_TRAJECTORY_FILE, else trajectories.jsonl under
 *         SPEAR_STATE_DIR, else NULL: the command then asks for the path.
 */

const char *finetune_commands_default_trajectory_file(void);

/**
 * @brief Parses one /finetune line.
 *
 * The line is split as a shell would. Unknown actions, surplus or repeated
 * arguments and a line count outside 1..500 are refused.
 *
 * @param text  The line, starting with "/finetune".
 * @return The command; NULL with a pending error on failure.
 * @exception FinetuneCommandError when the line is not a valid command.
 */

FinetuneCommand *finetune_commands_parse_finetune_command(const char *text);

/**
 * @brief Runs one /finetune line and formats its outcome for the operator.
 *
 * A refusal by the training layer or a system error is answered as text
 * ("Fine-tuning command refused: ..."), not raised.
 *
 * @param text        The line, starting with "/finetune".
 * @param controller  The training controller the action is run on.
 * @return The text to show; NULL with a pending error on failure.
 * @exception FinetuneCommandError when the line is not a valid command, or
 *            ingest has no path and none can be assumed.
 */

char *finetune_commands_handle_finetune_command(const char *text,
						TrainingController *controller);

#endif
