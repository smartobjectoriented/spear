/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The context a turn could be shown, as selectable candidates.
 *
 * Each source is read into candidates that say what they are, whose they are
 * and what they concern. Nothing here decides; the selector does.
 *
 * A rule file declares itself in a header between two "---" lines: its scope
 * (global, corpus <names>, family <names>, path <dirs>), its task classes,
 * the paths it concerns, a priority and an id. A rule without a header, or
 * with a scope that cannot be read, applies nowhere: a rule is generic
 * because it says so, never because nobody scoped it.
 */

#ifndef CONTEXT_CONTEXT_SOURCES_H
#define CONTEXT_CONTEXT_SOURCES_H

#include <common/sp.h>

#include <client/context/context_selection.h>

/** Why an item that declares no scope applies nowhere. */

#define CONTEXT_SOURCES_NO_SCOPE                                                    \
	"not declared generic or scoped to a project -- add `scope: global` "       \
	"or `scope: corpus <name>` to its header"

/**
 * @brief What the header and body of a rule file say.
 */

struct context_sources_parse_rule_result {
	Strv *scope; /**< kind, then its values or the reason it applies nowhere */
	Set *tasks;  /**< NULL when the header names no task class */
	Strv *paths;
	sp_val *priority;    /**< int; NULL when absent or not a number */
	const char *rule_id; /**< "" when the header gives none */
	const char *body;
};

/**
 * @brief One of a project's own maps, with whose it is.
 */

struct context_sources_corpus_part {
	const char *label;
	const char *text;
	Strv *scope; /**< kind, then its values; may be empty */
};

/**
 * @brief One skill a lookup retrieved, with the scope names it states.
 */

struct context_sources_skill_entry {
	const char *name;
	const char *text;
	Strv *names; /**< NULL or empty when the skill declares no scope */
};

/**
 * @brief One of the runtime's own items.
 */

struct context_sources_runtime_item {
	const char *item_id;
	enum source_type source_type;
	const char *source;
	const char *text;
	bool mandatory;
	const char *bucket;
};

/**
 * @brief Reads the header and the body of a rule file.
 *
 * @param content  Whole text of the rule file.
 * @return The scope, task classes, paths, priority, id and body.
 */

struct context_sources_parse_rule_result *context_sources_parse_rule(const char *content);

/**
 * @brief Reads every *.md of a rules directory, in file-name order.
 *
 * @param rules_dir  Directory of rule files; NULL, "" or a missing one gives nothing.
 * @return struct candidate *, one per rule with a body; NULL with a pending error.
 * @exception OSError when a rule file cannot be read.
 * @exception UnicodeDecodeError when a rule file is not UTF-8.
 */

Vec *context_sources_rule_candidates(const char *rules_dir);

/**
 * @brief Reads the rules the operator taught, which are true everywhere.
 *
 * @param path  File of learned rules; NULL, "" or a missing one gives nothing.
 * @return struct candidate *, at most one; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 * @exception UnicodeDecodeError when the file is not UTF-8.
 */

Vec *context_sources_learned_candidate(const char *path);

/**
 * @brief Turns a project's own maps into candidates.
 *
 * @param parts  struct context_sources_corpus_part *; parts without text are skipped.
 * @return struct candidate *, one per part with text.
 */

Vec *context_sources_corpus_rule_candidates(const Vec *parts);

/**
 * @brief Turns retrieved skills into candidates.
 *
 * A skill applies where its scope names the project; "any" must be written to
 * make it generic, and a skill that declares nothing applies nowhere.
 *
 * @param skills  struct context_sources_skill_entry *.
 * @return struct candidate *, one per skill.
 */

Vec *context_sources_skill_candidates(const Vec *skills);

/**
 * @brief Describes compactly what the workspace declares about itself.
 *
 * @param workspace  Workspace of the session.
 * @return struct candidate *: its identity when registered, its build and
 *         test commands when it has any.
 */

Vec *context_sources_metadata_candidates(const WorkspaceContext *workspace);

/**
 * @brief Turns the runtime's own items into candidates of the workspace.
 *
 * @param items  struct context_sources_runtime_item *; items without text are skipped.
 * @return struct candidate *, one per item with text.
 */

Vec *context_sources_runtime_candidates(const Vec *items);

#endif
