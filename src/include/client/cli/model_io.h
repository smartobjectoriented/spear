/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The model backend, the context window and one chat completion request.
 */

#ifndef CLI_MODEL_IO_H
#define CLI_MODEL_IO_H

#include <common/sp.h>

class ModelBackend;
class OpenaiClient;
class Spinner;

/**
 * @brief Reads the provider and the model named on the command line.
 *
 * Understands `--provider X`, `--provider=X`, `--model X` and `--model=X`;
 * the last occurrence of each wins and everything else is ignored.
 *
 * @param argv      The arguments after the program name.
 * @param provider  Receives "openai-compatible" (the default) or "anthropic".
 * @param model     Receives the model name, or NULL when none was given.
 * @return 0, or -1 with a pending error.
 * @exception ModelBackendConfigurationError when the provider is neither of the two.
 */

int model_io_model_provider_from_argv(const Strv *argv, const char **provider,
				      const char **model);

/** @brief Where to get the `ant` program, quoted when it is not on PATH. */

#define MODEL_IO_ANT_INSTALL_HINT \
	"install it from https://github.com/anthropics/anthropic-cli/releases " \
	"(linux_amd64 tarball, extract `ant` into ~/.local/bin)"

/**
 * @brief Offers an interactive `ant auth login` when no Anthropic credential resolves.
 *
 * Opening a browser is an outward-facing side effect, so it is proposed and
 * never automatic, and only on a terminal. The login runs as a plain child
 * process outside the tool sandbox: it is session setup, like starting the
 * model server.
 *
 * @return 0 when a credential is available, or -1 with a pending error.
 * @exception ModelBackendConfigurationError when standard input is not a
 *            terminal, the operator declined, `ant` is missing or could not
 *            run, or the sign-in did not complete.
 */

int model_io_offer_anthropic_login(void);

/**
 * @brief Builds the model backend the command line and the environment ask for.
 *
 * A replayed session needs no provider at all: no login is offered, no server
 * is contacted, no key is read, and the recording's conditions configure the
 * runtime before the first call. Otherwise the provider's backend is built and
 * wrapped for recording when the environment asks for it.
 *
 * @param argv      The arguments after the program name.
 * @param provider  Receives the provider name, as model_io_model_provider_from_argv().
 * @return The backend; NULL with a pending error.
 * @exception ModelBackendConfigurationError on a bad provider or a failed sign-in.
 * @exception ReplayConditionsError when a recording of the agent core states no conditions.
 */

ModelBackend *model_io_create_model_backend(const Strv *argv,
						    const char **provider);

/**
 * @brief Makes a text history strictly alternate between user and assistant.
 *
 * Merges consecutive messages of the same role with a blank line between them
 * and drops the empty ones: the chat template malforms the prompt otherwise.
 *
 * @param history  A list of {"role", "content"} dicts.
 * @return A new list of new {"role", "content"} dicts.
 */

sp_val *model_io_sanitize_history(const sp_val *history);

/** @brief The context window assumed when nothing states one, in tokens. */

#define MODEL_IO_DEFAULT_CTX 32768

/**
 * @brief Gives the context window the session plans against, in tokens.
 *
 * Starts as SPEAR_CTX when the environment sets it, else MODEL_IO_DEFAULT_CTX,
 * until model_io_set_ctx_limit() says otherwise.
 *
 * @return The window; 0 with a pending error on the first call when SPEAR_CTX
 *         is not an integer.
 * @exception ValueError when SPEAR_CTX is not an integer.
 */

int64_t model_io_ctx_limit(void);

/**
 * @brief Sets the context window the session plans against.
 *
 * @param tokens  The window, in tokens.
 */

void model_io_set_ctx_limit(int64_t tokens);

/**
 * @brief Says where the context window came from.
 *
 * Starts as "SPEAR_CTX" or "default", so that a fallback is never mistaken
 * for what the server reported.
 *
 * @return The source.
 */

const char *model_io_ctx_source(void);

/**
 * @brief Sets where the context window came from.
 *
 * @param source  The source, as it is to be shown.
 */

void model_io_set_ctx_source(const char *source);

/**
 * @brief Asks the model server which context window it serves.
 *
 * Tries `/props` (per-slot n_ctx) and then `/v1/models` (max_model_len) under
 * the server's root, the base URL without its trailing `/v1`. A training
 * length is not what the server serves and is never used.
 *
 * @param api_base  The server's base URL.
 * @param timeout   Seconds allowed per request; 5 unless the caller needs another.
 * @param where     Receives the endpoint that stated the window, or, when none
 *                  did, the reasons joined with "; ".
 * @return The window in tokens, or 0 when the server did not state one.
 */

int64_t model_io_served_context_window(const char *api_base, double timeout, const char **where);

/**
 * @brief Asks a server for its context window on behalf of model_io_resolve_context_window().
 *
 * @param ctx       The caller's own state.
 * @param api_base  The server's base URL.
 * @param where     Receives the endpoint, or the reason nothing was stated.
 * @return The window in tokens, or 0 when none was stated.
 */

typedef int64_t (*model_io_discover_fn)(void *ctx, const char *api_base, const char **where);

/**
 * @brief Settles the context window: an explicit SPEAR_CTX, else the server, else the default.
 *
 * The source is reported as it is. A fallback says it is a fallback and why;
 * it is never presented as something the server said.
 *
 * @param env           The environment as a dict of strings; NULL for the process's own.
 * @param api_base      The server's base URL.
 * @param provider      Provider name; NULL for "openai-compatible". The
 *                      "anthropic" provider is not asked.
 * @param discover      Asks the server; NULL for model_io_served_context_window()
 *                      with its usual timeout.
 * @param discover_ctx  Passed to @p discover.
 * @param source        Receives "SPEAR_CTX", "server <endpoint>" or "default: <why>".
 * @return The window in tokens; 0 with a pending error.
 * @exception ValueError when SPEAR_CTX is set and is not an integer.
 */

int64_t model_io_resolve_context_window(const sp_val *env, const char *api_base,
					const char *provider, model_io_discover_fn discover,
					void *discover_ctx, const char **source);

/**
 * @brief Shrinks a request so that the prompt and the reply fit the context window.
 *
 * Content is only ever shortened, and no message is dropped, so an assistant
 * tool call always keeps its tool reply. Trim order: the retrieved context at
 * the end of the system message, then large tool results, then the oldest
 * history bodies, the last three messages excepted.
 *
 * @param messages  A list of chat-completion message dicts; left untouched.
 * @param max_out   Tokens reserved for the reply.
 * @return A new list of shallow duplicates of the messages, shortened as needed.
 */

sp_val *model_io_enforce_ctx_budget(const sp_val *messages, int64_t max_out);

/**
 * @brief Turns a persisted text history into typed conversation messages.
 *
 * @param history  A list of {"role", "content"} dicts.
 * @return A vector of ConversationMessage *, each with one text block.
 */

Vec *model_io_canonical_history(const sp_val *history);

/**
 * @brief Runs one streaming chat completion with native tool calls.
 *
 * Waits out a server that is still loading its model or not up yet (up to 120
 * attempts, five seconds apart), retries a tool call the server could not
 * parse up to three times, and cuts the reply when the same long line repeats
 * eight times in a row. The request is first shrunk to the context window.
 *
 * @param client     The chat-completions client.
 * @param messages   A list of chat-completion message dicts.
 * @param use_tools  Offers the session's tools (tool_routing_tools()).
 * @param spinner    Shown the loading state and the live token count; may be NULL.
 * @param text       Receives the reply's text.
 * @param calls      Receives a list of {"id", "name", "arguments"} dicts,
 *                   ordered by tool-call index, arguments as a JSON string.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError when the server never became ready, or kept
 *            emitting an unparseable tool call.
 * @exception APIStatusError for any other error status of the server.
 */

int model_io_chat_once(OpenaiClient *client, const sp_val *messages, bool use_tools,
		       Spinner *spinner, char **text, sp_val **calls);

/**
 * @brief Gives the path of the editable tool-usage rules.
 *
 * @return `tool-guide.md` in the application directory.
 */

const char *model_io_tool_guide_file(void);

/** @brief The tool-usage rules used when the guide file is missing or empty. */

#define MODEL_IO_TOOL_GUIDE_FALLBACK \
	(char*)"\n\n## Tool usage rules\n" \
	"- Never invent command output; never claim a fix is applied unless a " \
	"tool result confirms it.\n" \
	"- Always answer in the language of the user's question."

/**
 * @brief Reads the tool-usage rules from the guide file.
 *
 * @return Two newlines followed by the file's stripped content, or
 *         MODEL_IO_TOOL_GUIDE_FALLBACK when the file is unreadable or empty;
 *         NULL with a pending error when the file is not valid UTF-8.
 * @exception UnicodeDecodeError when the file is not valid UTF-8.
 */

char *model_io_load_tool_guide(void);

/**
 * @brief Gives the session's tool-usage rules, loaded once on first use.
 *
 * @return The rules, as model_io_load_tool_guide() returned them.
 */

const char *model_io_tool_guide(void);

#endif
