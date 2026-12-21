/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The rules and skills of this install, laid out for Claude Code.
 *
 * SPEARKA injects a corpus's rules on every request and offers it the skills
 * whose scope matches. Claude Code has the same two notions under other
 * names, so a project tree can carry them without SPEARKA running at all:
 *
 *   .claude/rules/spearka-<rule>.md        loaded with the project's memory
 *   .claude/skills/<skill>/SKILL.md      offered by description
 *
 * The export is a tar on the standard output unless a directory is named.
 * Only what applies to the named corpus is written; without --corpus, only
 * what applies to every tree. A rule scoped to a path of this machine is left
 * out. What a SPEARKA turn is shown beside the rule directory goes along, each
 * as a rule of its own:
 *
 *   spearka.learned.md          the rules learned on this machine
 *   spearka.corpus-map.md       the corpus's map, the tree's own or the shipped one
 *   spearka.project.md          what the project declares: identity, build, test
 *   spearka.knowledge-base.md   what reaches a request by itself, and the tools
 *
 * Throughout this header `files` is a map from a path relative to the project
 * tree to the file's text (const char *).
 */

#ifndef CLI_CLAUDE_EXPORT_H
#define CLI_CLAUDE_EXPORT_H

#include <common/sp.h>

/**
 * @brief Prefix of an exported rule's file name.
 */

#define CLAUDE_EXPORT_RULE_PREFIX "spearka-"

/**
 * @brief Name of the map a tree carries for its own corpus.
 */

#define CLAUDE_EXPORT_CORPUS_RULES_FILE ".edgem-rules.md"

/**
 * @brief Characters of a skill's description kept at most.
 */

#define CLAUDE_EXPORT_DESCRIPTION_MAX 300

/**
 * @brief The context candidates that become one exported rule file.
 */

struct claude_export_session_file {
	const char *name;           /**< File name under .claude/rules/. */
	const Vec *found; /**< Its candidates: struct candidate *. */
};

/**
 * @brief Lists what a scope is matched against for a corpus.
 *
 * The corpus, the ones it federates and the families its registry entry
 * declares, each family as "family:<name>".
 *
 * @param projects  The projects, {name: spec}.
 * @param corpus    The corpus name.
 * @param families  The families of the corpus; NULL for none.
 * @return The names.
 */

Set *claude_export_corpus_names(const sp_val *projects, const char *corpus,
					  const Strv *families);

/**
 * @brief Lays out the rule files for Claude Code.
 *
 * Kept: the generic rules, and the project rules whose scope names one of
 * `names`. A rule's path scope becomes a `paths` header, so the rule is read
 * only when a file under one of them is.
 *
 * @param rules  File name -> text (const char *) of the rule directory.
 * @param names  What a scope is matched against.
 * @return The files, in the order of the sorted rule names.
 */

Map *claude_export_export_rules(const Map *rules, const Set *names);

/**
 * @brief Lays out the skills whose stated scope covers the corpus.
 *
 * @param skills  The skill library: Skill *.
 * @param names   What a scope is matched against.
 * @return The files, one SKILL.md per skill kept.
 */

Map *claude_export_export_skills(const Vec *skills,
					   const Set *names);

/**
 * @brief Lays out what a turn gets beside the rule directory.
 *
 * @param candidates  The files to write: struct claude_export_session_file *.
 * @return The files; one whose candidates hold no text is left out.
 */

Map *claude_export_export_session(const Vec *candidates);

/**
 * @brief Finds the corpus's map as a turn finds it.
 *
 * The file the tree carries, at the working directory then at the corpus
 * root, else the one shipped under the corpus's name.
 *
 * @param tree     The working directory; NULL or "" for none.
 * @param root     The corpus root; NULL or "" for none.
 * @param corpus   The corpus name; NULL or "" for none.
 * @param roots    The knowledge layers, lowest first, whose rules.d/corpora
 *                 hold the shipped maps.
 * @param label    Receives whose map it is; "" when there is none.
 * @param text     Receives the map; "" when there is none.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a map exists and cannot be read.
 */

int claude_export_corpus_map(const char *tree, const char *root, const char *corpus,
			     const Strv *roots, const char **label, const char **text);

/**
 * @brief Writes the rule that says what this session shares with SPEARKA and how it arrives.
 *
 * @param corpus  The corpus name; NULL or "" for an unregistered tree.
 * @return The rule's text.
 */

char *claude_export_knowledge_base(const char *corpus);

/**
 * @brief Writes the files as a tar archive.
 *
 * Entries are regular files in path order, mode 0644, dated now.
 *
 * @param files  The files to archive.
 * @param out    Stream the archive is written to.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the archive cannot be written.
 */

int claude_export_write_tar(const Map *files, FILE *out);

/**
 * @brief Writes the files under a directory, creating the directories they need.
 *
 * @param files      The files to write.
 * @param directory  The project tree.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a file cannot be written.
 */

int claude_export_write_tree(const Map *files, const char *directory);

/**
 * @brief Entry point of spearka-chat claude export.
 *
 * `--corpus NAME` selects what is exported, `--tree DIR` the working
 * directory whose map is read (the current one by default), `--out DIR` a
 * directory to write into instead of a tar on the standard output.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: 0; 2 for the help or an unknown corpus; 1 when an
 *         option lacks its value.
 */

int claude_export_main(int argc, char **argv);

#endif
