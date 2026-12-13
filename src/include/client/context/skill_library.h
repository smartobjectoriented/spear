/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The skill library: frontmatter, applicability, and the file/index contract.
 *
 * A skill is a markdown procedure the model writes after a completed task.
 * The file on disk is the source of truth and the vector collection a derived
 * index of it; this module keeps the two honest about each other.
 *
 * The frontmatter is the small "key: value" block of the SKILL.md convention.
 * The harness reads it so the model does not have to: it is stripped before
 * injection, so what enters the prompt is the procedure and not its metadata.
 *
 * The collection is passed in, so this module does not depend on the store.
 */

#ifndef CONTEXT_SKILL_LIBRARY_H
#define CONTEXT_SKILL_LIBRARY_H

#include <time.h>

#include <common/sp.h>

/** The scope name that makes a skill apply everywhere. */

#define SKILL_LIBRARY_ANY_SCOPE "any"

/** Raised when a skill cannot be written as asked; a ValueError. */

SP_EXC_DECLARE(SkillError);

/**
 * @brief Finds a command on this machine.
 *
 * @param ctx      Context given with the callback.
 * @param command  Command name.
 * @return Its path, or NULL when it is not installed.
 */

typedef const char *(*skill_library_which_fn)(void *ctx, const char *command);

/**
 * @brief One skill file, read.
 */

struct skill {
	const char *name;
	const char *body;
	const char *description;
	struct sp_strv *scope;
	struct sp_strv *requires_;
	struct sp_strv *tags;
	int64_t version;
	const char *created;
	const char *updated;
	struct sp_map *extra; /**< unknown frontmatter keys -> const char *, in file order */
	bool declared;        /**< whether the file has a frontmatter block */
	bool scope_declared;  /**< whether the frontmatter states a scope */
};

/**
 * @brief Options of skill_library_applies_to().
 */

struct skill_library_applies_to_opts {
	const char *project;             /**< NULL reads as "" */
	const char *kind;                /**< NULL reads as "" */
	const struct sp_strv *families;  /**< NULL reads as none */
	skill_library_which_fn which;    /**< NULL looks the command up on the PATH */
	void *which_ctx;
};

/**
 * @brief Options of skill_library_save() and skill_library_save_layered().
 */

struct skill_library_save_opts {
	const char *description;        /**< NULL or "" keeps the previous one */
	const struct sp_strv *scope;    /**< NULL or empty keeps the previous one */
	const struct sp_strv *requires_; /**< NULL or empty keeps the previous one */
	const struct tm *now;           /**< local time to stamp; NULL takes the clock */
};

/**
 * @brief The part of a vector collection the library is reconciled against.
 */

struct skill_library_collection {
	/**
	 * Reads every record with the fields named in include.
	 *
	 * Returns a dict with "ids" and one list per included field, or NULL
	 * with a pending error.
	 */

	sp_val *(*get)(void *self, const struct sp_strv *include);

	/** Adds or replaces records; metadatas is a list of dicts. -1 on error. */

	int (*upsert)(void *self, const struct sp_strv *ids, const struct sp_strv *documents,
		      const sp_val *metadatas);

	/** Removes records by id. -1 on error. */

	int (*delete_)(void *self, const struct sp_strv *ids);
	void *self;
};

/**
 * @brief Allocates a skill with the default field values.
 *
 * @return A skill of version 1 scoped to "any", with nothing declared.
 */

struct skill *skill_new(void);

/**
 * @brief Gives one line for a listing.
 *
 * @param self  Skill.
 * @return The description, else the first non-empty line of the body without
 *         its heading marks, else "".
 */

const char *skill_summary(const struct skill *self);

/**
 * @brief Gives the text that is embedded and injected, never the frontmatter.
 *
 * @param self  Skill.
 * @return A heading with the name, the description when there is one, then
 *         the body.
 */

char *skill_document(const struct skill *self);

/**
 * @brief Identifies what would be indexed, to reconcile file and index.
 *
 * @param self  Skill.
 * @return The first 32 hex digits of the SHA-256 of the document.
 */

char *skill_digest(const struct skill *self);

/**
 * @brief Reduces a name to the form used for the file and the index.
 *
 * @param name  Name as given; NULL reads as "".
 * @return Lower case, runs of other characters replaced by one dash, no dash
 *         at either end, at most 60 characters.
 */

char *skill_library_normalize_name(const char *name);

/**
 * @brief Reads one skill file; a file with no frontmatter is a valid skill.
 *
 * @param name  Name taken from the file, used when the frontmatter gives none.
 * @param text  Whole text of the file.
 * @return The skill.
 */

struct skill *skill_library_parse_skill(const char *name, const char *text);

/**
 * @brief Renders a skill as its file is written: frontmatter, then the procedure.
 *
 * @param skill  Skill.
 * @return The file text.
 */

char *skill_library_render_skill(const struct skill *skill);

/**
 * @brief Reads every skill of a directory, by file name.
 *
 * @param directory  Skill directory; a missing one is an empty one.
 * @return struct skill *; files that cannot be opened are skipped. NULL with
 *         a pending error otherwise.
 * @exception OSError when the directory cannot be listed.
 * @exception UnicodeDecodeError when a skill file is not UTF-8.
 */

struct sp_vec *skill_library_load_library(const char *directory);

/**
 * @brief Tells where skills are saved when the library cannot be written.
 *
 * An image ships the library read-only, and what a session learns there goes
 * to the state directory instead.
 *
 * @param shipped    Shipped skill directory.
 * @param state_dir  State directory of the user.
 * @return The user's own skill directory; NULL when the library itself can
 *         be written or does not exist.
 */

char *skill_library_own_directory(const char *shipped, const char *state_dir);

/**
 * @brief Reads the shipped library with the user's own over it, by name.
 *
 * @param shipped  Shipped skill directory.
 * @param own      The user's own directory; NULL or "" when there is none.
 * @return struct skill *, sorted by name; a skill saved again by the user
 *         answers for the shipped one. NULL with a pending error as
 *         skill_library_load_library().
 */

struct sp_vec *skill_library_load_layered(const char *shipped, const char *own);

/**
 * @brief Saves into the user's layer when there is one.
 *
 * A shipped skill saved again starts from the shipped file, so its history
 * carries over.
 *
 * @param shipped  Shipped skill directory.
 * @param own      The user's own directory; NULL or "" saves into shipped.
 * @param name     Name of the skill.
 * @param content  Procedure text.
 * @param details  Options; NULL for the defaults.
 * @return The saved skill; NULL with a pending error on failure.
 * @exception SkillError when the name or the content is empty.
 * @exception OSError when a file cannot be read, copied or written.
 */

struct skill *skill_library_save_layered(const char *shipped, const char *own, const char *name,
					 const char *content,
					 const struct skill_library_save_opts *details);

/**
 * @brief Lists the declared commands this machine does not have.
 *
 * Checked on the host: the sandbox binds the same root, so a command absent
 * here is absent there too.
 *
 * @param skill  Skill.
 * @param which  Command lookup; NULL looks on the PATH.
 * @param ctx    Context of the lookup.
 * @return The missing commands, in declaration order.
 */

struct sp_strv *skill_library_missing_requirements(const struct skill *skill,
						   skill_library_which_fn which, void *ctx);

/**
 * @brief Tells whether a skill belongs in this session's prompt.
 *
 * A skill is withheld only where its own frontmatter says it does not apply,
 * or where a command it declares is not installed.
 *
 * @param skill  Skill.
 * @param opts   Project, kind, families and command lookup; NULL for none.
 * @return true when the skill applies.
 */

bool skill_library_applies_to(const struct skill *skill,
			      const struct skill_library_applies_to_opts *opts);

/**
 * @brief Makes the index agree with the directory and reports what moved.
 *
 * Only what changed is embedded: the digest of the indexed document is kept
 * beside it. Records with no file behind them are dropped.
 *
 * @param skills      struct skill *, the library on disk.
 * @param collection  Index to reconcile.
 * @param project     Project recorded with each indexed skill; NULL reads as "".
 * @return A dict with the counts indexed, removed and added; NULL with a
 *         pending error when the collection fails.
 */

sp_val *skill_library_reconcile(const struct sp_vec *skills,
				struct skill_library_collection *collection, const char *project);

/**
 * @brief Writes a skill file, preserving what a previous version established.
 *
 * An overwrite keeps the original creation stamp and bumps the version. Scope
 * and requirements survive an overwrite that does not restate them.
 *
 * @param directory  Skill directory, created when missing.
 * @param name       Name of the skill.
 * @param content    Procedure text.
 * @param opts       Options; NULL for the defaults.
 * @return The saved skill; NULL with a pending error on failure.
 * @exception SkillError when the name or the content is empty.
 * @exception OSError when the file cannot be read or written.
 */

struct skill *skill_library_save(const char *directory, const char *name, const char *content,
				 const struct skill_library_save_opts *opts);

#endif
