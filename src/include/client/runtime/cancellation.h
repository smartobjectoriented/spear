/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Small provider-neutral cooperative cancellation primitives.
 *
 * A source latches a cancellation request once; tokens are the read-only view
 * handed to the components that have to stop.
 */

#ifndef RUNTIME_CANCELLATION_H
#define RUNTIME_CANCELLATION_H

#include <common/sp.h>

class CancellationSource;
class CancellationToken;
class LinkedCancellationToken;

/**
 * @brief How much a cancellation stops.
 */

enum cancellation_scope {
	CANCELLATION_SCOPE_NONE,	/**< No scope: nothing was cancelled. Has no name. */
	CANCELLATION_SCOPE_OPERATION,
	CANCELLATION_SCOPE_TASK,
};

/**
 * @brief Gives the serialized name of a scope.
 *
 * @param scope  Scope.
 * @return "operation" or "task"; NULL for CANCELLATION_SCOPE_NONE.
 */

const char *cancellation_scope_str(enum cancellation_scope scope);

/**
 * @brief Reads a scope from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the scope when the name is known.
 * @return true for "operation" and "task".
 */

bool cancellation_scope_parse(const char *text, enum cancellation_scope *out);

/**
 * Raised where a cancelled token is checked; derives from RuntimeError.
 *
 * The message is the reason and the payload is a dict with "reason" and
 * "scope" (the serialized scope name).
 */

SP_EXC_DECLARE(OperationCancelled);

/**
 * @brief Raises OperationCancelled with its message and payload.
 *
 * @param reason  Why the work was cancelled.
 * @param scope   What the cancellation stops.
 * @return Always NULL.
 * @exception OperationCancelled always.
 */

void *operation_cancelled_raise(const char *reason, enum cancellation_scope scope);

struct cancellation_state;

/**
 * @brief Read-only view of cancellation state shared with runtime components.
 *
 * A plain token reads its own state. A linked token has none and answers from
 * @c parent and @c local instead; the functions below handle both, and read
 * a NULL token as never cancelled.
 */

class CancellationToken {
public:
	struct cancellation_state *state;		/**< Internal; NULL when linked. */
	const CancellationToken *parent;	/**< Linked token only. */
	const CancellationToken *local;		/**< Linked token only. */

	/**
	 * @brief Creates a token nothing can cancel.
	 *
	 * @return The token, with a state of its own that no source owns.
	 */

	static CancellationToken *create();

	/**
	 * @brief Tells whether cancellation was requested.
	 *
	 * Safe to call from any thread.
	 *
	 * @param self  Token.
	 * @return true once the token, or for a linked token either side, is cancelled.
	 */

	static bool is_cancelled(const CancellationToken *self);

	/**
	 * @brief Gives the reason of the cancellation.
	 *
	 * For a linked token the parent's reason wins when both sides are cancelled.
	 *
	 * @param self  Token.
	 * @return The reason; NULL while not cancelled.
	 */

	static const char *reason(const CancellationToken *self);

	/**
	 * @brief Gives the scope of the cancellation.
	 *
	 * @param self  Token.
	 * @return The scope; CANCELLATION_SCOPE_NONE while not cancelled.
	 */

	static enum cancellation_scope scope(const CancellationToken *self);

	/**
	 * @brief Raises when the token is cancelled.
	 *
	 * A missing reason reads "operation cancelled" and a missing scope is the task.
	 *
	 * @return 0 when not cancelled, -1 with a pending error otherwise.
	 * @exception OperationCancelled when the token is cancelled.
	 */

	int raise_if_cancelled() const;
};

/**
 * @brief Owner of a cancellation state: the only way to cancel its token.
 */

class CancellationSource {
public:
	struct cancellation_state *state;	/**< Internal. */
	CancellationToken *token;	/**< View to hand out. */

	/**
	 * @brief Creates a source and its token, not cancelled.
	 *
	 * @return The source.
	 */

	static CancellationSource *create();

	/**
	 * @brief Requests cancellation once.
	 *
	 * Safe to call from any thread. Later requests change neither the reason nor
	 * the scope.
	 *
	 * @param reason  Why; NULL or blank reads "cancellation requested".
	 * @param scope   What to stop; callers without a preference pass
	 *                CANCELLATION_SCOPE_TASK.
	 * @return true only for the first request; false with a pending error on failure.
	 * @exception ValueError when the scope is not an actual scope.
	 */

	bool cancel(const char *reason, enum cancellation_scope scope);
};

/**
 * @brief A child token cancelled by either its parent or its private source.
 *
 * The link is one-way: cancelling a child never touches its parent. Pass
 * @c &linked->token wherever a CancellationToken is expected.
 */

class LinkedCancellationToken {
public:
	CancellationToken token;

	/**
	 * @brief Links a local token under a parent token.
	 *
	 * @param parent  Token whose cancellation also cancels the child.
	 * @param local   Token of the child's own source.
	 * @return The linked token.
	 */

	static LinkedCancellationToken *create(const CancellationToken *parent,
							const CancellationToken *local);

	/**
	 * @brief Tells whether the parent or the local token is cancelled.
	 *
	 * @param self  Linked token.
	 * @return true when either side is cancelled.
	 */

	static bool is_cancelled(const LinkedCancellationToken *self);

	/**
	 * @brief Gives the reason of whichever side is cancelled, the parent first.
	 *
	 * @param self  Linked token.
	 * @return The reason; NULL while neither side is cancelled.
	 */

	static const char *reason(const LinkedCancellationToken *self);

	/**
	 * @brief Gives the scope of whichever side is cancelled, the parent first.
	 *
	 * @param self  Linked token.
	 * @return The scope; CANCELLATION_SCOPE_NONE while neither side is cancelled.
	 */

	static enum cancellation_scope scope(const LinkedCancellationToken *self);
};

/**
 * @brief Creates child-local cancellation linked one-way to a parent token.
 *
 * @param parent  Token of the parent.
 * @param source  Receives the child's own source.
 * @param token   Receives the token to give the child.
 */

void cancellation_linked_cancellation(const CancellationToken *parent,
				      CancellationSource **source,
				      LinkedCancellationToken **token);

/**
 * @brief Gives the shared token that is never cancelled.
 *
 * @return The same token on every call.
 */

CancellationToken *cancellation_never_cancelled(void);

/** The shared token that is never cancelled, as an expression. */

#define CANCELLATION_NEVER_CANCELLED (cancellation_never_cancelled())

#endif
