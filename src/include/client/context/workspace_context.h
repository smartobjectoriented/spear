/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class ProjectCommands;
class WorkspaceContext;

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

class WorkspaceContext {
public:
	const char *workspace_id;
	bool registered;
	const char *root;        /**< where the tools run */
	const char *corpus_root; /**< the tree the project's corpus indexes */
	const char *kind;
	Strv *corpora; /**< this project's own federated parts */
	const char *build_command;
	const char *test_command;
	const char *build_source; /**< the registry file, or how the tree was probed */
	Vec *standards; /**< struct workspace_context_standard *, as declared */
	struct workspace_context_standard *bound_standard; /**< NULL when none is engaged */
	Strv *check_bindings;                    /**< conformance check ids */
	int64_t applicability_declarations;
	Strv *families;
	Strv *project_families; /**< declared in the registry entry */

	/**
	 * @brief Tells whether a registry name would read as a family in a scope.
	 *
	 * @param name  Registry name of a project.
	 * @return true when the name starts with the family prefix, case ignored.
	 */

	static bool reserved_project_id(const char *name);

	/**
	 * @brief Reads the families a registry entry declares.
	 *
	 * Membership is what the entry says under "families" and nothing else.
	 *
	 * @param spec  Registry entry of the project; NULL reads as an empty one.
	 * @param bad   Receives the values that are not family names; may be NULL.
	 * @return The declared families, case-folded, first occurrences in order.
	 */

	static Strv *get_project_families(const sp_val *spec, Strv **bad);

	/**
	 * @brief Allocates a workspace with the default field values.
	 *
	 * @return A workspace whose build source is "none" and whose families are
	 *         CODING and GENERAL; every collection is empty.
	 */

	static WorkspaceContext *create();

	/**
	 * @brief Lists what a project-scoped rule may name to apply to this workspace.
	 *
	 * The registered project, its own parts and the families it declares, the
	 * latter as family:<name>. An unregistered tree answers to nothing.
	 *
	 * @return The set of names, empty for an unregistered tree.
	 */

	Set *names() const;

	/**
	 * @brief Tells whether this is a registered project that declares a family.
	 *
	 * This is the project_bound property of the workspace; the name differs from
	 * it because WorkspaceContext::project_bound() is the module-level form.
	 *
	 * @return true when a request that names no subject is about this tree.
	 */

	bool is_project_bound() const;

	/**
	 * @brief Tells whether this workspace's trees lie under a host directory.
	 *
	 * @param directory  Host directory; a leading ~ is expanded.
	 * @return true when the root or the corpus root is the directory or below it.
	 */

	bool under(const char *directory) const;

	/**
	 * @brief Renders the workspace as a JSON-ready dict.
	 *
	 * @return A dict with one key per field; standards are [id, revision] lists.
	 */

	sp_val *to_dict() const;

	/**
	 * @brief Answers WorkspaceContext::is_project_bound() before the workspace exists.
	 *
	 * @param registered  Whether the project is in the registry.
	 * @param spec        Registry entry of the project; may be NULL.
	 * @return true for a registered project that declares at least one family.
	 */

	static bool project_bound(bool registered, const sp_val *spec);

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

	static WorkspaceContext *from_session(const char *project, const sp_val *spec,
						      bool registered, const char *project_root,
						      const char *corpus_root,
						      const ProjectCommands *project_commands,
						      const struct workspace_context_binding *binding);
};

#endif
