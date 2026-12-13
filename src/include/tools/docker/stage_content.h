/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Stages the rules, skills and benches an image may carry: what its corpora admit.
 *
 * A deployment's content tree serves every corpus on the host, and an image
 * that carries a few of them must not carry the rules written for the
 * others: a rule scoped to a corpus names that corpus, its build and its
 * conventions. What travels is read the way the harness reads it -- a rule's
 * `scope:` header, a skill's `scope:` front matter -- and matched against
 * what the image carries: the baked corpora and the families they declare.
 *
 *     spear-tools stage-content --bake a,b [--registry FILE] [--rules DIR]
 *         [--skills DIR] [--benches DIR] [--tree DIR]... OUT
 *
 * A deployment usually has one content tree, named by --rules, --skills and
 * --benches. An image for several projects takes the trees of each: --tree
 * names a directory holding rules.d/, skills/ and benches/, and may repeat.
 * The trees are merged in the order given; a file a later tree names again
 * replaces the earlier one, and the build says so.
 *
 * Kept: rules declared global, rules and skills scoped to a baked corpus or
 * to a family a baked corpus declares, skills declared `any`, the
 * orientation map of each baked corpus, the bench each baked corpus names. A
 * rule or skill that declares no scope applies nowhere in a session either,
 * and is left out for the same reason; a rule scoped to a host path names a
 * directory the image does not have. Files that are not rules or skills (a
 * README) travel as they are.
 */

#ifndef SCRIPTS_DOCKER_STAGE_CONTENT_H
#define SCRIPTS_DOCKER_STAGE_CONTENT_H

#include <common/sp.h>

/**
 * @brief Prefix of a skill scope naming a family rather than a corpus.
 */

#define STAGE_CONTENT_FAMILY "family:"

/**
 * @brief Decides whether a rule or a skill travels, on its declared scope alone.
 *
 * @param ctx       The context given with the function.
 * @param text      The file's text.
 * @param corpora   The baked corpora.
 * @param families  The families they declare, casefolded.
 * @param why       Receives the reason shown in the build log.
 * @return Whether the file is kept.
 */

typedef bool (*stage_content_verdict_fn)(void *ctx, const char *text,
					 const struct sp_set *corpora,
					 const struct sp_set *families, char **why);

/**
 * @brief The fields of a front-matter header: "key: value" lines between
 *        two "---" lines at the very start of the text.
 *
 * @param text  The file's text.
 * @return A dict of strings, a later key replacing an earlier one; NULL
 *         when the text has no header.
 */

sp_val *stage_content_header(const char *text);

/**
 * @brief The names of a scope value: split on commas, white space and brackets.
 *
 * @param text  The value; NULL reads as "".
 * @return The non-empty names, in order.
 */

struct sp_strv *stage_content_values(const char *text);

/**
 * @brief Whether a rules.d file travels, on its scope header alone.
 *
 * @param ctx       Unused.
 * @param text      The rule's text.
 * @param corpora   The baked corpora.
 * @param families  The families they declare, casefolded.
 * @param why       Receives the reason.
 * @return Whether the rule is kept.
 */

bool stage_content_rule_verdict(void *ctx, const char *text, const struct sp_set *corpora,
				const struct sp_set *families, char **why);

/**
 * @brief Whether a skill file travels, on its declared scope alone.
 *
 * @param ctx       Unused.
 * @param text      The skill's text.
 * @param corpora   The baked corpora.
 * @param families  The families they declare, casefolded.
 * @param why       Receives the reason.
 * @return Whether the skill is kept.
 */

bool stage_content_skill_verdict(void *ctx, const char *text, const struct sp_set *corpora,
				 const struct sp_set *families, char **why);

/**
 * @brief Copies a kept file into the staged tree and logs it.
 *
 * @param path   The source file.
 * @param dst    The staging directory.
 * @param label  Column label of the log line.
 * @param why    Why it is kept.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when the copy fails.
 */

int stage_content_place(const char *path, const char *dst, const char *label, const char *why);

/**
 * @brief Stages the files of one content directory.
 *
 * Markdown files other than a README are judged by the verdict; every
 * other file travels as it is. Subdirectories are skipped.
 *
 * @param src          The content directory; nothing happens when it is
 *                     not a directory.
 * @param dst          The staging directory, created.
 * @param label        Column label of the log lines.
 * @param verdict      The judge of a rule or a skill.
 * @param verdict_ctx  Its context.
 * @param corpora      The baked corpora.
 * @param families     The families they declare, casefolded.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when a file cannot be read or copied.
 */

int stage_content_stage_dir(const char *src, const char *dst, const char *label,
			    stage_content_verdict_fn verdict, void *verdict_ctx,
			    const struct sp_set *corpora, const struct sp_set *families);

/**
 * @brief Program entry: stages the content of an image into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments, as the file comment shows.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_content_main(int argc, char **argv);

#endif
