/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The spear-chat program: a chat with a tool-calling model, augmented by
 * retrieval from the session's corpus.
 *
 * Tool calls show as bullets with their results under them, with a spinner
 * while the model works. Tools are reached three ways: explicit !commands,
 * automatic detection in a question, and the model's own calls.
 */

#ifndef CLI_RAG_CHAT_H
#define CLI_RAG_CHAT_H

#include <common/sp.h>

class ConversationLock;
class TrainingStore;
class TrainingController;
class CompactionPolicy;

/**
 * @brief System instructions of a session whose corpus declares no prompt of its own.
 */

#define RAG_CHAT_ADHOC_PROMPT                                                         \
	"You are HEIG-VD/REDS AI, an expert embedded-software assistant running "     \
	"in ad-hoc mode: you operate on the user's CURRENT directory (shown "         \
	"below). Assume nothing about its layout from any other project you "         \
	"may know -- inspect the actual directory with your tools before "            \
	"answering. Your long-term memory (the "                                      \
	"'## Memories' section, saved via the remember tool) and conversation "       \
	"history persist across sessions."

/**
 * @brief What a /budget line asks for.
 */

struct rag_chat_parse_budget_command_result {
	sp_val *limit;       /**< The str "show", None to clear the limit, or the int limit. */
	const char *request; /**< Request the limit bounds; "" when it is the session's. */
};

/**
 * @brief What rag_chat_corpus_prompt() gives.
 */

struct rag_chat_corpus_prompt_result {
	const char *system_instructions; /**< The corpus's domain prompt, or the generic one. */
	const char *system_source;       /**< The prompt file, or "built_in_adhoc_prompt". */
	const char *global_rules;        /**< Rules that apply to this session. */
	const char *project_rules;       /**< Rules of the session's own corpus. */
};

/**
 * @brief Gives the provider recorded with the session's turns.
 *
 * @return The provider of the model backend; NULL until the backend exists.
 */

const char *rag_chat_trace_provider(void);

/**
 * @brief Gives the model recorded with the session's turns.
 *
 * @return The backend's model, else the name the server reported; NULL
 *         until the model is known.
 */

const char *rag_chat_trace_model(void);

/**
 * @brief Gives the per-turn tool budget /budget set for the session.
 *
 * @return A dict whose "session" key holds the int limit, or None to leave
 *         SPEAR_MAX_COMMANDS in charge. Shared: /budget changes it in place.
 */

sp_val *rag_chat_turn_budget(void);

/**
 * @brief Parses a /budget line.
 *
 * "/budget" shows the limit ("show", ""), "/budget off" clears it
 * (None, ""), "/budget N" sets it for every turn (N, "") and
 * "/budget N <request>" bounds that one request (N, request).
 *
 * @param line  The line, starting with "/budget".
 * @return The limit and the request; NULL when the line is malformed.
 */

struct rag_chat_parse_budget_command_result *rag_chat_parse_budget_command(const char *line);

/**
 * @brief Builds the operator's fine-tuning control plane.
 *
 * Never exposed to the model through the tool registry.
 *
 * @return The controller over the session's training data, with the
 *         execution configuration of the state directory when it has one;
 *         NULL with a pending error.
 * @exception OSError when the execution configuration cannot be read.
 * @exception ValueError when it is not JSON (JSONDecodeError); also what
 *            its validation raises (TrainingLauncherError).
 */

TrainingController *rag_chat_operator_training_controller(void);

/**
 * @brief Builds the compaction policy of a task from the environment.
 *
 * Automatic compaction, tuned by the SPEAR_COMPACTION_* variables.
 *
 * @return The policy; the default one when a variable does not parse or
 *         holds a value the policy refuses.
 */

CompactionPolicy *rag_chat_compaction_policy_from_environment(void);

/**
 * @brief Gives the session corpus's prompt and rules.
 *
 * A corpus may declare a domain prompt of its own; the generic one is used
 * otherwise, and when the declared file cannot be read (a warning says so).
 *
 * @return The instructions, their source, the global rules and the corpus
 *         rules; NULL with a pending error.
 * @exception OSError when a rule file cannot be read.
 */

struct rag_chat_corpus_prompt_result *rag_chat_corpus_prompt(void);

/**
 * @brief Forgets what the last answer engaged.
 *
 * The turn a follow-up would refer back to is gone with the history
 * (/clear) or belongs to another conversation (/session switch).
 */

void rag_chat_reset_conversation_state(void);

/**
 * @brief Points the history at a conversation and holds its lock.
 *
 * @param name  The conversation; NULL for the default one.
 * @param lock  The session's lock.
 * @return 0, or -1 with a pending error.
 * @exception ConversationError when the name is invalid or the conversation
 *            is open in another process.
 * @exception OSError when the lock file cannot be created.
 */

int rag_chat_use_conversation(const char *name, ConversationLock *lock);

/**
 * @brief Runs /session: lists, creates, switches to or removes a named conversation.
 *
 * A request that cannot be honoured is reported on the terminal and leaves
 * the session as it was.
 *
 * @param argument  What follows "/session" on the line.
 * @param history   The conversation in progress, a list.
 * @param lock      The session's lock.
 * @return The history to continue with: the one given, or that of the
 *         conversation switched to; NULL with a pending error.
 * @exception OSError when a history file cannot be read or written.
 */

sp_val *rag_chat_session_command(const char *argument, sp_val *history,
				 ConversationLock *lock);

/**
 * @brief Gives the training episode of the exchange at the end of the history.
 *
 * It is the one its answer was recorded with, not the last one run: /undo
 * and a direct command both leave the last session pointing at an answer
 * that is no longer the one being rated.
 *
 * @param store            The training store.
 * @param history          The conversation, a list that is not empty.
 * @param last_session_id  Session of the last answered turn, used when the
 *                         last message names none; NULL for none.
 * @return The episode id; NULL when the exchange has no session or no
 *         episode. A NULL return is an error only when sp_err() says so.
 * @exception IndexError when the history is empty; also what the store
 *            raises.
 */

const char *rag_chat_exchange_episode(TrainingStore *store, const sp_val *history,
				      const char *last_session_id);

/**
 * @brief Entry point of spear-chat.
 *
 * Prints the banner, opens the session's corpus, conversation and model
 * backend, then reads the operator's lines until end of input, running
 * each as a command or as a turn of the model.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: 0, also when the session could not start for a
 *         reason already reported on the terminal.
 */

int rag_chat_main(int argc, char **argv);

#endif
