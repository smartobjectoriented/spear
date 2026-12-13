/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Small provider-neutral cooperative cancellation primitives.
 */

#include <pthread.h>

#include <client/runtime/cancellation.h>
#include <common/sp_thread.h>

SP_EXC_DEFINE(OperationCancelled, RuntimeError);

/**
 * @brief Cancellation state a source owns and its tokens read.
 */

struct cancellation_state {
	struct sp_event *event;		/**< Set once cancellation is requested. */
	struct sp_lock *lock;		/**< Serializes the requests. */
	const char *reason;		/**< NULL until cancelled. */
	enum cancellation_scope scope;	/**< CANCELLATION_SCOPE_NONE until cancelled. */
};

static pthread_once_t never_cancelled_once = PTHREAD_ONCE_INIT;
static struct cancellation_token *never_cancelled;

/**
 * @brief Gives the serialized name of a scope.
 *
 * @param scope  Scope.
 * @return "operation" or "task"; NULL for CANCELLATION_SCOPE_NONE.
 */

const char *cancellation_scope_str(enum cancellation_scope scope)
{
	switch (scope) {
	case CANCELLATION_SCOPE_OPERATION:
		return "operation";
	case CANCELLATION_SCOPE_TASK:
		return "task";
	default:
		return NULL;
	}
}

/**
 * @brief Reads a scope from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the scope when the name is known.
 * @return true for "operation" and "task".
 */

bool cancellation_scope_parse(const char *text, enum cancellation_scope *out)
{
	if (sp_streq(text, "operation")) {
		*out = CANCELLATION_SCOPE_OPERATION;

		return true;
	}

	if (sp_streq(text, "task")) {
		*out = CANCELLATION_SCOPE_TASK;

		return true;
	}

	return false;
}

/**
 * @brief Raises OperationCancelled with its message and payload.
 *
 * @param reason  Why the work was cancelled.
 * @param scope   What the cancellation stops.
 * @return Always NULL.
 * @exception OperationCancelled always.
 */

void *operation_cancelled_raise(const char *reason, enum cancellation_scope scope)
{
	sp_val *payload = spv_dict_of("reason", spv_str(reason),
				      "scope", spv_str(cancellation_scope_str(scope)), NULL);

	return sp_raise_with(&OperationCancelled, payload, "%s", sp_or(reason, ""));
}

/**
 * @brief Creates a state nothing has cancelled.
 *
 * @return The state.
 */

static struct cancellation_state *cancellation_state_new(void)
{
	struct cancellation_state *state = SP_NEW(struct cancellation_state);

	state->event = sp_event_new();
	state->lock = sp_lock_new();

	return state;
}

/**
 * @brief Wraps a state in a token.
 *
 * @param state  State to read.
 * @return The token.
 */

static struct cancellation_token *token_of_state(struct cancellation_state *state)
{
	struct cancellation_token *self = SP_NEW(struct cancellation_token);

	self->state = state;

	return self;
}

/**
 * @brief Creates a token nothing can cancel.
 *
 * @return The token, with a state of its own that no source owns.
 */

struct cancellation_token *cancellation_token_new(void)
{
	return token_of_state(cancellation_state_new());
}

/**
 * @brief Picks the side of a linked token that answers for it.
 *
 * The parent wins when both are cancelled: its reason is the one that
 * explains the whole tree stopping.
 *
 * @param self  Linked token.
 * @return The parent when it is cancelled, the local token otherwise.
 */

static const struct cancellation_token *linked_side(const struct cancellation_token *self)
{
	return cancellation_token_is_cancelled(self->parent) ? self->parent : self->local;
}

/**
 * @brief Tells whether cancellation was requested.
 *
 * Safe to call from any thread.
 *
 * @param self  Token.
 * @return true once the token, or for a linked token either side, is cancelled.
 */

bool cancellation_token_is_cancelled(const struct cancellation_token *self)
{
	if (!self)
		return false;

	if (!self->state)
		return cancellation_token_is_cancelled(self->parent) ||
		       cancellation_token_is_cancelled(self->local);

	return sp_event_is_set(self->state->event);
}

/**
 * @brief Gives the reason of the cancellation.
 *
 * For a linked token the parent's reason wins when both sides are cancelled.
 *
 * @param self  Token.
 * @return The reason; NULL while not cancelled.
 */

const char *cancellation_token_reason(const struct cancellation_token *self)
{
	if (!self)
		return NULL;

	if (!self->state)
		return cancellation_token_reason(linked_side(self));

	return self->state->reason;
}

/**
 * @brief Gives the scope of the cancellation.
 *
 * @param self  Token.
 * @return The scope; CANCELLATION_SCOPE_NONE while not cancelled.
 */

enum cancellation_scope cancellation_token_scope(const struct cancellation_token *self)
{
	if (!self)
		return CANCELLATION_SCOPE_NONE;

	if (!self->state)
		return cancellation_token_scope(linked_side(self));

	return self->state->scope;
}

/**
 * @brief Raises when the token is cancelled.
 *
 * A missing reason reads "operation cancelled" and a missing scope is the task.
 *
 * @param self  Token.
 * @return 0 when not cancelled, -1 with a pending error otherwise.
 * @exception OperationCancelled when the token is cancelled.
 */

int cancellation_token_raise_if_cancelled(const struct cancellation_token *self)
{
	enum cancellation_scope scope;

	if (!cancellation_token_is_cancelled(self))
		return 0;

	scope = cancellation_token_scope(self);
	operation_cancelled_raise(sp_or(cancellation_token_reason(self), "operation cancelled"),
				  scope != CANCELLATION_SCOPE_NONE ? scope
								   : CANCELLATION_SCOPE_TASK);

	return -1;
}

/**
 * @brief Creates a source and its token, not cancelled.
 *
 * @return The source.
 */

struct cancellation_source *cancellation_source_new(void)
{
	struct cancellation_source *self = SP_NEW(struct cancellation_source);

	self->state = cancellation_state_new();
	self->token = token_of_state(self->state);

	return self;
}

/**
 * @brief Requests cancellation once.
 *
 * Safe to call from any thread. Later requests change neither the reason nor
 * the scope.
 *
 * @param self    Source.
 * @param reason  Why; NULL or blank reads "cancellation requested".
 * @param scope   What to stop; callers without a preference pass
 *                CANCELLATION_SCOPE_TASK.
 * @return true only for the first request; false with a pending error on failure.
 * @exception ValueError when the scope is not an actual scope.
 */

bool cancellation_source_cancel(struct cancellation_source *self, const char *reason,
				enum cancellation_scope scope)
{
	struct cancellation_state *state = self->state;
	const char *text;

	if (scope != CANCELLATION_SCOPE_OPERATION && scope != CANCELLATION_SCOPE_TASK) {
		sp_raise(&ValueError, "scope must be a CancellationScope");

		return false;
	}

	sp_lock_acquire(state->lock);

	if (sp_event_is_set(state->event)) {
		sp_lock_release(state->lock);

		return false;
	}

	text = sp_strip(reason ? reason : "cancellation requested");
	state->reason = sp_empty(text) ? "cancellation requested" : text;
	state->scope = scope;
	sp_event_set(state->event);
	sp_lock_release(state->lock);

	return true;
}

/**
 * @brief Links a local token under a parent token.
 *
 * @param parent  Token whose cancellation also cancels the child.
 * @param local   Token of the child's own source.
 * @return The linked token.
 */

struct linked_cancellation_token *linked_cancellation_token_new(
	const struct cancellation_token *parent, const struct cancellation_token *local)
{
	struct linked_cancellation_token *self = SP_NEW(struct linked_cancellation_token);

	self->token.parent = parent;
	self->token.local = local;

	return self;
}

/**
 * @brief Tells whether the parent or the local token is cancelled.
 *
 * @param self  Linked token.
 * @return true when either side is cancelled.
 */

bool linked_cancellation_token_is_cancelled(const struct linked_cancellation_token *self)
{
	return cancellation_token_is_cancelled(&self->token);
}

/**
 * @brief Gives the reason of whichever side is cancelled, the parent first.
 *
 * @param self  Linked token.
 * @return The reason; NULL while neither side is cancelled.
 */

const char *linked_cancellation_token_reason(const struct linked_cancellation_token *self)
{
	return cancellation_token_reason(&self->token);
}

/**
 * @brief Gives the scope of whichever side is cancelled, the parent first.
 *
 * @param self  Linked token.
 * @return The scope; CANCELLATION_SCOPE_NONE while neither side is cancelled.
 */

enum cancellation_scope linked_cancellation_token_scope(
	const struct linked_cancellation_token *self)
{
	return cancellation_token_scope(&self->token);
}

/**
 * @brief Creates child-local cancellation linked one-way to a parent token.
 *
 * @param parent  Token of the parent.
 * @param source  Receives the child's own source.
 * @param token   Receives the token to give the child.
 */

void cancellation_linked_cancellation(const struct cancellation_token *parent,
				      struct cancellation_source **source,
				      struct linked_cancellation_token **token)
{
	*source = cancellation_source_new();
	*token = linked_cancellation_token_new(parent, (*source)->token);
}

/**
 * @brief Creates the shared never-cancelled token; runs once.
 */

static void never_cancelled_init(void)
{
	never_cancelled = cancellation_token_new();
}

/**
 * @brief Gives the shared token that is never cancelled.
 *
 * @return The same token on every call.
 */

struct cancellation_token *cancellation_never_cancelled(void)
{
	pthread_once(&never_cancelled_once, never_cancelled_init);

	return never_cancelled;
}
