/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Persistent vector store: named collections of records (id, document,
 * metadata, embedding), read back by id or by filter and searched by nearest
 * neighbour.
 *
 * A store is a directory. Several processes may open it at once: any number
 * of readers, and one writer per collection at a time. A handle may be shared
 * between threads; calls on one collection are serialised.
 *
 * ON-DISK FORMAT (version 1, little-endian)
 *
 *   <path>/vector-store.sqlite3       catalogue of the collections
 *   <path>/<uuid>/                    one directory per collection
 *       items.sqlite3                 records: ids, documents, metadata
 *       index-<generation>/
 *           vectors.bin               the embeddings, one slot per record
 *           graph.bin                 HNSW: header page, then layer 0
 *           upper.bin                 HNSW: link lists of the upper layers
 *
 * Both databases are in WAL mode. The catalogue holds
 *
 *   store(key TEXT PRIMARY KEY, value TEXT)            "format" = "1"
 *   collections(seq INTEGER PRIMARY KEY AUTOINCREMENT, creation order
 *               uuid TEXT NOT NULL UNIQUE,             directory name
 *               name TEXT NOT NULL UNIQUE,
 *               metadata TEXT)                         JSON object or NULL
 *
 * and nothing that changes when records do: creating, renaming or deleting a
 * collection touches one row, a collection's directory is complete on its own
 * and writers of different collections never wait for each other. Creation
 * makes the directory before the row and deletion removes the row before the
 * directory; a directory without a row is removed by the next writer.
 *
 * items.sqlite3 holds
 *
 *   state(key TEXT PRIMARY KEY, value)     format, space, dimension, count,
 *                                          generation, next_slot
 *   items(seq INTEGER PRIMARY KEY,         insertion order, kept by an upsert
 *         id TEXT NOT NULL UNIQUE,
 *         slot INTEGER NOT NULL UNIQUE,    position in the index files
 *         document TEXT,
 *         metadata TEXT)                   JSON object or NULL
 *   documents                              FTS5 over items.document (external
 *                                          content, trigram tokens, case
 *                                          sensitive): substring filters
 *
 * The dimension is fixed by the first embedding added. Metadata filters are
 * evaluated on the JSON column.
 *
 * vectors.bin is an array: slot s is the `dimension` float32 values at byte
 * s * dimension * 4, stored as given. graph.bin starts with a 4096-byte
 * header
 *
 *   char magic[8] "SPEARHNS"; u32 version; u32 dimension; u32 space;
 *   u32 m; u32 ef_construction; u32 record_size; u32 max_level; u32 dirty;
 *   u64 capacity; u64 slots; u64 clean_slots; u64 entry; u64 upper_size;
 *
 * followed by one record per slot
 *
 *   u8 level; u8 flags (bit 0: deleted); u16 count; f32 norm; u64 upper;
 *   u32 links[2 * m];
 *
 * where `norm` is the Euclidean norm of the vector and `upper` the offset in
 * upper.bin of the node's lists for layers 1 to `level`, each one
 * `u32 count; u32 links[m];`. The level of a node is a fixed function of its
 * slot number, so rebuilding a graph gives the same graph. The three files
 * are memory-mapped, never loaded: they grow by whole extents (`capacity`)
 * and a process maps them again when it meets a slot beyond its mapping.
 *
 * Distances: "l2" is the squared Euclidean distance, "ip" is 1 - a.b and
 * "cosine" is 1 - a.b / (|a| |b|).
 *
 * WRITING. The write transaction on items.sqlite3 is the collection's writer
 * lock, held for one add, upsert or delete. The vectors are appended and
 * synced, the nodes linked into the graph, and only then does the transaction
 * commit the rows and `next_slot`: a record exists once that commit lands.
 * A deleted or replaced record loses its row; once that is committed its
 * node is flagged and stays a waypoint of the graph. A slot is never given
 * to another record: slots a writer filled but never committed are flagged
 * by the next one. When more than a
 * quarter of the nodes are flagged, the writer builds index-<generation + 1>
 * from the live records, switches `generation` in the same transaction and
 * removes the old directory.
 *
 * READING. A reader works in a snapshot of items.sqlite3 and never waits. It
 * ignores every slot at or beyond the snapshot's `next_slot`, bounds every
 * link by its mapping, and resolves each hit through `items`: a slot without
 * a row there is skipped, which covers deleted records and records not yet
 * committed. A link list caught halfway through a rewrite only names valid
 * slots. A reader that mapped a generation since replaced keeps it until its
 * next call. A query whose filters keep few records, or on a collection of
 * few slots, compares the query with each of them instead of walking the
 * graph.
 *
 * RECOVERY. `dirty` is set while a writer has changes that are not synced and
 * `clean_slots` counts the slots linked at the last sync. A writer that finds
 * `dirty` set drops the links that name slots which do not exist and links
 * again the records of `items` from `clean_slots` on. The graph is derived
 * data: vectors.bin and items.sqlite3 are enough to rebuild it.
 *
 * A store whose directory cannot be written (read-only mount, another
 * owner's files) is opened read-only, the databases as immutable files.
 */

#ifndef RETRIEVAL_VECTOR_STORE_H
#define RETRIEVAL_VECTOR_STORE_H

#include <common/sp.h>

/** @brief Base of the errors the store raises itself. */

SP_EXC_DECLARE(VectorStoreError);

/** @brief A collection that does not exist, or no longer does. */

SP_EXC_DECLARE(NotFoundError);

/** @brief A refused value: a collection name, an embedding of the wrong dimension. */

SP_EXC_DECLARE(InvalidArgumentError);

/** @brief A conflict or a failure inside the store: a name already taken, a damaged file. */

SP_EXC_DECLARE(InternalError);

/** @brief Name of the catalogue file: a directory holding it is a store. */

#define VECTOR_STORE_CATALOG_FILE "vector-store.sqlite3"

/** @brief Name of the directory a store lives in under an application or state directory. */

#define VECTOR_STORE_DIR "vector-store"

/** @brief Former name of VECTOR_STORE_DIR, still found in older trees. */

#define VECTOR_STORE_LEGACY_DIR "chromadb"

/** @brief Version of the on-disk format this code reads and writes. */

#define VECTOR_STORE_FORMAT 1

/** @brief Collection metadata key that chooses the distance: "l2", "cosine" or "ip". */

#define VECTOR_STORE_SPACE_KEY "hnsw:space"

/** @brief Links per node in the upper layers of the graph; layer 0 has twice as many. */

#define VECTOR_STORE_HNSW_M 16

/** @brief Candidates examined when a node is linked into the graph. */

#define VECTOR_STORE_HNSW_EF_CONSTRUCTION 100

/** @brief Candidates examined by a search, at least; a search asking for more results widens it. */

#define VECTOR_STORE_HNSW_EF_SEARCH 100

/** @brief Results of a query that names no count. */

#define VECTOR_STORE_DEFAULT_N_RESULTS 10

/**
 * @brief Model the store embeds with when a collection is given texts instead of vectors.
 *
 * The name the embedding endpoint must serve it under.
 */

#define VECTOR_STORE_DEFAULT_MODEL "all-MiniLM-L6-v2"

/** @brief Tokens of a text the default model reads; the rest is cut. */

#define VECTOR_STORE_DEFAULT_MAX_SEQ 256

/** @brief Tag of the SPV_PTR value holding the embeddings of a result. */

#define VECTOR_STORE_VECTORS_TAG "vector_store_vectors"

/**
 * @brief Distance a collection ranks its neighbours by.
 */

enum vector_store_space {
	VECTOR_STORE_SPACE_L2,     /**< Squared Euclidean distance; the default. */
	VECTOR_STORE_SPACE_COSINE, /**< 1 - cosine similarity. */
	VECTOR_STORE_SPACE_IP,     /**< 1 - inner product. */
};

/**
 * @brief Fields of the records a read returns besides their ids.
 *
 * Or them together. 0 asks for the default: documents and metadatas, plus
 * distances for a query.
 */

enum vector_store_include {
	VECTOR_STORE_INCLUDE_DEFAULT = 0,
	VECTOR_STORE_INCLUDE_DOCUMENTS = 1 << 0,
	VECTOR_STORE_INCLUDE_METADATAS = 1 << 1,
	VECTOR_STORE_INCLUDE_EMBEDDINGS = 1 << 2, /**< vector_collection_get() only. */
	VECTOR_STORE_INCLUDE_DISTANCES = 1 << 3,  /**< vector_collection_query() only. */
	VECTOR_STORE_INCLUDE_NOTHING = 1 << 4,    /**< Ids alone: an empty selection. */
};

/**
 * @brief A batch of vectors of one dimension.
 */

struct vector_store_vectors {
	const float *data; /**< count * dim values, one vector after the other. */
	size_t count;      /**< Number of vectors. */
	size_t dim;        /**< Components per vector; 0 when count is 0. */
};

struct vector_store;
struct vector_collection;

/**
 * @brief Computes the embeddings of texts for a collection that was given none.
 *
 * @param ctx    Context given with the function.
 * @param texts  Texts to embed.
 * @param dim    Receives the number of components per vector.
 * @return texts->len * *dim values, one vector after the other, in the order
 *         of the texts; NULL with a pending error on failure.
 */

typedef float *(*vector_store_embed_fn)(void *ctx, const struct sp_strv *texts, size_t *dim);

/**
 * @brief Options of vector_collection_get(). All zero reads every record.
 */

struct vector_store_get_opts {
	const struct sp_strv *ids;    /**< Records to read; NULL for no selection by id. */
	const sp_val *where;          /**< Metadata filter; NULL for none. */
	const sp_val *where_document; /**< Document filter; NULL for none. */
	int64_t limit;                /**< Records returned at most; 0 for no limit. */
	int64_t offset;               /**< Matching records skipped first. */
	unsigned include;             /**< enum vector_store_include bits. */
};

/**
 * @brief Options of vector_collection_query().
 */

struct vector_store_query_opts {
	const float *query_embeddings;      /**< n_queries * dim values; NULL to embed
					     *   query_texts instead. */
	size_t n_queries;                   /**< Number of query vectors. */
	size_t dim;                         /**< Components per query vector. */
	const struct sp_strv *query_texts;  /**< Queries the store embeds itself; read only
					     *   when query_embeddings is NULL. */
	int64_t n_results;                  /**< Neighbours per query; 0 for
					     *   VECTOR_STORE_DEFAULT_N_RESULTS. */
	const sp_val *where;                /**< Metadata filter; NULL for none. */
	const sp_val *where_document;       /**< Document filter; NULL for none. */
	unsigned include;                   /**< enum vector_store_include bits. */
};

/**
 * @brief Gives the name a distance is stored under.
 *
 * @param space  Distance.
 * @return "l2", "cosine" or "ip".
 */

const char *vector_store_space_str(enum vector_store_space space);

/**
 * @brief Reads the name of a distance.
 *
 * @param text   "l2", "cosine" or "ip".
 * @param space  Receives the distance.
 * @return false when the name is none of the three.
 */

bool vector_store_space_parse(const char *text, enum vector_store_space *space);

/**
 * @brief Converts field names into a selection.
 *
 * @param names    Any of "documents", "metadatas", "embeddings", "distances";
 *                 NULL gives VECTOR_STORE_INCLUDE_DEFAULT and an empty list
 *                 VECTOR_STORE_INCLUDE_NOTHING.
 * @param include  Receives the enum vector_store_include bits.
 * @return 0; -1 with a pending error on failure.
 * @exception ValueError when a name is not a field.
 */

int vector_store_include_parse(const struct sp_strv *names, unsigned *include);

/**
 * @brief Gives one vector of a batch.
 *
 * @param vectors  Batch.
 * @param index    Position of the vector.
 * @return Its dim components; NULL when index is out of range.
 */

const float *vector_store_vectors_at(const struct vector_store_vectors *vectors, size_t index);

/**
 * @brief Tells whether a directory holds a store.
 *
 * @param path  Directory.
 * @return true when the catalogue file is there.
 */

bool vector_store_exists(const char *path);

/**
 * @brief Gives the store directory under a parent directory.
 *
 * A tree laid out before the rename keeps its store under
 * VECTOR_STORE_LEGACY_DIR: that one is used while the new one is absent. A
 * ChromaDB index left there is not a store and is ignored: it must be built
 * again.
 *
 * @param parent  Application, state or output directory.
 * @return parent/VECTOR_STORE_DIR, or parent/VECTOR_STORE_LEGACY_DIR when
 *         only that one holds a store.
 */

char *vector_store_dir_in(const char *parent);

/**
 * @brief Opens the store kept in a directory, creating both when missing.
 *
 * A store that exists but cannot be written is opened read-only, as
 * vector_store_open_readonly() does.
 *
 * @param path  Directory of the store.
 * @return The store; NULL with a pending error on failure.
 * @exception OSError when the directory cannot be created or read.
 * @exception VectorStoreError when the files are of another format version.
 */

struct vector_store *vector_store_open(const char *path);

/**
 * @brief Opens an existing store without ever writing to its directory.
 *
 * Meant for a store nobody is writing to: its databases are read as immutable
 * files. Every call that would change the store raises PermissionError.
 *
 * @param path  Directory of the store.
 * @return The store; NULL with a pending error on failure.
 * @exception FileNotFoundError when the directory holds no store.
 * @exception VectorStoreError when the files are of another format version.
 */

struct vector_store *vector_store_open_readonly(const char *path);

/**
 * @brief Releases the files and mappings of a store now instead of at collection time.
 *
 * The store and the collections obtained from it must not be used afterwards.
 *
 * @param store  Store; NULL is accepted.
 */

void vector_store_close(struct vector_store *store);

/**
 * @brief Gives the directory a store was opened on.
 *
 * @param store  Store.
 * @return The path given at opening.
 */

const char *vector_store_path(const struct vector_store *store);

/**
 * @brief Tells whether a store was opened read-only.
 *
 * @param store  Store.
 * @return true when no call may change it.
 */

bool vector_store_readonly(const struct vector_store *store);

/**
 * @brief Replaces the function that embeds texts given without vectors.
 *
 * Applies to the collections obtained from this store, before and after the
 * call.
 *
 * @param store  Store.
 * @param fn     Embedding function; NULL restores
 *               vector_store_default_embedding_function().
 * @param ctx    Context passed to fn.
 */

void vector_store_set_embedding_function(struct vector_store *store, vector_store_embed_fn fn,
					 void *ctx);

/**
 * @brief Embeds texts with the store's default model.
 *
 * Asks the embedding endpoint (retrieval/embedding.h) for
 * VECTOR_STORE_DEFAULT_MODEL: no prefix, texts cut at
 * VECTOR_STORE_DEFAULT_MAX_SEQ tokens, unit-length vectors.
 *
 * @param ctx    Unused.
 * @param texts  Texts to embed.
 * @param dim    Receives the number of components per vector.
 * @return texts->len * *dim values; NULL with a pending error on failure.
 * @exception EmbeddingEndpointError when no endpoint is configured, or it
 *            fails or does not serve the model.
 */

float *vector_store_default_embedding_function(void *ctx, const struct sp_strv *texts,
					       size_t *dim);

/**
 * @brief Lists the collections of a store.
 *
 * @param store  Store.
 * @return The collections in creation order (struct vector_collection *);
 *         NULL with a pending error on failure.
 * @exception VectorStoreError when the catalogue cannot be read.
 */

struct sp_vec *vector_store_list_collections(struct vector_store *store);

/**
 * @brief Opens a collection by name.
 *
 * @param store  Store.
 * @param name   Collection name.
 * @return The collection; NULL with a pending error on failure.
 * @exception NotFoundError "Collection [<name>] does not exist".
 * @exception VectorStoreError when the store cannot be read.
 */

struct vector_collection *vector_store_get_collection(struct vector_store *store,
						      const char *name);

/**
 * @brief Creates an empty collection.
 *
 * A name is 3 to 512 characters of [a-zA-Z0-9._-] that starts and ends with
 * a letter or a digit. The distance is read from the metadata key
 * VECTOR_STORE_SPACE_KEY and cannot change afterwards.
 *
 * @param store     Store.
 * @param name      Collection name.
 * @param metadata  Dict of str, int, float and bool values kept with the
 *                  collection; NULL for none.
 * @return The collection; NULL with a pending error on failure.
 * @exception InternalError "Collection [<name>] already exists".
 * @exception InvalidArgumentError when the name is refused, the metadata is
 *            an empty dict or names an unknown distance.
 * @exception PermissionError when the store is read-only.
 */

struct vector_collection *vector_store_create_collection(struct vector_store *store,
							 const char *name,
							 const sp_val *metadata);

/**
 * @brief Opens a collection, creating it when it does not exist.
 *
 * An existing collection keeps its own metadata: the one given is ignored.
 *
 * @param store     Store.
 * @param name      Collection name.
 * @param metadata  Metadata of a collection that has to be created; NULL for
 *                  none.
 * @return The collection; NULL with a pending error on failure.
 * @exception InvalidArgumentError as vector_store_create_collection().
 * @exception PermissionError when the collection is missing and the store is
 *            read-only.
 */

struct vector_collection *vector_store_get_or_create_collection(struct vector_store *store,
								const char *name,
								const sp_val *metadata);

/**
 * @brief Deletes a collection with its records and its index.
 *
 * Handles on the collection raise NotFoundError from then on.
 *
 * @param store  Store.
 * @param name   Collection name.
 * @return 0; -1 with a pending error on failure.
 * @exception NotFoundError "Collection [<name>] does not exist".
 * @exception PermissionError when the store is read-only.
 */

int vector_store_delete_collection(struct vector_store *store, const char *name);

/**
 * @brief Copies named collections into a new store, without writing to the source.
 *
 * The source is read as immutable files and must have no writer: its
 * directory is compared before and after the copy. Nothing is embedded again
 * and the graphs are copied as they are. On failure the destination is
 * removed.
 *
 * @param index  Directory of the source store.
 * @param out    Directory of the store to create; must not exist.
 * @param names  Names of the collections to copy; the ones the source does
 *               not have are left out.
 * @return A dict {collection name: number of records} of the collections
 *         copied; NULL with a pending error on failure.
 * @exception RuntimeError when `out` exists, a writer is active on the
 *            source, the source changed during the copy or a copied database
 *            fails its integrity check.
 * @exception FileNotFoundError when `index` holds no store.
 */

sp_val *vector_store_export(const char *index, const char *out, const struct sp_strv *names);

/**
 * @brief Gives the name of a collection.
 *
 * @param self  Collection.
 * @return The name it was opened under, or was last renamed to through this
 *         handle.
 */

const char *vector_collection_name(const struct vector_collection *self);

/**
 * @brief Gives the identifier of a collection, which a renaming keeps.
 *
 * @param self  Collection.
 * @return A UUID in its 36-character form.
 */

const char *vector_collection_id(const struct vector_collection *self);

/**
 * @brief Gives the metadata kept with a collection.
 *
 * @param self  Collection.
 * @return The dict as it was when the handle was obtained or last modified
 *         through it; NULL when the collection has none.
 */

sp_val *vector_collection_metadata(const struct vector_collection *self);

/**
 * @brief Gives the distance a collection ranks by.
 *
 * @param self  Collection.
 * @return The distance chosen at creation.
 */

enum vector_store_space vector_collection_space(const struct vector_collection *self);

/**
 * @brief Counts the records of a collection.
 *
 * @param self  Collection.
 * @return The count; -1 with a pending error on failure.
 * @exception NotFoundError when the collection was deleted.
 */

int64_t vector_collection_count(struct vector_collection *self);

/**
 * @brief Renames a collection, replaces its metadata, or both.
 *
 * @param self      Collection.
 * @param name      New name; NULL to keep the current one.
 * @param metadata  New metadata; NULL to keep the current one. The distance
 *                  cannot be changed.
 * @return 0; -1 with a pending error on failure.
 * @exception InternalError when another collection has the name.
 * @exception InvalidArgumentError when the name or the metadata is refused.
 * @exception NotFoundError when the collection was deleted.
 * @exception PermissionError when the store is read-only.
 */

int vector_collection_modify(struct vector_collection *self, const char *name,
			     const sp_val *metadata);

/**
 * @brief Adds records; an id the collection already has is left as it is.
 *
 * Without embeddings the documents are embedded by the store's embedding
 * function, and every record then needs a document.
 *
 * @param self        Collection.
 * @param ids         One id per record, each of them once.
 * @param documents   One text per record, NULL items for records without
 *                    one; NULL for no documents.
 * @param metadatas   List of one dict (str, int, float, bool values) or None
 *                    per record; NULL for no metadata.
 * @param embeddings  ids->len * dim values, one vector after the other; NULL
 *                    to embed the documents.
 * @param dim         Components per vector; ignored without embeddings.
 * @return 0; -1 with a pending error on failure.
 * @exception ValueError when ids is empty or repeats an id, the lists differ
 *            in length, a metadata dict is empty, or neither an embedding
 *            nor a document is given for a record.
 * @exception InvalidArgumentError "Collection expecting embedding with
 *            dimension of <n>, got <m>".
 * @exception EmbeddingEndpointError when the documents have to be embedded
 *            and the default embedding function fails.
 * @exception NotFoundError when the collection was deleted.
 * @exception PermissionError when the store is read-only.
 */

int vector_collection_add(struct vector_collection *self, const struct sp_strv *ids,
			  const struct sp_strv *documents, const sp_val *metadatas,
			  const float *embeddings, size_t dim);

/**
 * @brief Adds records, updating the ones whose id the collection already has.
 *
 * On an existing record the document and the embedding given replace the
 * stored ones, the metadata keys given are merged over the stored ones, and
 * a field that is not given is kept. A document given without an embedding
 * is embedded again. The record keeps its place in the insertion order.
 *
 * @param self        Collection.
 * @param ids         One id per record, each of them once.
 * @param documents   As vector_collection_add().
 * @param metadatas   As vector_collection_add().
 * @param embeddings  As vector_collection_add().
 * @param dim         Components per vector; ignored without embeddings.
 * @return 0; -1 with a pending error on failure.
 * @exception ValueError as vector_collection_add().
 * @exception InvalidArgumentError as vector_collection_add().
 * @exception EmbeddingEndpointError as vector_collection_add().
 * @exception NotFoundError when the collection was deleted.
 * @exception PermissionError when the store is read-only.
 */

int vector_collection_upsert(struct vector_collection *self, const struct sp_strv *ids,
			     const struct sp_strv *documents, const sp_val *metadatas,
			     const float *embeddings, size_t dim);

/**
 * @brief Reads records by id, by filter, or all of them, in insertion order.
 *
 * The result is a dict of parallel lists: "ids"; "documents" (str or None
 * each) and "metadatas" (dict or None each) when included, else None;
 * "embeddings" when included, read with vector_store_result_embeddings(),
 * else None; and "included", the names of the fields included. Ids the
 * collection does not have are left out.
 *
 * A metadata filter is {"key": value} or {"key": {op: value}} with op one of
 * "$eq", "$ne", "$gt", "$gte", "$lt", "$lte", "$in", "$nin" (the last two
 * take a list), and {"$and": [filters]} or {"$or": [filters]}. A document
 * filter is {"$contains": text} or {"$not_contains": text}, a case-sensitive
 * substring test, combined with "$and" and "$or" the same way.
 *
 * @param self  Collection.
 * @param opts  What to read; NULL for every record with the default fields.
 * @return The result; NULL with a pending error on failure.
 * @exception ValueError when ids is given empty, a filter is malformed, or
 *            distances are asked for.
 * @exception NotFoundError when the collection was deleted.
 */

sp_val *vector_collection_get(struct vector_collection *self,
			      const struct vector_store_get_opts *opts);

/**
 * @brief Finds the nearest records of each query vector.
 *
 * The result is a dict of lists holding one list per query, nearest first:
 * "ids"; "documents", "metadatas" and "distances" (floats) when included,
 * else None; and "included". A query gets fewer than n_results entries when
 * the collection, or the part of it the filters keep, is smaller; an empty
 * collection gives empty lists.
 *
 * @param self  Collection.
 * @param opts  The queries and what to return.
 * @return The result; NULL with a pending error on failure.
 * @exception ValueError when neither vectors nor texts are given, a filter
 *            is malformed, or embeddings are asked for.
 * @exception TypeError when n_results is negative.
 * @exception InvalidArgumentError when a query vector has not the dimension
 *            of the collection.
 * @exception EmbeddingEndpointError when the query texts have to be embedded
 *            and the default embedding function fails.
 * @exception NotFoundError when the collection was deleted.
 */

sp_val *vector_collection_query(struct vector_collection *self,
				const struct vector_store_query_opts *opts);

/**
 * @brief Deletes the records named by id, matched by the filters, or both at once.
 *
 * Ids the collection does not have are ignored.
 *
 * @param self            Collection.
 * @param ids             Records to delete; NULL for no selection by id.
 * @param where           Metadata filter as in vector_collection_get(); NULL
 *                        for none.
 * @param where_document  Document filter; NULL for none.
 * @return 0; -1 with a pending error on failure.
 * @exception ValueError when the three selections are NULL, or a filter is
 *            malformed.
 * @exception NotFoundError when the collection was deleted.
 * @exception PermissionError when the store is read-only.
 */

int vector_collection_delete(struct vector_collection *self, const struct sp_strv *ids,
			     const sp_val *where, const sp_val *where_document);

/**
 * @brief Gives the embeddings a read included.
 *
 * @param result  Result of vector_collection_get().
 * @return One vector per id, in the order of "ids"; NULL when the embeddings
 *         were not included.
 */

const struct vector_store_vectors *vector_store_result_embeddings(const sp_val *result);

/**
 * @brief Converts a list of a result into strings, None staying NULL.
 *
 * For "ids" and "documents" of vector_collection_get(), and for one query's
 * list of vector_collection_query().
 *
 * @param list  List of str and None values.
 * @return The strings in order, with a NULL item for each None; an empty
 *         vector when `list` is not a list.
 */

struct sp_strv *vector_store_result_strings(const sp_val *list);

#endif
