/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP as a capability provider: the stdio transport, tools only.
 *
 * The part of the Model Context Protocol a provider needs here is small:
 * initialize, tools/list (paginated) and tools/call, as newline-delimited
 * JSON-RPC 2.0 over the server's stdin and stdout. Server prompts and
 * resources are not requested: nothing a server offers reaches a turn
 * except as a capability.
 *
 * The server is started from its registered command, with only the
 * environment the registration names, and lives as long as the provider.
 * One protocol version is spoken, and a server that answers with another is
 * refused rather than spoken to on assumptions.
 */

#ifndef HARNESS_MCP_MCP_PROVIDER_H
#define HARNESS_MCP_MCP_PROVIDER_H

#include <common/sp.h>

struct capability_provider;
struct invocation;
struct provider_config;

/** The one protocol version spoken. */

#define MCP_PROVIDER_PROTOCOL_VERSION "2025-06-18"

/**
 * @brief How this client names itself to a server.
 *
 * @return The clientInfo dict: {"name": "spear", "version": "1"}.
 */

sp_val *mcp_provider_client(void);

/**
 * @brief The server process, its reader thread and the request state; private.
 */

struct mcp_provider_io;

/**
 * @brief One registered MCP server, spoken to over stdio.
 */

struct mcp_provider {
	const struct provider_config *config; /**< The registration. */
	const char *id;                       /**< The registration's id. */
	struct sp_strv *skipped;              /**< Why tools were left out of the last listing. */
	const char *cwd;                      /**< Directory the server starts in; NULL inherits. */
	struct mcp_provider_io *io;           /**< Private. */
};

/**
 * @brief Builds a provider; the server starts at the first listing or call.
 *
 * @param config  The registration.
 * @param cwd     Directory the server starts in; NULL inherits the current one.
 * @return The provider.
 */

struct mcp_provider *mcp_provider_new(const struct provider_config *config, const char *cwd);

/**
 * @brief Every tool the server declares, as capabilities.
 *
 * Cached until the connection is renewed. A tool the registration denies is
 * left out, and so is one whose declaration is unusable, with the reason
 * added to `skipped`; the rest stand.
 *
 * @param self  The provider.
 * @return A vector of struct capabilities_capability *; NULL with a pending
 *         error on failure.
 * @exception CapabilityUnavailable when the server cannot start or is gone.
 * @exception CapabilityTimeout when the server does not answer in time.
 * @exception CapabilityProtocolError when the server speaks another protocol
 *            version or answers without a usable result.
 * @exception CapabilityError when the server answers with an error.
 */

struct sp_vec *mcp_provider_list(struct mcp_provider *self);

/**
 * @brief Calls one tool of the server.
 *
 * The text blocks of the answer are joined, other blocks are named as
 * omitted, the files the answer links in the registration's linked-files
 * directory are shown after it, and the whole is bounded to the
 * registration's result limit.
 *
 * @param self       The provider.
 * @param name       Tool name, as the server declares it.
 * @param arguments  The call's arguments, a dict.
 * @return The invocation result; NULL with a pending error on failure.
 * @exception CapabilityUnavailable when the server cannot start or is gone.
 * @exception CapabilityTimeout when the server does not answer in time.
 * @exception CapabilityProtocolError when the answer has no usable content.
 * @exception CapabilityError when the server answers with an error.
 */

struct invocation *mcp_provider_invoke(struct mcp_provider *self, const char *name,
				       const sp_val *arguments);

/**
 * @brief Stops the server and forgets what it listed.
 *
 * @param self  The provider.
 */

void mcp_provider_close(struct mcp_provider *self);

/**
 * @brief The provider for a registration, behind the capability provider interface.
 *
 * @param config  The registration.
 * @param cwd     Directory the server starts in; NULL inherits the current one.
 * @return The provider, bound to a new struct mcp_provider; NULL with a
 *         pending error on failure.
 * @exception CapabilityError when the registration's protocol and transport
 *            are not MCP over stdio.
 */

struct capability_provider *mcp_provider_provider_for(const struct provider_config *config,
						      const char *cwd);

#endif
