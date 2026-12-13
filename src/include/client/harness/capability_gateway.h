/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The control plane's door to external capabilities.
 *
 * The coding core's surface is six tools and stays six. A turn that may use
 * external capabilities reaches them through its terminal, with one command
 * that SPEAR answers itself and never hands to a shell:
 *
 *     spear-capability list
 *     spear-capability describe <id>
 *     spear-capability invoke <id> '<arguments as one JSON object>'
 *
 * Every call is judged here, against this turn's own decision (which
 * providers its workspace and task class admit), never against what a
 * provider or a result claims. A capability is executable only with the
 * arguments its schema declares; an indexed one that has not been described
 * is answered with its description when they do not fit, so a call that does
 * fit costs no second round trip. A WRITE capability runs only if the
 * deployment allows it and the session's permission mode agrees.
 */

#ifndef HARNESS_CAPABILITY_GATEWAY_H
#define HARNESS_CAPABILITY_GATEWAY_H

#include <common/sp.h>

#include <client/harness/capabilities.h>
#include <client/harness/host_commands.h>

struct trace_emitter;

/** @brief The host command the gateway answers. */

#define CAPABILITY_GATEWAY_COMMAND "spear-capability"

/** @brief Longest gateway command answered, in code points. */

#define CAPABILITY_GATEWAY_MAX_COMMAND_CHARS HOST_COMMANDS_MAX_COMMAND_CHARS

/*
 * How each refusal or failure is recorded: the "outcome" of an
 * external_capability_failed event. A successful call is recorded as
 * external_capability_invoked.
 */

/** @brief Outcome: the command is not one plain gateway command. */

#define CAPABILITY_GATEWAY_SYNTAX "syntax"

/** @brief Outcome: no such capability is available to the task. */

#define CAPABILITY_GATEWAY_UNKNOWN "unknown"

/** @brief Outcome: the arguments did not fit a capability not yet described. */

#define CAPABILITY_GATEWAY_NOT_DESCRIBED "not_described"

/** @brief Outcome: the arguments did not fit a described capability. */

#define CAPABILITY_GATEWAY_VALIDATION "validation"

/** @brief Outcome: the call may not run. */

#define CAPABILITY_GATEWAY_REFUSED "refused"

/** @brief Outcome: the provider could not be started, or went away. */

#define CAPABILITY_GATEWAY_UNAVAILABLE "unavailable"

/** @brief Outcome: the provider did not answer in time. */

#define CAPABILITY_GATEWAY_TIMEOUT "timeout"

/** @brief Outcome: the provider failed in any other way. */

#define CAPABILITY_GATEWAY_PROVIDER_ERROR "provider_error"

/**
 * @brief Tells whether a terminal command is addressed to the gateway.
 *
 * Once it is, the gateway answers it, with a result or a refusal, and no
 * shell sees it. Recognised as host_commands_recognised() recognises every
 * command SPEAR answers.
 *
 * @param command  The terminal command; NULL reads as "".
 * @return true when the command addresses spear-capability.
 */

bool capability_gateway_is_capability_command(const char *command);

/**
 * @brief Starts the provider of one registration.
 *
 * @param ctx     The pointer given with the factory.
 * @param config  Registration of the provider.
 * @param cwd     Directory the provider starts in; NULL inherits the current one.
 * @return The provider; NULL with a pending error.
 */

typedef struct capability_provider *(*capability_gateway_factory_fn)(
	void *ctx, const struct provider_config *config, const char *cwd);

/**
 * @brief The deployment's providers for one session: started on first use,
 *        listed once per connection, and closed together.
 */

struct registry {
	struct sp_map *configs;                /**< Provider id to struct provider_config *. */
	capability_gateway_factory_fn factory; /**< Private. */
	void *factory_ctx;                     /**< Private. */
	const char *cwd;                       /**< Private. */
	struct sp_map *providers;              /**< Private: the providers started so far. */
};

/**
 * @brief Builds the registry of a session.
 *
 * @param configs      Vector of struct provider_config *.
 * @param factory      Starts a provider from its registration.
 * @param factory_ctx  Passed to @p factory.
 * @param cwd          Directory providers start in; NULL inherits the current one.
 * @return The registry; nothing is started yet.
 */

struct registry *registry_new(const struct sp_vec *configs, capability_gateway_factory_fn factory,
			      void *factory_ctx, const char *cwd);

/**
 * @brief Gives a registered provider, starting it on first use.
 *
 * A provider whose registration changed since it was started is closed and
 * started again.
 *
 * @param self         Registry.
 * @param provider_id  Id of the registration.
 * @return The provider; NULL with a pending error.
 * @exception KeyError when no provider is registered under that id.
 * @exception CapabilityError when the factory could not start it.
 */

struct capability_provider *registry_provider(struct registry *self, const char *provider_id);

/**
 * @brief Closes every provider started so far and forgets them.
 *
 * @param self  Registry.
 */

void registry_close(struct registry *self);

/**
 * @brief Asks the operator to approve one external write.
 *
 * @param ctx     The pointer set beside the callback.
 * @param prompt  The question, naming the capability.
 * @return true when the operator approved it.
 */

typedef bool (*capability_gateway_confirm_fn)(void *ctx, const char *prompt);

/**
 * @brief Tells whether the turn may change anything at this moment.
 *
 * @param ctx  The pointer set beside the callback.
 * @return true when a write may run.
 */

typedef bool (*capability_gateway_may_mutate_fn)(void *ctx);

/**
 * @brief One turn's (or one pass's) external capabilities.
 *
 * Mutable: the caller fills the configuration fields after gateway_new(),
 * and the gateway keeps what it listed, described and failed to reach.
 */

struct gateway {
	struct registry *registry;
	struct sp_strv *providers;    /**< The provider ids this turn admits. */
	const char *workspace;        /**< "" by default. */
	const char *phase;            /**< "" by default. */
	struct trace_emitter *trace;  /**< NULL: nothing is traced. */
	const char *task_id;          /**< "" by default. */
	const char *session_id;       /**< NULL by default. */

	/** NULL approves nothing, which is the default. */

	capability_gateway_confirm_fn confirm;
	void *confirm_ctx;

	/** NULL always allows, which is the default. */

	capability_gateway_may_mutate_fn may_mutate;
	void *may_mutate_ctx;
	bool read_only;               /**< A GENERAL turn reads, never acts. */
	struct sp_map *items;         /**< Capability id to struct capabilities_capability *. */
	struct sp_set *described;     /**< Ids whose schema the model has been shown. */
	const char *mode;             /**< CAPABILITIES_DIRECT by default. */
	struct sp_map *failed;        /**< Provider id to why it could not be listed (a string). */
	sp_val *timings;              /**< Dict: provider id to listing time, in milliseconds. */
};

/**
 * @brief Builds a gateway with its required fields.
 *
 * The other fields start at the defaults struct gateway documents, with empty
 * collections. Set them directly.
 *
 * @param registry   Registry of the session.
 * @param providers  Provider ids this turn admits; copied, NULL for none.
 * @return The gateway.
 */

struct gateway *gateway_new(struct registry *registry, const struct sp_strv *providers);

/**
 * @brief Lists the admitted providers and renders what the model is shown.
 *
 * A provider that cannot be listed is recorded in failed and traced, and the
 * turn continues without it. A family small enough is shown whole, and every
 * capability of it then counts as described.
 *
 * @param self  Gateway.
 * @return The model-visible section followed by gateway_notice(); the notice
 *         alone when nothing could be listed. NULL with a pending error.
 * @exception KeyError when an admitted provider is not registered.
 */

char *gateway_prepare(struct gateway *self);

/**
 * @brief Names the providers that could not be reached this turn.
 *
 * It offers nothing to call: the line only says so, so that a request needing
 * one is answered with "unavailable" rather than "there is none".
 *
 * @param self  Gateway.
 * @return One paragraph, or "" when every provider answered.
 */

char *gateway_notice(const struct gateway *self);

/**
 * @brief Answers one gateway command.
 *
 * Its words are split, never expanded: no variable, substitution, glob or
 * shell of any kind is involved, and the arguments are parsed as JSON.
 * Anything that is not one plain gateway command is refused. Every refusal
 * and every call is traced.
 *
 * @param self     Gateway.
 * @param command  The terminal command; NULL reads as "".
 * @param text     Receives what the model reads.
 * @return The exit code: 0 for an answer, 1 for a refusal or a failed call,
 *         2 for a command or arguments that do not fit. -1 with a pending
 *         error when something other than the provider failed.
 */

int64_t gateway_run(struct gateway *self, const char *command, const char **text);

/**
 * @brief Finds the admitted capability a model named.
 *
 * Its full id, or a bare name that exactly one admitted capability carries.
 * Never anything else.
 *
 * @param self   Gateway.
 * @param given  What the model wrote.
 * @return The capability, or NULL when the name designates none or several.
 */

struct capabilities_capability *gateway_resolve(const struct gateway *self, const char *given);

/**
 * @brief Says why arguments do not fit what a capability declares.
 *
 * They must be one JSON object, name only declared arguments, give every
 * required one, and give each the JSON type its schema declares.
 *
 * @param item       Capability.
 * @param arguments  The parsed arguments; any value.
 * @return The reason as a sentence, or "" when they fit.
 */

const char *capability_gateway_contract(const struct capabilities_capability *item,
					const sp_val *arguments);

/**
 * @brief Frames a result as what it is: data from an external system.
 *
 * @param item    Capability that was invoked.
 * @param result  What its provider answered.
 * @return The text between a line that labels it as untrusted external
 *         content and a line that closes it.
 */

char *capability_gateway_framed(const struct capabilities_capability *item,
				const struct invocation *result);

#endif
