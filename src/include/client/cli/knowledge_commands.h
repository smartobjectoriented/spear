/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Durable knowledge: the skill library, remembered facts and /knowledge.
 *
 * Skills are reusable markdown procedures the model writes after completing a
 * task, stored as files: the shipped ones and the user's own. Remembered
 * facts are records of the workspace knowledge store, which /knowledge lists,
 * adds, accepts, revokes, amends, checks, exports, migrates and purges.
 */

#ifndef CLI_KNOWLEDGE_COMMANDS_H
#define CLI_KNOWLEDGE_COMMANDS_H

#include <common/sp.h>

class KnowledgeStore;
class TraceEmitter;
class WorkspaceContext;

/**
 * @brief Usage text of the /knowledge command.
 */

#define KNOWLEDGE_COMMANDS_KNOWLEDGE_USAGE                                                     \
	"usage: /knowledge [list [--all|--proposed|--stale|--revoked]]\n"                      \
	"       /knowledge add [--kind fact|architecture|build|relation|decision|command]\n"   \
	"                      [--subject S] [--tags a,b] [--path P]\n"                        \
	"                      [--source FILE[:LINE] [--quote TEXT]] <statement>\n"            \
	"       /knowledge show|accept|revoke <id> [reason]   "                                \
	"/knowledge amend <id> <statement>\n"                                                  \
	"       /knowledge check | export [FILE] | purge | migrate-remember [--apply]"

/**
 * @brief One runnable skill as a turn is offered it.
 */

struct knowledge_commands_library_skill {
	const char *name;      /**< The skill's name. */
	const char *document;  /**< Its full text. */
	Strv *scope; /**< The scope it states; empty when it states none. */
};

/**
 * @brief Asks the operator to approve a destructive action.
 *
 * @param ctx     The caller's context.
 * @param prompt  The question.
 * @return Whether the operator approved.
 */

typedef bool (*knowledge_commands_approve_fn)(void *ctx, const char *prompt);

/**
 * @brief Skill directories of the knowledge layers, lowest first.
 *
 * @return skills/ of each of the session's layers.
 */

Strv *knowledge_commands_skills_dirs(void);

/**
 * @brief Skill directory of the highest knowledge layer, where skills are saved.
 *
 * @return skills/ of the project layer when the session has one, else of
 *         the harness layer.
 */

const char *knowledge_commands_skills_dir(void);

/**
 * @brief Directory skills are saved in when the highest layer is not the user's to write.
 *
 * @return The directory, under the state directory; NULL when the highest
 *         layer's library can be written.
 */

const char *knowledge_commands_own_skills_dir(void);

/**
 * @brief Loads the library a session works from: the shipped skills and the user's.
 *
 * @return The skills: Skill *.
 */

Vec *knowledge_commands_load_skills(void);

/**
 * @brief Writes a skill file.
 *
 * @param name         The skill's name.
 * @param content      Its body.
 * @param description  One-line summary; NULL reads as "".
 * @param scope        Corpora or families it applies to; NULL for none stated.
 * @param requires     Commands it needs; NULL for none.
 * @return "OK: ..." with the library's size, or "ERROR: ..." when the skill
 *         is refused.
 */

char *knowledge_commands_skill_save(const char *name, const char *content,
				    const char *description, const Strv *scope,
				    const Strv *requires_);

/**
 * @brief Lists every runnable skill.
 *
 * Which of them a turn is offered is the context selector's decision, on
 * scope and task class alone. A skill whose required commands are missing is
 * left out.
 *
 * @return The skills: struct knowledge_commands_library_skill *.
 */

Vec *knowledge_commands_library_skills(void);

/**
 * @brief Records the operator's statement as workspace knowledge (/remember).
 *
 * @param note  The statement; whitespace runs are collapsed.
 * @return What was recorded, that it already was, or why it was not; NULL
 *         with a pending error on failure.
 * @exception Exception when the knowledge store cannot be opened.
 */

char *knowledge_commands_remember_fact(const char *note);

/**
 * @brief Records the model's statement as a proposal.
 *
 * The record is inert until the operator accepts it.
 *
 * @param note  The statement; whitespace runs are collapsed.
 * @return "OK: ..." or "ERROR: not proposed: ..."; NULL with a pending error
 *         on failure.
 * @exception Exception when the knowledge store cannot be opened.
 */

char *knowledge_commands_propose_knowledge(const char *note);

/**
 * @brief Says in one line that this corpus has legacy remembered notes not yet migrated.
 *
 * @return The line; "" when there is nothing to migrate.
 */

char *knowledge_commands_legacy_notes_notice(void);

/**
 * @brief Returns the workspace knowledge store, opened once per session.
 *
 * The store is reopened when its default path changed. Its audit goes to the
 * trace this call names.
 *
 * @param trace       Trace the store's audit events are emitted on, or NULL.
 * @param task_id     Task the events belong to; NULL reads as "".
 * @param session_id  Session the events belong to, or NULL.
 * @return The store; NULL with a pending error on failure.
 * @exception Exception when the store cannot be opened.
 */

KnowledgeStore *knowledge_commands_knowledge_store(TraceEmitter *trace,
							   const char *task_id,
							   const char *session_id);

/**
 * @brief Identifies this session's workspace, as the context selector does.
 *
 * @return The workspace.
 */

WorkspaceContext *knowledge_commands_current_workspace(void);

/**
 * @brief Runs one /knowledge command, for this session's exact workspace.
 *
 * The line is a verb, its options (each value one word, or quoted), then free
 * text taken exactly as written. A refusal by the store is answered as text
 * ("not recorded: ..."); an unknown verb with the usage.
 *
 * @param arguments  What follows "/knowledge"; empty means "list".
 * @param approve    Approves a purge; NULL to ask the operator on the terminal.
 * @param ctx        Context of `approve`.
 * @return The text to show; NULL with a pending error on failure.
 * @exception OSError when an export file cannot be written.
 * @exception Exception when the knowledge store cannot be opened.
 */

char *knowledge_commands_knowledge_command(const char *arguments,
					   knowledge_commands_approve_fn approve, void *ctx);

#endif
