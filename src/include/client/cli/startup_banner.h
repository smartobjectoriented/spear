/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The startup banner and the help text. */

#ifndef CLI_STARTUP_BANNER_H
#define CLI_STARTUP_BANNER_H

#include <common/sp.h>

#include <client/harness/tool_primitives.h>

/**
 * @brief The usage text, with "{env_options}" where the settings table goes.
 */

extern const char startup_banner_help_text[];

/**
 * @brief Prints the usage text, the answer to `spear-chat --help`.
 *
 * The settings table in it is rendered from the flags the settings parser
 * knows, so the two cannot drift apart.
 */

void startup_banner_print_help(void);

/**
 * @brief Names the backend the banner reports: never blank, never ambiguous.
 *
 * @param provider  The model provider; "anthropic" names the Anthropic API.
 * @param api_base  Endpoint of an OpenAI-compatible backend.
 * @return "anthropic API"; else SPEAR_BACKEND_LABEL when the launcher set
 *         it; else a name derived from the port of the endpoint.
 */

const char *startup_banner_backend_label(const char *provider, const char *api_base);

/**
 * @brief Renders the banner's permissions line: the real mode, and how to change it.
 *
 * The banner is where a user learns which mode the session is in, so the
 * line names the flags that select the others.
 *
 * @param mode  The session's execution mode.
 * @return The line, terminal sequences included.
 */

char *startup_banner_permissions_row(enum execution_mode mode);

/**
 * @brief Renders the banner's line about the bound standard.
 *
 * The binding decides how every normative answer is grounded and is shared
 * by every session on the machine, so one left behind by other work is
 * shown where the other session-wide properties are. A binding the store
 * can no longer honour is reported on the line instead of failing.
 *
 * @return The line; NULL when no standard has ever been ingested or the
 *         store cannot be read. A NULL return is an error only when
 *         sp_err() says so.
 * @exception OSError when the binding file cannot be read; also what
 *            describing the retrieval raises.
 */

char *startup_banner_standard_row(void);

/**
 * @brief Renders the banner's line about where rules, skills and benches come from.
 *
 * They are relocatable, and a deployment points them outside the checkout.
 * An external directory that is missing is flagged: losing a deployment's
 * rules must not look like having none.
 *
 * @param dirs  Directory (const char *) by kind, in display order; NULL for
 *              the session's "rules", "skills" and "benches".
 * @return The line, terminal sequences included.
 */

char *startup_banner_content_row(const Map *dirs);

/**
 * @brief Prints the header in the platform gradient, before anything else.
 */

void startup_banner_banner_art(void);

/**
 * @brief Sums up what the session retrieves from, on one line.
 *
 * @param corpora  The session's retrieval set as the corpus search opens
 *                 it: one CorpusSearchCorpus * per corpus.
 * @return "<n> chunks" for a single corpus, else the total, the number of
 *         corpora and their prefixes; NULL with a pending error when a
 *         collection cannot be counted.
 */

char *startup_banner_corpus_summary(const Vec *corpora);

/**
 * @brief Describes the thinking profile every core call is sent with.
 *
 * @return The profile as configured in the environment, or
 *         "invalid (<reason>)" when that configuration is wrong.
 */

char *startup_banner_thinking_row(void);

/**
 * @brief Prints the startup banner and the line of commands under it.
 *
 * @param collection  The session's retrieval set, as for
 *                    startup_banner_corpus_summary(); NULL or empty when the
 *                    session has no retrieval.
 * @param history     The loaded conversation, a list.
 * @param n_rules     Number of rules injected on every request.
 * @param model_name  The model, as shown.
 * @param n_mem       Number of active knowledge records; 0 leaves them out.
 * @param thinking    Thinking profile of the backend; NULL describes the
 *                    configured one.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the current directory is gone; also what the
 *            rows raise (a collection that cannot be counted, a binding
 *            file that cannot be read).
 */

int startup_banner_banner(const Vec *collection, const sp_val *history,
			  int64_t n_rules, const char *model_name, int64_t n_mem,
			  const char *thinking);

#endif
