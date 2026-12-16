/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Retrieval over the session's corpora, the history archive, reindexing.
 *
 * A session retrieves from its own corpus plus the ones attached to it, each
 * kept in its own collection of the vector store. Every collection gives
 * dense candidates and, for the identifiers a query names, lexical ones; the
 * rankings are merged by Reciprocal Rank Fusion, which needs no comparable
 * scores. A failure of the history archive's index never ends the session.
 */

#ifndef CLI_CORPUS_SEARCH_H
#define CLI_CORPUS_SEARCH_H

#include <common/sp.h>

/**
 * @brief System instructions of a session whose corpus declares no prompt of its own.
 */

#define CORPUS_SEARCH_ADHOC_PROMPT                                                    \
	"You are HEIG-VD/REDS AI, an expert embedded-software assistant running "     \
	"in ad-hoc mode: you operate on the user's CURRENT directory (shown "         \
	"below). Assume nothing about its layout from any other project you "         \
	"may know -- inspect the actual directory with your tools before "            \
	"answering. Your long-term memory (the "                                      \
	"'## Memories' section, saved via the remember tool) and conversation "       \
	"history persist across sessions."

class CorpusSearchCorpus;
class LayeredIndex;
class VectorCollection;
class VectorStore;

/**
 * @brief Chunks a turn's retrieval aims for.
 */

#define CORPUS_SEARCH_TOP_K 12

/**
 * @brief Characters of retrieved context a turn is shown at most.
 */

#define CORPUS_SEARCH_MAX_CONTEXT_CHARS 12000

/**
 * @brief Identifiers of a query searched literally; more only dilute the fusion.
 */

#define CORPUS_SEARCH_LEX_MAX_TERMS 4

/**
 * @brief Lexical hits kept per term.
 */

#define CORPUS_SEARCH_LEX_PER_TERM 6

/**
 * @brief Chunk count from which a term discriminates nothing and is dropped.
 */

#define CORPUS_SEARCH_LEX_SATURATION 40

/**
 * @brief Breadth of a search the model asks for in the middle of a turn.
 */

#define CORPUS_SEARCH_SEARCH_CORPUS_TOP_K 5

/**
 * @brief Characters a mid-turn search returns at most.
 */

#define CORPUS_SEARCH_SEARCH_CORPUS_MAX_CHARS 4000

/**
 * @brief Name of the collection holding the history archive.
 */

#define CORPUS_SEARCH_ARCHIVE_COLLECTION "edgem_archive"

/**
 * @brief One corpus a session retrieves from.
 */

class CorpusSearchCorpus {
public:
	VectorCollection *collection; /**< Its index. */
	const char *prefix;                   /**< How its chunk paths are addressed from the
					       *   directory the tools run in: "" for that
					       *   directory itself, a relative path below
					       *   it, an absolute path elsewhere. */

	/**
	 * @brief Pairs a collection with its path prefix.
	 *
	 * @param collection  The corpus's index.
	 * @param prefix      Its path prefix; NULL reads as "".
	 * @return The pair.
	 */

	static CorpusSearchCorpus *create(VectorCollection *collection,
						   const char *prefix);

	/**
	 * @brief Tells how a chunk of a corpus must be addressed from the current tree.
	 *
	 * @param path  Root of the corpus.
	 * @return "" for the tools' own directory, a relative path for a corpus below
	 *         it, the absolute path otherwise.
	 */

	static char *get_prefix(const char *path);

	/**
	 * @brief Reads a declared property of the corpus this session opened.
	 *
	 * Read from the registry entry, falling back to the spec the session was
	 * launched with: an ad hoc corpus has no registry entry.
	 *
	 * @param name  Key of the property.
	 * @param dflt  Value when the corpus does not declare it; may be NULL.
	 * @return The declared value, or `dflt`.
	 */

	static sp_val *property(const char *name, sp_val *dflt);

	/**
	 * @brief Tells which indexer rebuilds this corpus.
	 *
	 * @return "buildsystem" for the curated walk, "generic" by default; NULL when
	 *         the declared value is not a string.
	 */

	static const char *indexer();

	/**
	 * @brief Tells whether a missing index is built on first sight.
	 *
	 * @return Whether the corpus declares "autoindex".
	 */

	static bool autoindexes();
};

/**
 * @brief The personal index over zero or more shipped indexes, in priority order.
 *
 * Only a missing collection falls through to the next store; a broken store
 * is not mistaken for a missing collection. Every mutation targets `own`.
 */

class LayeredIndex {
public:
	VectorStore *own; /**< The personal store. */
	Vec *shipped;   /**< The shipped stores: VectorStore *. */

	/**
	 * @brief Layers a personal store over shipped ones.
	 *
	 * @param own      The personal store.
	 * @param shipped  The shipped stores in priority order (VectorStore *);
	 *                 NULL for none.
	 * @return The layered index.
	 */

	static LayeredIndex *create(VectorStore *own, const Vec *shipped);

	/**
	 * @brief Opens a collection from the first store that has it.
	 *
	 * @param name  Collection name.
	 * @return The collection; NULL with a pending error on failure.
	 * @exception NotFoundError when no store has the collection.
	 * @exception Exception when a store fails for another reason.
	 */

	VectorCollection *get_collection(const char *name);

	/**
	 * @brief Lists the collections of every store, the first of a name winning.
	 *
	 * @return The collections (VectorCollection *); NULL with a pending
	 *         error on failure.
	 */

	Vec *list_collections();
};

/**
 * @brief The federation opened for this session, bound by the chat loop.
 *
 * Elements are CorpusSearchCorpus *. NULL while the session has no
 * retrieval.
 */

extern Vec *corpus_search_collection;

/**
 * @brief Maps a collection name to the corpus name, for the corpora an umbrella discovered.
 *
 * Only these are selected per question; a declared federation and a shared
 * corpus are attached every turn. Rebuilt by corpus_search_federated_corpora().
 *
 * @return The live map, collection name -> corpus name (const char *).
 */

Map *corpus_search_auto_corpus_by_collection(void);

/**
 * @brief Wraps one collection as a retrieval set of its own, with an empty prefix.
 *
 * @param collection  The index to search.
 * @return A one-element list (CorpusSearchCorpus *).
 */

Vec *corpus_search_single(VectorCollection *collection);

/**
 * @brief Names the collection a registered corpus is indexed into.
 *
 * An explicit "collection" wins. Otherwise the name is "adhoc_" followed by
 * the first eight hex digits of the MD5 of the tree's resolved path.
 *
 * @param spec  The corpus entry.
 * @return The collection name; NULL with a pending error on failure.
 * @exception KeyError when the spec names no collection and has no "path".
 */

const char *corpus_search_collection_name_for(const sp_val *spec);

/**
 * @brief Lists every corpus a session retrieves from besides its own.
 *
 * Three sources, in this order: the spec's "corpora"; every registered corpus
 * marked "shared" or shared with one of the spec's families; `--with <name>`
 * on the command line. `--without <name>` removes any of them.
 *
 * @param spec      The session's corpus entry.
 * @param projects  The projects, {name: spec}.
 * @return The corpus names, in order, without duplicates.
 */

Strv *corpus_search_attached_corpus_names(const sp_val *spec, const sp_val *projects);

/**
 * @brief Opens the corpora attached to this session.
 *
 * A corpus that is not registered or has no index is reported on the standard
 * output and skipped. The session's own corpus is left to the caller.
 *
 * @return The attached corpora (CorpusSearchCorpus *), possibly
 *         none; NULL with a pending error on failure.
 * @exception Exception when the vector store cannot be opened.
 */

Vec *corpus_search_federated_corpora(void);

/**
 * @brief Opens the session's retrieval set: its own corpus plus whatever is attached.
 *
 * A corpus declaring "autoindex" has its missing index built first; any other
 * gets a line saying that indexing is optional.
 *
 * @return The corpora (CorpusSearchCorpus *), own first; NULL when
 *         the session has no retrieval. NULL is also the failure value: test
 *         sp_err().
 * @exception Exception when the vector store cannot be opened, or when the
 *            index is still missing after it was built.
 */

Vec *corpus_search_init_store(void);

/**
 * @brief Extracts the query tokens that deserve an exact search.
 *
 * Kept: tokens of four characters or more that hold an underscore, a dot, a
 * capital after the first character, or only capitals. Longest first.
 *
 * @param query      The question.
 * @param max_terms  Terms returned at most (CORPUS_SEARCH_LEX_MAX_TERMS by default).
 * @return The terms, without duplicates.
 */

Strv *corpus_search_ident_terms(const char *query, int64_t max_terms);

/**
 * @brief Scores a lexical hit, so that hits of one term can be ranked.
 *
 * The path weighs most: the term being the file's name, then appearing in the
 * path. Then the body: a line that defines the term counts three times a
 * plain occurrence.
 *
 * @param doc   Text of the chunk, header included.
 * @param meta  Metadata of the chunk; "filepath" is read.
 * @param term  The term searched.
 * @return The score.
 */

int64_t corpus_search_definition_score(const char *doc, const sp_val *meta, const char *term);

/**
 * @brief Merges rankings by Reciprocal Rank Fusion.
 *
 * @param ranked_lists  The rankings, best first (Strv * of ids).
 * @param k             Constant that flattens the weight of the list heads
 *                      (60 by default).
 * @return Every id, by decreasing fused score; ties keep first-seen order.
 */

Strv *corpus_search_rrf(const Vec *ranked_lists, int64_t k);

/**
 * @brief Queries the session's index for the model, in the middle of a turn.
 *
 * Never fails: an unindexed project and a failed search are answered with a
 * line starting with "ERROR:".
 *
 * @param query  What to look for.
 * @param top_k  Breadth of the search (CORPUS_SEARCH_SEARCH_CORPUS_TOP_K by default).
 * @return The matching chunks, cut at CORPUS_SEARCH_SEARCH_CORPUS_MAX_CHARS
 *         characters, or a one-line message.
 */

char *corpus_search_search_corpus(const char *query, int64_t top_k);

/**
 * @brief Narrows the discovered corpora to the ones a question names.
 *
 * Named corpora win; when the question names none, the part sharing the
 * workspace's own name is kept, else all of them. Corpora that were not
 * discovered by an umbrella are untouched.
 *
 * @param corpora   The retrieval set (CorpusSearchCorpus *).
 * @param query     The question.
 * @param projects  The projects, {name: spec}; NULL to read the registry.
 * @return The corpora to query, in the same order.
 */

Vec *corpus_search_select_corpora(const Vec *corpora, const char *query,
					    const sp_val *projects);

/**
 * @brief Retrieves from one corpus or several, fusing the rankings.
 *
 * Each corpus contributes its own best hits. A corpus whose search fails is
 * skipped. Chunk headers are rewritten relative to the directory the tools
 * run in. A chunk that would exceed CORPUS_SEARCH_MAX_CONTEXT_CHARS is left
 * out without stopping the ones after it.
 *
 * @param corpora  The retrieval set (CorpusSearchCorpus *); see
 *                 corpus_search_single() for a lone collection.
 * @param query    The question.
 * @param top_k    Breadth of the search (CORPUS_SEARCH_TOP_K by default); up
 *                 to twice as many chunks are returned.
 * @param seen     Receives the paths of the files retrieved. May be NULL.
 * @return The chunks joined by "\n\n---\n\n", "" when nothing matched; NULL
 *         with a pending error on failure.
 */

char *corpus_search_retrieve_context(const Vec *corpora, const char *query,
				     int64_t top_k, Set **seen);

/**
 * @brief Opens the vector store: the personal index over the shipped ones.
 *
 * The project's and the image's shipped indexes are layered under the
 * personal one when they exist and are distinct from it.
 *
 * @return The layered index; NULL with a pending error on failure.
 * @exception Exception when a store cannot be opened.
 */

LayeredIndex *corpus_search_db(void);

/**
 * @brief Indexes one history record for later search.
 *
 * Records shorter than 40 characters are not indexed. A failure is reported
 * once on the standard output; the JSONL archive stays authoritative.
 *
 * @param rec  The record: "ts", "role", "content".
 */

void corpus_search_archive_index(const sp_val *rec);

/**
 * @brief Removes the history-index entries whose text matches a pattern.
 *
 * @param pattern  Regular expression, matched without regard to case.
 * @return The index's report, or a line saying that no deletion was confirmed.
 */

const char *corpus_search_archive_forget(const char *pattern);

/**
 * @brief Searches the history index.
 *
 * @param query  What to look for.
 * @param n      Entries returned at most (5 by default).
 * @return The matching entries, or a line saying that the index is unavailable.
 */

const char *corpus_search_archive_search(const char *query, int64_t n);

/**
 * @brief Builds the indexing options of this project.
 *
 * The exclusions the registry declares, plus one per corpus living inside
 * this one (a tree that owns a corpus is never part of another), then
 * --include-build and --max-files when declared.
 *
 * @return The command-line options; NULL with a pending error on failure.
 * @exception ValueError when the declared "max_files" is not a number.
 */

Strv *corpus_search_reindex_options(void);

/**
 * @brief Rebuilds this corpus's index.
 *
 * It indexes the corpus root, never the directory the tools run in, into the
 * collection this session queries. The indexer reports its own progress and
 * failures.
 *
 * @return The indexer's status: 0 on success, 1 when indexing failed, 2 when
 *         the file cap refused the tree; no error is left pending.
 */

int corpus_search_reindex(void);

#endif
