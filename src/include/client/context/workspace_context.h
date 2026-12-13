/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The workspace a turn runs in, as one compact, explicit record.
 *
 * Everything that decides which context and which tools a turn may see starts
 * here: which project this is, whether it was registered, what it declares
 * about its build, which standards belong to it and what it binds to them.
 *
 * Identity keeps one project's material out of another. A registered project
 * is its registry name; an unregistered tree is "adhoc:<realpath>" and matches
 * no project-specific rule.
 */

#ifndef CONTEXT_WORKSPACE_CONTEXT_H
#define CONTEXT_WORKSPACE_CONTEXT_H

#include <common/sp.h>

struct project_commands;

/** Capability families a workspace may be offered. */

#define WORKSPACE_CONTEXT_CODING "CODING"
#define WORKSPACE_CONTEXT_NORMATIVE "NORMATIVE"
#define WORKSPACE_CONTEXT_GENERAL "GENERAL"

/** How a scope names a project family, beside the projects it names directly. */

#define WORKSPACE_CONTEXT_FAMILY_PREFIX "family:"

/**
 * @brief One standard a project declares or binds: its identifier and revision.
 */

struct workspace_context_standard {
	const char *id;
	const char *revision; /**< "" when the declaration names none */
};

/**
 * @brief The engaged binding as the session knows it.
 *
 * Both values are rendered as text when the workspace is built, None included.
 */

struct workspace_context_binding {
	sp_val *standard_id;
	sp_val *revision;
};

/**
 * @brief The workspace of a session.
 */

struct workspace_context {
	const char *workspace_id;
	bool registered;
	const char *root;        /**< where the tools run */
	const char *corpus_root; /**< the tree the project's corpus indexes */
	const char *kind;
	struct sp_strv *corpora; /**< this project's own federated parts */
	const char *build_command;
	const char *test_command;
	const char *build_source; /**< the registry file, or how the tree was probed */
	struct sp_vec *standards; /**< struct workspace_context_standard *, as declared */
	struct workspace_context_standard *bound_standard; /**< NULL when none is engaged */
	struct sp_strv *check_bindings;                    /**< conformance check ids */
	int64_t applicability_declarations;
	struct sp_strv *families;
	struct sp_strv *project_families; /**< declared in the registry entry */
};

/**
 * @brief Tells whether a registry name would read as a family in a scope.
 *
 * @param name  Registry name of a project.
 * @return true when the name starts with the family prefix, case ignored.
 */

bool workspace_context_reserved_project_id(const char *name);

/**
 * @brief Reads the families a registry entry declares.
 *
 * Membership is what the entry says under "families" and nothing else.
 *
 * @param spec  Registry entry of the project; NULL reads as an empty one.
 * @param bad   Receives the values that are not family names; may be NULL.
 * @return The declared families, case-folded, first occurrences in order.
 */

struct sp_strv *workspace_context_project_families(const sp_val *spec, struct sp_strv **bad);

/**
 * @brief Allocates a workspace with the default field values.
 *
 * @return A workspace whose build source is "none" and whose families are
 *         CODING and GENERAL; every collection is empty.
 */

struct workspace_context *workspace_context_new(void);

/**
 * @brief Lists what a project-scoped rule may name to apply to this workspace.
 *
 * The registered project, its own parts and the families it declares, the
 * latter as family:<name>. An unregistered tree answers to nothing.
 *
 * @param self  Workspace.
 * @return The set of names, empty for an unregistered tree.
 */

struct sp_set *workspace_context_names(const struct workspace_context *self);

/**
 * @brief Tells whether this is a registered project that declares a family.
 *
 * This is the project_bound property of the workspace; the name differs from
 * it because workspace_context_project_bound() is the module-level form.
 *
 * @param self  Workspace.
 * @return true when a request that names no subject is about this tree.
 */

bool workspace_context_is_project_bound(const struct workspace_context *self);

/**
 * @brief Tells whether this workspace's trees lie under a host directory.
 *
 * @param self       Workspace.
 * @param directory  Host directory; a leading ~ is expanded.
 * @return true when the root or the corpus root is the directory or below it.
 */

bool workspace_context_under(const struct workspace_context *self, const char *directory);

/**
 * @brief Renders the workspace as a JSON-ready dict.
 *
 * @param self  Workspace.
 * @return A dict with one key per field; standards are [id, revision] lists.
 */

sp_val *workspace_context_to_dict(const struct workspace_context *self);

/**
 * @brief Answers workspace_context_is_project_bound() before the workspace exists.
 *
 * @param registered  Whether the project is in the registry.
 * @param spec        Registry entry of the project; may be NULL.
 * @return true for a registered project that declares at least one family.
 */

bool workspace_context_project_bound(bool registered, const sp_val *spec);

/**
 * @brief Builds the workspace of the current session from what the client knows.
 *
 * @param project           Registry name of the project; may be empty.
 * @param spec              Registry entry; NULL reads as an empty one.
 * @param registered        Whether the project is in the registry.
 * @param project_root      Where the tools run; empty reads as ".".
 * @param corpus_root       Tree the corpus indexes; empty reads as the root.
 * @param project_commands  Build and test commands of the tree; may be NULL.
 * @param binding           Engaged standard binding; NULL when none.
 * @return The workspace; NULL with a pending error on failure.
 * @exception OSError when a root cannot be resolved.
 */

struct workspace_context *workspace_context_from_session(
	const char *project, const sp_val *spec, bool registered, const char *project_root,
	const char *corpus_root, const struct project_commands *project_commands,
	const struct workspace_context_binding *binding);

#endif
