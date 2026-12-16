/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class Skill;
class SkillLibraryCollection;

/**
 * @brief Finds a command on this machine.
 *
 * @param ctx      Context given with the callback.
 * @param command  Command name.
 * @return Its path, or NULL when it is not installed.
 */

typedef const char *(*skill_library_which_fn)(void *ctx, const char *command);

/** The scope name that makes a skill apply everywhere. */

#define SKILL_LIBRARY_ANY_SCOPE "any"

/** Raised when a skill cannot be written as asked; a ValueError. */

SP_EXC_DECLARE(SkillError);

/**
 * @brief One skill file, read.
 */

class Skill {
public:
	const char *name;
	const char *body;
	const char *description;
	Strv *scope;
	Strv *requires_;
	Strv *tags;
	int64_t version;
	const char *created;
	const char *updated;
	Map *extra; /**< unknown frontmatter keys -> const char *, in file order */
	bool declared;        /**< whether the file has a frontmatter block */
	bool scope_declared;  /**< whether the frontmatter states a scope */

	/**
	 * @brief Allocates a skill with the default field values.
	 *
	 * @return A skill of version 1 scoped to "any", with nothing declared.
	 */

	static Skill *create();

	/**
	 * @brief Gives one line for a listing.
	 *
	 * @return The description, else the first non-empty line of the body without
	 *         its heading marks, else "".
	 */

	const char *summary() const;

	/**
	 * @brief Gives the text that is embedded and injected, never the frontmatter.
	 *
	 * @return A heading with the name, the description when there is one, then
	 *         the body.
	 */

	char *document() const;

	/**
	 * @brief Identifies what would be indexed, to reconcile file and index.
	 *
	 * @return The first 32 hex digits of the SHA-256 of the document.
	 */

	char *digest() const;

	/**
	 * @brief Reduces a name to the form used for the file and the index.
	 *
	 * @param name  Name as given; NULL reads as "".
	 * @return Lower case, runs of other characters replaced by one dash, no dash
	 *         at either end, at most 60 characters.
	 */

	static char *library_normalize_name(const char *name);

	/**
	 * @brief Reads one skill file; a file with no frontmatter is a valid skill.
	 *
	 * @param name  Name taken from the file, used when the frontmatter gives none.
	 * @param text  Whole text of the file.
	 * @return The skill.
	 */

	static Skill *library_parse_skill(const char *name, const char *text);

	/**
	 * @brief Renders a skill as its file is written: frontmatter, then the procedure.
	 *
	 * @return The file text.
	 */

	char *library_render_skill() const;

	/**
	 * @brief Reads every skill of a directory, by file name.
	 *
	 * @param directory  Skill directory; a missing one is an empty one.
	 * @return Skill *; files that cannot be opened are skipped. NULL with
	 *         a pending error otherwise.
	 * @exception OSError when the directory cannot be listed.
	 * @exception UnicodeDecodeError when a skill file is not UTF-8.
	 */

	static Vec *library_load_library(const char *directory);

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

	static char *library_own_directory(const char *shipped, const char *state_dir);

	/**
	 * @brief Reads the shipped library with the user's own over it, by name.
	 *
	 * @param shipped  Shipped skill directory.
	 * @param own      The user's own directory; NULL or "" when there is none.
	 * @return Skill *, sorted by name; a skill saved again by the user
	 *         answers for the shipped one. NULL with a pending error as
	 *         Skill::library_load_library().
	 */

	static Vec *library_load_layered(const char *shipped, const char *own);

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

	static Skill *library_save_layered(const char *shipped, const char *own,
						  const char *name, const char *content,
						  const struct skill_library_save_opts *details);

	/**
	 * @brief Lists the declared commands this machine does not have.
	 *
	 * Checked on the host: the sandbox binds the same root, so a command absent
	 * here is absent there too.
	 *
	 * @param which  Command lookup; NULL looks on the PATH.
	 * @param ctx    Context of the lookup.
	 * @return The missing commands, in declaration order.
	 */

	Strv *library_missing_requirements(skill_library_which_fn which, void *ctx) const;

	/**
	 * @brief Tells whether a skill belongs in this session's prompt.
	 *
	 * A skill is withheld only where its own frontmatter says it does not apply,
	 * or where a command it declares is not installed.
	 *
	 * @param opts   Project, kind, families and command lookup; NULL for none.
	 * @return true when the skill applies.
	 */

	bool library_applies_to(const struct skill_library_applies_to_opts *opts) const;

	/**
	 * @brief Makes the index agree with the directory and reports what moved.
	 *
	 * Only what changed is embedded: the digest of the indexed document is kept
	 * beside it. Records with no file behind them are dropped.
	 *
	 * @param skills      Skill *, the library on disk.
	 * @param collection  Index to reconcile.
	 * @param project     Project recorded with each indexed skill; NULL reads as "".
	 * @return A dict with the counts indexed, removed and added; NULL with a
	 *         pending error when the collection fails.
	 */

	static sp_val *library_reconcile(const Vec *skills,
					 SkillLibraryCollection *collection,
					 const char *project);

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

	static Skill *library_save(const char *directory, const char *name,
					  const char *content,
					  const struct skill_library_save_opts *opts);
};

/**
 * @brief Options of Skill::library_applies_to().
 */

struct skill_library_applies_to_opts {
	const char *project;             /**< NULL reads as "" */
	const char *kind;                /**< NULL reads as "" */
	const Strv *families;  /**< NULL reads as none */
	skill_library_which_fn which;    /**< NULL looks the command up on the PATH */
	void *which_ctx;
};

/**
 * @brief Options of Skill::library_save() and Skill::library_save_layered().
 */

struct skill_library_save_opts {
	const char *description;        /**< NULL or "" keeps the previous one */
	const Strv *scope;    /**< NULL or empty keeps the previous one */
	const Strv *requires_; /**< NULL or empty keeps the previous one */
	const struct tm *now;           /**< local time to stamp; NULL takes the clock */
};

/**
 * @brief The part of a vector collection the library is reconciled against.
 */

class SkillLibraryCollection : public Object {
public:
	/**
	 * @brief Reads every record with the fields named in include.
	 *
	 * @param include  Fields wanted, such as "metadatas".
	 * @return A dict with "ids" and one list per included field; NULL with a
	 *         pending error.
	 */

	virtual sp_val *get(const Strv *include) = 0;

	/**
	 * @brief Adds or replaces records.
	 *
	 * @param ids        Their ids.
	 * @param documents  Their texts.
	 * @param metadatas  A list of dicts, one per record.
	 * @return 0, or -1 with a pending error.
	 */

	virtual int upsert(const Strv *ids, const Strv *documents, const sp_val *metadatas) = 0;

	/**
	 * @brief Removes records.
	 *
	 * @param ids  Their ids.
	 * @return 0, or -1 with a pending error.
	 */

	virtual int remove(const Strv *ids) = 0;
};

#endif
