/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Native web search for SPEARKA's tool layer.
 *
 * The operator's web command and the model-facing search handler both need
 * a bounded, validated list of sources from a search provider, formatted
 * the same way. This module is that provider adapter.
 *
 * A controller-configured SPEARKA_BRAVE_API_KEY selects the official Brave
 * Search API; without it the keyless backends are used. A configured API is
 * not retried or silently switched on failure.
 *
 *   - Explicit backends, bounded attempts: one backend per attempt.
 *   - No invented URL resolution: a result whose link is not an absolute
 *     http(s) URL with a host is dropped, not repaired.
 *   - Distinct failure outcomes: "no results", "provider failure" and
 *     "malformed only" are different facts and are reported differently.
 */

#ifndef HARNESS_WEB_WEB_SEARCH_H
#define HARNESS_WEB_WEB_SEARCH_H

#include <common/sp.h>

/** Hard cap on provider attempts for a single search. */

#define WEB_SEARCH_MAX_ATTEMPTS 2

/** Timeout of one keyless attempt, in seconds. */

#define WEB_SEARCH_ATTEMPT_TIMEOUT 10

/** Endpoint of the Brave Search API. */

#define WEB_SEARCH_BRAVE_ENDPOINT "https://api.search.brave.com/res/v1/web/search"

/** Largest API response accepted, in bytes. */

#define WEB_SEARCH_MAX_RESPONSE_BYTES (2 * 1024 * 1024)

/** Search failed or was incomplete. Distinct from no results. */

SP_EXC_DECLARE(SearchProviderError);

/** Results were returned but all URLs were malformed or unusable. */

SP_EXC_DECLARE(NoUsableSourcesError);

/**
 * @brief The keyless backends, in the order they are tried.
 *
 * @return "yandex", then "mojeek"; not to be modified.
 */

const Strv *web_search_search_backends(void);

/**
 * @brief Searches the web and returns validated, deduplicated results.
 *
 * "No results" is an answer and returns an empty list; a provider failure
 * or malformed-only results are not, and raise.
 *
 * @param query        The query; NULL or blank returns an empty list.
 * @param max_results  Most results wanted, clamped to 1..20; callers wanting
 *                     the default pass 6.
 * @return A list of dicts with the keys title, url and snippet, and
 *         published when the provider gave a date or age; NULL with a pending
 *         error on failure.
 * @exception SearchProviderError when every bounded attempt failed, or the
 *            search was incomplete and found nothing usable.
 * @exception NoUsableSourcesError when results came back but every URL was
 *            malformed or unusable.
 */

sp_val *web_search_search_web(const char *query, int64_t max_results);

/**
 * @brief Formats results the way the tool handler and the source display expect.
 *
 * The layout is a contract: a numbered title line, the URL on its own
 * line, the provider's date or age on a separate line when present, then
 * the snippet; results are separated by one empty line.
 *
 * @param results  A list from web_search_search_web().
 * @return The formatted text; "" for an empty list.
 */

char *web_search_format_results(const sp_val *results);

#endif
