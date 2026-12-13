/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Persistent vector store: collections of records kept in SQLite, searched
 * through a memory-mapped HNSW graph. The on-disk format, the writing rules
 * and the recovery rules are described in vector_store.h.
 */

#include <client/retrieval/vector_store.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sqlite3.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <client/retrieval/embedding.h>

SP_EXC_DEFINE(VectorStoreError, Exception);
SP_EXC_DEFINE(NotFoundError, VectorStoreError);
SP_EXC_DEFINE(InvalidArgumentError, VectorStoreError);
SP_EXC_DEFINE(InternalError, VectorStoreError);

#define ITEMS_FILE "items.sqlite3"
#define HEADER_SIZE 4096
#define MAGIC "SPEARHNS"
#define NODE_DELETED 1u
#define NO_ENTRY UINT64_MAX
#define MAX_LEVEL 15
#define BUSY_TIMEOUT_MS 60000
#define BRUTE_FORCE_LIMIT 20000
#define FILE_VECTORS 0
#define FILE_GRAPH 1
#define FILE_UPPER 2

/**
 * @brief First page of graph.bin.
 */

struct hnsw_header {
	char magic[8];
	uint32_t version;
	uint32_t dimension;
	uint32_t space;
	uint32_t m;
	uint32_t ef_construction;
	uint32_t record_size;
	uint32_t max_level;
	uint32_t dirty;
	uint64_t capacity;    /**< Slots the three files have room for. */
	uint64_t slots;       /**< Slots whose node record is initialised. */
	uint64_t clean_slots; /**< Slots linked at the last sync. */
	uint64_t entry;       /**< Entry point of the graph; NO_ENTRY when empty. */
	uint64_t upper_size;  /**< Bytes of upper.bin in use. */
};

static_assert(sizeof(struct hnsw_header) == 80, "graph header layout");

/**
 * @brief One node record of graph.bin, followed by its 2 * m layer-0 links.
 */

struct hnsw_node {
	uint8_t level;
	uint8_t flags;
	uint16_t count;
	float norm;
	uint64_t upper;
	uint32_t links[];
};

static_assert(sizeof(struct hnsw_node) == 16, "graph record layout");

/**
 * @brief One generation of a collection's index, as mapped by this process.
 */

struct vindex {
	int64_t generation;
	char *dir;
	bool writable;
	int fds[3];
	uint8_t *maps[3];
	size_t lens[3];
	uint32_t dim;
	uint32_t m;
	size_t record_size;
	uint32_t *visited;  /**< Visit marks per slot, atomic memory. */
	size_t visited_len;
	uint32_t visit_tag;
};

struct vector_store {
	char *path;
	bool readonly;
	int mode; /**< enum db_mode of the databases when read-only. */
	bool closed;
	sqlite3 *catalog;
	pthread_mutex_t lock;
	vector_store_embed_fn embed;
	void *embed_ctx;
	struct sp_map *collections; /**< struct vector_collection * by id: one handle per collection. */
};

struct vector_collection {
	struct vector_store *store;
	char *name;
	char *id;
	sp_val *metadata;
	enum vector_store_space space;
	char *dir;
	sqlite3 *db;
	struct vindex *index;
	pthread_mutex_t lock;
};

/**
 * @brief State of a collection as one transaction of items.sqlite3 sees it.
 */

struct coll_state {
	int64_t dimension;
	int64_t count;
	int64_t generation;
	int64_t next_slot;
};

/**
 * @brief One neighbour candidate.
 */

struct cand {
	float d;
	uint32_t s;
};

/**
 * @brief A binary heap of candidates, nearest or farthest on top.
 */

struct heap {
	struct cand *items;
	size_t len;
	size_t cap;
	bool max; /**< Farthest on top when true. */
};

/**
 * @brief Decides whether a node may be returned by a search.
 */

struct accept {
	uint64_t limit;          /**< Slots at or beyond this are ignored. */
	const uint8_t *allowed;  /**< Bitmap of the slots a filter keeps; NULL for all. */
	size_t allowed_len;      /**< Bytes of the bitmap. */
	bool skip_deleted;       /**< Whether flagged nodes are refused. */
};

/* ---------------------------------------------------------------------- */
/* Small helpers                                                          */
/* ---------------------------------------------------------------------- */

/**
 * @brief Raises the error SQLite reports on a connection.
 *
 * @param db    Connection.
 * @param what  What was being done, for the message.
 * @return NULL, for the caller to return.
 */

static void *raise_sqlite(sqlite3 *db, const char *what)
{
	int code = db ? sqlite3_extended_errcode(db) : SQLITE_ERROR;
	const char *msg = db ? sqlite3_errmsg(db) : "no database";

	if ((code & 0xff) == SQLITE_READONLY)
		return sp_raise(&PermissionError, "%s: %s", what, msg);

	return sp_raise(&InternalError, "%s: %s", what, msg);
}

/**
 * @brief Runs statements without parameters or results.
 *
 * @param db   Connection.
 * @param sql  Statements.
 * @return 0; -1 with a pending error on failure.
 */

static int db_exec(sqlite3 *db, const char *sql)
{
	if (sqlite3_exec(db, sql, NULL, NULL, NULL) != SQLITE_OK) {
		raise_sqlite(db, "sqlite");

		return -1;
	}

	return 0;
}

/**
 * @brief Prepares one statement.
 *
 * @param db   Connection.
 * @param sql  Statement.
 * @return The statement; NULL with a pending error on failure.
 */

static sqlite3_stmt *db_prepare(sqlite3 *db, const char *sql)
{
	sqlite3_stmt *st = NULL;

	if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
		return static_cast<struct sqlite3_stmt*>(raise_sqlite(db, "sqlite prepare"));

	return st;
}

/**
 * @brief Binds a value to a parameter: None, bool, int, float or str.
 *
 * @param st   Statement.
 * @param idx  Parameter position, from 1.
 * @param v    Value; a list or a dict is bound as its JSON text.
 * @return The SQLite result code.
 */

static int bind_val(sqlite3_stmt *st, int idx, const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return sqlite3_bind_null(st, idx);
	case SPV_BOOL:
		return sqlite3_bind_int64(st, idx, v->u.b ? 1 : 0);
	case SPV_INT:
		return sqlite3_bind_int64(st, idx, v->u.i);
	case SPV_FLOAT:
		return sqlite3_bind_double(st, idx, v->u.f);
	case SPV_STR:
		return sqlite3_bind_text(st, idx, v->u.s, -1, SQLITE_TRANSIENT);
	default:
		return sqlite3_bind_text(st, idx, sp_json_dumps_ex(v, SP_JSON_UNICODE, -1), -1,
					 SQLITE_TRANSIENT);
	}
}

/**
 * @brief Binds the items of a list to the parameters 1 to n.
 *
 * @param st      Statement.
 * @param params  List of values; NULL binds nothing.
 */

static void bind_all(sqlite3_stmt *st, const sp_val *params)
{
	size_t i;

	for (i = 0; i < spv_len(params); i++)
		bind_val(st, (int)i + 1, spv_at(params, (int64_t)i));
}

/**
 * @brief Reads a text column, NULL staying NULL.
 *
 * @param st   Statement positioned on a row.
 * @param col  Column.
 * @return A collected copy; NULL for SQL NULL.
 */

static char *col_text(sqlite3_stmt *st, int col)
{
	const unsigned char *t = sqlite3_column_text(st, col);

	if (!t || sqlite3_column_type(st, col) == SQLITE_NULL)
		return NULL;

	return sp_strndup((const char *)t, (size_t)sqlite3_column_bytes(st, col));
}

/**
 * @brief Reads a JSON column into a value.
 *
 * @param st   Statement positioned on a row.
 * @param col  Column.
 * @return The value; NULL for SQL NULL or unreadable JSON.
 */

static sp_val *col_json(sqlite3_stmt *st, int col)
{
	char *text = col_text(st, col);
	sp_val *v;

	if (!text)
		return NULL;

	v = sp_json_loads(text);
	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	return v;
}

/**
 * @brief Escapes a path for a file: URI.
 *
 * @param path  Absolute or relative path.
 * @return "file:" followed by the escaped path.
 */

static char *file_uri(const char *path)
{
	struct sp_buf *b = sp_buf_new();
	const char *p;

	sp_buf_add(b, "file:");
	for (p = path; *p; p++) {
		if (*p == '%' || *p == '?' || *p == '#')
			sp_buf_addf(b, "%%%02X", (unsigned char)*p);
		else
			sp_buf_addc(b, *p);
	}

	return sp_buf_str(b);
}

/**
 * @brief How a database of the store is opened.
 */

enum db_mode {
	DB_WRITE,     /**< Read and write, in WAL mode. */
	DB_READ,      /**< Read only; as an immutable file when the log cannot be shared. */
	DB_IMMUTABLE, /**< Read as an immutable file: nothing is written next to it. */
};

/**
 * @brief Opens a database connection with given flags.
 *
 * @param uri    file: URI.
 * @param flags  SQLite open flags.
 * @param path   File, for the message.
 * @return The connection; NULL with a pending error on failure.
 */

static sqlite3 *db_open_uri(const char *uri, int flags, const char *path)
{
	sqlite3 *db = NULL;

	if (sqlite3_open_v2(uri, &db, flags | SQLITE_OPEN_URI | SQLITE_OPEN_NOMUTEX, NULL) !=
	    SQLITE_OK) {
		raise_sqlite(db, path);
		sqlite3_close(db);

		return NULL;
	}

	sqlite3_busy_timeout(db, BUSY_TIMEOUT_MS);

	return db;
}

/**
 * @brief Opens a database of the store.
 *
 * @param path        File.
 * @param mode        How to open it.
 * @param must_exist  Whether a missing file is an error rather than created.
 * @return The connection; NULL with a pending error on failure.
 */

static sqlite3 *db_open(const char *path, enum db_mode mode, bool must_exist)
{
	sqlite3 *db;

	if (mode == DB_WRITE) {
		db = db_open_uri(file_uri(path),
				 SQLITE_OPEN_READWRITE | (must_exist ? 0 : SQLITE_OPEN_CREATE), path);
		if (db && db_exec(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;") < 0) {
			sqlite3_close(db);

			return NULL;
		}

		return db;
	}

	if (mode == DB_READ) {
		db = db_open_uri(sp_cat(file_uri(path), "?mode=ro", NULL), SQLITE_OPEN_READONLY, path);
		if (db && sqlite3_exec(db, "SELECT count(*) FROM sqlite_master", NULL, NULL, NULL) ==
				  SQLITE_OK)
			return db;

		sqlite3_close(db);
		sp_err_clear();
	}

	return db_open_uri(sp_cat(file_uri(path), "?immutable=1", NULL), SQLITE_OPEN_READONLY, path);
}

/**
 * @brief Joins two path components.
 *
 * @param a  Directory.
 * @param b  Name inside it.
 * @return "a/b".
 */

static char *path_join(const char *a, const char *b)
{
	return sp_endswith(a, "/") ? sp_cat(a, b, NULL) : sp_cat(a, "/", b, NULL);
}

/**
 * @brief Creates a directory and its missing parents.
 *
 * @param path  Directory.
 * @return 0; -1 with a pending OSError on failure.
 */

static int mkdir_p(const char *path)
{
	char *copy = sp_strdup(path);
	char *p;

	for (p = copy + 1; *p; p++) {
		if (*p != '/')
			continue;

		*p = '\0';
		if (mkdir(copy, 0777) < 0 && errno != EEXIST) {
			sp_raise_errno(errno, copy);

			return -1;
		}

		*p = '/';
	}

	if (mkdir(copy, 0777) < 0 && errno != EEXIST) {
		sp_raise_errno(errno, copy);

		return -1;
	}

	return 0;
}

/**
 * @brief Removes a directory tree; what is already gone is not an error.
 *
 * @param path  Directory or file.
 */

static void rmtree(const char *path)
{
	struct stat st;
	DIR *d;
	struct dirent *e;

	if (lstat(path, &st) < 0)
		return;

	if (!S_ISDIR(st.st_mode)) {
		unlink(path);

		return;
	}

	d = opendir(path);
	if (d) {
		while ((e = readdir(d))) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;

			rmtree(path_join(path, e->d_name));
		}
		closedir(d);
	}

	rmdir(path);
}

/**
 * @brief Syncs a directory, so that the entries created in it are durable.
 *
 * @param path  Directory.
 */

static void sync_dir(const char *path)
{
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (fd >= 0) {
		fsync(fd);
		close(fd);
	}
}

/**
 * @brief Tells whether a name has the 36-character form of a UUID.
 *
 * @param s  Name.
 * @return true for 8-4-4-4-12 lowercase hex digits.
 */

static bool is_uuid(const char *s)
{
	size_t i;

	if (strlen(s) != 36)
		return false;

	for (i = 0; i < 36; i++) {
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (s[i] != '-')
				return false;
		} else if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) {
			return false;
		}
	}

	return true;
}

/* ---------------------------------------------------------------------- */
/* Public enum helpers                                                    */
/* ---------------------------------------------------------------------- */

/**
 * @brief Gives the name a distance is stored under.
 *
 * @param space  Distance.
 * @return "l2", "cosine" or "ip".
 */

const char *vector_store_space_str(enum vector_store_space space)
{
	switch (space) {
	case VECTOR_STORE_SPACE_COSINE:
		return "cosine";
	case VECTOR_STORE_SPACE_IP:
		return "ip";
	default:
		return "l2";
	}
}

/**
 * @brief Reads the name of a distance.
 *
 * @param text   "l2", "cosine" or "ip".
 * @param space  Receives the distance.
 * @return false when the name is none of the three.
 */

bool vector_store_space_parse(const char *text, enum vector_store_space *space)
{
	if (sp_streq(text, "l2"))
		*space = VECTOR_STORE_SPACE_L2;
	else if (sp_streq(text, "cosine"))
		*space = VECTOR_STORE_SPACE_COSINE;
	else if (sp_streq(text, "ip"))
		*space = VECTOR_STORE_SPACE_IP;
	else
		return false;

	return true;
}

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

int vector_store_include_parse(const struct sp_strv *names, unsigned *include)
{
	size_t i;
	unsigned bits = 0;

	if (!names) {
		*include = VECTOR_STORE_INCLUDE_DEFAULT;

		return 0;
	}

	for (i = 0; i < names->len; i++) {
		const char *n = names->items[i];

		if (sp_streq(n, "documents"))
			bits |= VECTOR_STORE_INCLUDE_DOCUMENTS;
		else if (sp_streq(n, "metadatas"))
			bits |= VECTOR_STORE_INCLUDE_METADATAS;
		else if (sp_streq(n, "embeddings"))
			bits |= VECTOR_STORE_INCLUDE_EMBEDDINGS;
		else if (sp_streq(n, "distances"))
			bits |= VECTOR_STORE_INCLUDE_DISTANCES;
		else
			return SP_RAISE_INT(&ValueError,
					    "Expected include item to be one of documents, "
					    "embeddings, metadatas, distances, got %s",
					    n ? n : "None");
	}

	*include = bits ? bits : (int)VECTOR_STORE_INCLUDE_NOTHING;

	return 0;
}

/**
 * @brief Gives one vector of a batch.
 *
 * @param vectors  Batch.
 * @param index    Position of the vector.
 * @return Its dim components; NULL when index is out of range.
 */

const float *vector_store_vectors_at(const struct vector_store_vectors *vectors, size_t index)
{
	if (!vectors || index >= vectors->count)
		return NULL;

	return vectors->data + index * vectors->dim;
}

/**
 * @brief Gives the embeddings a read included.
 *
 * @param result  Result of vector_collection_get().
 * @return One vector per id, in the order of "ids"; NULL when the embeddings
 *         were not included.
 */

const struct vector_store_vectors *vector_store_result_embeddings(const sp_val *result)
{
	sp_val *v = spv_get(result, "embeddings");

	if (spv_kind(v) != SPV_PTR || !sp_streq(v->tag, VECTOR_STORE_VECTORS_TAG))
		return NULL;

	return static_cast<const struct vector_store_vectors*>(v->u.ptr);
}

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

struct sp_strv *vector_store_result_strings(const sp_val *list)
{
	struct sp_strv *out = sp_strv_new();
	size_t i;

	if (!spv_is_list(list))
		return out;

	for (i = 0; i < spv_len(list); i++)
		sp_strv_push(out, spv_as_str(spv_at(list, (int64_t)i)));

	return out;
}

/* ---------------------------------------------------------------------- */
/* Candidate heaps                                                        */
/* ---------------------------------------------------------------------- */

/**
 * @brief Tells whether a candidate belongs above another in a heap.
 *
 * @param h  Heap.
 * @param a  First candidate.
 * @param b  Second candidate.
 * @return true when a has priority over b.
 */

static bool heap_before(const struct heap *h, struct cand a, struct cand b)
{
	return h->max ? a.d > b.d : a.d < b.d;
}

/**
 * @brief Adds a candidate to a heap.
 *
 * @param h  Heap.
 * @param c  Candidate.
 */

static void heap_push(struct heap *h, struct cand c)
{
	size_t i;

	if (h->len == h->cap) {
		h->cap = h->cap ? h->cap * 2 : 64;
		h->items = static_cast<struct cand*>(sp_realloc(h->items, h->cap * sizeof(*h->items)));
	}

	i = h->len++;
	while (i > 0) {
		size_t parent = (i - 1) / 2;

		if (!heap_before(h, c, h->items[parent]))
			break;

		h->items[i] = h->items[parent];
		i = parent;
	}
	h->items[i] = c;
}

/**
 * @brief Removes the top candidate of a heap.
 *
 * @param h  Heap, not empty.
 * @return The candidate removed.
 */

static struct cand heap_pop(struct heap *h)
{
	struct cand top = h->items[0];
	struct cand last = h->items[--h->len];
	size_t i = 0;

	for (;;) {
		size_t l = 2 * i + 1, r = l + 1, best = i;
		struct cand bc = last;

		if (l < h->len && heap_before(h, h->items[l], bc)) {
			best = l;
			bc = h->items[l];
		}

		if (r < h->len && heap_before(h, h->items[r], bc))
			best = r;

		if (best == i)
			break;

		h->items[i] = h->items[best];
		i = best;
	}

	if (h->len)
		h->items[i] = last;

	return top;
}

/**
 * @brief Orders candidates by distance, then by slot.
 *
 * @param a    First candidate.
 * @param b    Second candidate.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int cand_cmp(const void *a, const void *b, void *ctx)
{
	const struct cand *x = static_cast<const struct cand*>(a), *y = static_cast<const struct cand*>(b);

	if (x->d != y->d)
		return x->d < y->d ? -1 : 1;

	return x->s < y->s ? -1 : x->s > y->s;
}

/**
 * @brief Sorts candidates nearest first, stably.
 *
 * @param c  Candidates.
 * @param n  Their number.
 */

static void cands_sort(struct cand *c, size_t n)
{
	struct sp_vec v = { 0 };
	struct cand *copy;
	size_t i;

	if (n < 2)
		return;

	copy = static_cast<struct cand*>(sp_alloc_atomic(n * sizeof(*copy)));
	memcpy(copy, c, n * sizeof(*copy));
	v.items = static_cast<void**>(sp_alloc(n * sizeof(void *)));
	v.len = v.cap = n;
	for (i = 0; i < n; i++)
		v.items[i] = &copy[i];

	sp_vec_sort(&v, cand_cmp, NULL);
	for (i = 0; i < n; i++)
		c[i] = *(struct cand *)v.items[i];
}

/* ---------------------------------------------------------------------- */
/* Distances                                                              */
/* ---------------------------------------------------------------------- */

/**
 * @brief Inner product of two vectors.
 *
 * @param a  First vector.
 * @param b  Second vector.
 * @param n  Components.
 * @return a.b
 */

static float vdot(const float *a, const float *b, uint32_t n)
{
	float s0 = 0, s1 = 0, s2 = 0, s3 = 0;
	uint32_t i = 0;

	for (; i + 4 <= n; i += 4) {
		s0 += a[i] * b[i];
		s1 += a[i + 1] * b[i + 1];
		s2 += a[i + 2] * b[i + 2];
		s3 += a[i + 3] * b[i + 3];
	}

	for (; i < n; i++)
		s0 += a[i] * b[i];

	return (s0 + s1) + (s2 + s3);
}

/**
 * @brief Squared Euclidean distance of two vectors.
 *
 * @param a  First vector.
 * @param b  Second vector.
 * @param n  Components.
 * @return |a - b|^2
 */

static float vl2(const float *a, const float *b, uint32_t n)
{
	float s0 = 0, s1 = 0, s2 = 0, s3 = 0;
	uint32_t i = 0;

	for (; i + 4 <= n; i += 4) {
		float d0 = a[i] - b[i], d1 = a[i + 1] - b[i + 1];
		float d2 = a[i + 2] - b[i + 2], d3 = a[i + 3] - b[i + 3];

		s0 += d0 * d0;
		s1 += d1 * d1;
		s2 += d2 * d2;
		s3 += d3 * d3;
	}

	for (; i < n; i++) {
		float d = a[i] - b[i];

		s0 += d * d;
	}

	return (s0 + s1) + (s2 + s3);
}

/**
 * @brief Euclidean norm of a vector.
 *
 * @param a  Vector.
 * @param n  Components.
 * @return |a|
 */

static float vnorm(const float *a, uint32_t n)
{
	return sqrtf(vdot(a, a, n));
}

/**
 * @brief Distance of two vectors in a space.
 *
 * @param space  Distance.
 * @param a      First vector.
 * @param na     Its norm.
 * @param b      Second vector.
 * @param nb     Its norm.
 * @param n      Components.
 * @return The distance; smaller is nearer.
 */

static float vdistance(uint32_t space, const float *a, float na, const float *b, float nb,
		       uint32_t n)
{
	float p;

	switch (space) {
	case VECTOR_STORE_SPACE_IP:
		return 1.0f - vdot(a, b, n);
	case VECTOR_STORE_SPACE_COSINE:
		p = na * nb;

		return p > 0 ? 1.0f - vdot(a, b, n) / p : 1.0f;
	default:
		return vl2(a, b, n);
	}
}

/* ---------------------------------------------------------------------- */
/* Index files                                                            */
/* ---------------------------------------------------------------------- */

/**
 * @brief Gives the graph header of a mapped index.
 *
 * @param ix  Index.
 * @return The header, inside the mapping of graph.bin.
 */

static struct hnsw_header *ix_hdr(const struct vindex *ix)
{
	return (struct hnsw_header *)ix->maps[FILE_GRAPH];
}

/**
 * @brief Gives the slots the current mappings cover completely.
 *
 * @param ix  Index.
 * @return The number of slots whose vector and record are both mapped.
 */

static uint64_t ix_mapped_slots(const struct vindex *ix)
{
	uint64_t g, v;

	if (ix->lens[FILE_GRAPH] < HEADER_SIZE)
		return 0;

	g = (ix->lens[FILE_GRAPH] - HEADER_SIZE) / ix->record_size;
	v = ix->lens[FILE_VECTORS] / ((uint64_t)ix->dim * sizeof(float));

	return g < v ? g : v;
}

/**
 * @brief Gives the record of a node.
 *
 * @param ix  Index.
 * @param s   Slot.
 * @return The record; NULL when the slot is not mapped.
 */

static struct hnsw_node *ix_node(const struct vindex *ix, uint64_t s)
{
	if (s >= ix_mapped_slots(ix))
		return NULL;

	return (struct hnsw_node *)(ix->maps[FILE_GRAPH] + HEADER_SIZE + s * ix->record_size);
}

/**
 * @brief Gives the vector of a slot.
 *
 * @param ix  Index.
 * @param s   Slot, mapped.
 * @return Its dim components.
 */

static float *ix_vec(const struct vindex *ix, uint64_t s)
{
	return (float *)(ix->maps[FILE_VECTORS] + s * ix->dim * sizeof(float));
}

/**
 * @brief Gives the link list of a node at one layer.
 *
 * @param ix     Index.
 * @param node   Node record.
 * @param level  Layer.
 * @param count  Receives the number of links, bounded by the capacity.
 * @return The links; NULL when the node has no list at that layer or it is
 *         not mapped.
 */

static uint32_t *ix_links(const struct vindex *ix, const struct hnsw_node *node, uint32_t level,
			  uint32_t *count)
{
	uint32_t n;
	uint64_t off;
	uint32_t *p;

	if (level == 0) {
		n = __atomic_load_n(&node->count, __ATOMIC_ACQUIRE);
		*count = n < 2 * ix->m ? n : 2 * ix->m;

		return (uint32_t *)node->links;
	}

	if (level > node->level)
		return NULL;

	off = node->upper + (uint64_t)(level - 1) * (4 + 4 * ix->m);
	if (off + 4 + 4 * ix->m > ix->lens[FILE_UPPER])
		return NULL;

	p = (uint32_t *)(ix->maps[FILE_UPPER] + off);
	n = __atomic_load_n(&p[0], __ATOMIC_ACQUIRE);
	*count = n < ix->m ? n : ix->m;

	return p + 1;
}

/**
 * @brief Replaces the link list of a node at one layer.
 *
 * The links are written before the count, so that a reader racing the
 * rewrite only ever sees slot numbers that were valid.
 *
 * @param ix     Index, writable.
 * @param node   Node record.
 * @param level  Layer the node has.
 * @param links  New links.
 * @param n      Their number, within the layer's capacity.
 */

static void ix_set_links(struct vindex *ix, struct hnsw_node *node, uint32_t level,
			 const uint32_t *links, uint32_t n)
{
	uint32_t *p;

	if (level == 0) {
		memmove(node->links, links, n * sizeof(uint32_t));
		__atomic_store_n(&node->count, (uint16_t)n, __ATOMIC_RELEASE);

		return;
	}

	p = (uint32_t *)(ix->maps[FILE_UPPER] + node->upper + (uint64_t)(level - 1) * (4 + 4 * ix->m));
	memmove(p + 1, links, n * sizeof(uint32_t));
	__atomic_store_n(&p[0], n, __ATOMIC_RELEASE);
}

/**
 * @brief Gives the level of the node of a slot.
 *
 * A fixed function of the slot number: the same slots give the same graph.
 *
 * @param s  Slot.
 * @param m  Links per upper layer.
 * @return The level, from 0 to MAX_LEVEL.
 */

static uint32_t level_of(uint64_t s, uint32_t m)
{
	uint64_t z = s + 0x9E3779B97F4A7C15ull;
	double u;
	int level;

	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	z ^= z >> 31;
	u = ldexp((double)(z >> 11) + 1.0, -53);
	level = (int)(-log(u) / log((double)m));

	return level > MAX_LEVEL ? MAX_LEVEL : (uint32_t)level;
}

/**
 * @brief Maps the three files of an index again when their sizes changed.
 *
 * @param ix  Index.
 * @return 0; -1 with a pending error on failure.
 */

static int ix_map(struct vindex *ix)
{
	int f;

	for (f = 0; f < 3; f++) {
		struct stat st;
		void *p;

		if (fstat(ix->fds[f], &st) < 0) {
			sp_raise_errno(errno, ix->dir);

			return -1;
		}

		if ((size_t)st.st_size == ix->lens[f])
			continue;

		if (ix->maps[f])
			munmap(ix->maps[f], ix->lens[f]);

		ix->maps[f] = NULL;
		ix->lens[f] = 0;
		if (st.st_size == 0)
			continue;

		p = mmap(NULL, (size_t)st.st_size, PROT_READ | (ix->writable ? PROT_WRITE : 0),
			 MAP_SHARED, ix->fds[f], 0);
		if (p == MAP_FAILED) {
			sp_raise_errno(errno, ix->dir);

			return -1;
		}

		ix->maps[f] = static_cast<uint8_t*>(p);
		ix->lens[f] = (size_t)st.st_size;
	}

	if (ix->lens[FILE_GRAPH] < HEADER_SIZE) {
		sp_raise(&InternalError, "damaged index in %s: graph header missing", ix->dir);

		return -1;
	}

	return 0;
}

/**
 * @brief Releases the files and mappings of an index.
 *
 * @param ix  Index; NULL is accepted.
 */

static void ix_close(struct vindex *ix)
{
	int f;

	if (!ix)
		return;

	for (f = 0; f < 3; f++) {
		if (ix->maps[f])
			munmap(ix->maps[f], ix->lens[f]);

		if (ix->fds[f] >= 0)
			close(ix->fds[f]);

		ix->maps[f] = NULL;
		ix->lens[f] = 0;
		ix->fds[f] = -1;
	}
}

/**
 * @brief Gives the directory of one generation of a collection's index.
 *
 * @param coll_dir    Directory of the collection.
 * @param generation  Generation.
 * @return "<coll_dir>/index-<generation>".
 */

static char *ix_dir(const char *coll_dir, int64_t generation)
{
	return path_join(coll_dir, sp_fmt("index-%lld", (long long)generation));
}

static const char *const ix_files[3] = { "vectors.bin", "graph.bin", "upper.bin" };

/**
 * @brief Creates the empty files of a new generation.
 *
 * @param dir    Directory to create.
 * @param dim    Components per vector.
 * @param space  Distance.
 * @return 0; -1 with a pending error on failure.
 */

static int ix_create(const char *dir, uint32_t dim, enum vector_store_space space)
{
	struct hnsw_header h = { 0 };
	uint8_t page[HEADER_SIZE] = { 0 };
	int f;

	rmtree(dir);
	if (mkdir_p(dir) < 0)
		return -1;

	memcpy(h.magic, MAGIC, 8);
	h.version = VECTOR_STORE_FORMAT;
	h.dimension = dim;
	h.space = (uint32_t)space;
	h.m = VECTOR_STORE_HNSW_M;
	h.ef_construction = VECTOR_STORE_HNSW_EF_CONSTRUCTION;
	h.record_size = (uint32_t)(sizeof(struct hnsw_node) + 2 * VECTOR_STORE_HNSW_M * 4);
	h.entry = NO_ENTRY;
	memcpy(page, &h, sizeof(h));

	for (f = 0; f < 3; f++) {
		char *p = path_join(dir, ix_files[f]);
		int fd = open(p, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);

		if (fd < 0) {
			sp_raise_errno(errno, p);

			return -1;
		}

		if (f == FILE_GRAPH && write(fd, page, sizeof(page)) != (ssize_t)sizeof(page)) {
			sp_raise_errno(errno, p);
			close(fd);

			return -1;
		}

		fsync(fd);
		close(fd);
	}

	sync_dir(dir);

	return 0;
}

/**
 * @brief Opens one generation of an index and maps it.
 *
 * @param dir       Directory of the generation.
 * @param gen       Generation number.
 * @param writable  Whether this process writes to it.
 * @return The index; NULL with a pending error on failure (FileNotFoundError
 *         when the generation is gone).
 */

static struct vindex *ix_open(const char *dir, int64_t gen, bool writable)
{
	struct vindex *ix = SP_NEW(struct vindex);
	struct hnsw_header *h;
	int f;

	ix->generation = gen;
	ix->dir = sp_strdup(dir);
	ix->writable = writable;
	for (f = 0; f < 3; f++)
		ix->fds[f] = -1;

	for (f = 0; f < 3; f++) {
		char *p = path_join(dir, ix_files[f]);

		ix->fds[f] = open(p, (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC);
		if (ix->fds[f] < 0) {
			sp_raise_errno(errno, p);
			ix_close(ix);

			return NULL;
		}
	}

	if (ix_map(ix) < 0) {
		ix_close(ix);

		return NULL;
	}

	h = ix_hdr(ix);
	if (memcmp(h->magic, MAGIC, 8) != 0 || h->version != VECTOR_STORE_FORMAT || h->m == 0 ||
	    h->dimension == 0 || h->record_size != sizeof(struct hnsw_node) + 8 * h->m) {
		sp_raise(&InternalError, "damaged index in %s: bad graph header", dir);
		ix_close(ix);

		return NULL;
	}

	ix->dim = h->dimension;
	ix->m = h->m;
	ix->record_size = h->record_size;

	return ix;
}

/**
 * @brief Makes room in the files of an index.
 *
 * @param ix          Index, writable.
 * @param need_slots  Slots the files must hold.
 * @param need_upper  Bytes of upper.bin to add to what is in use.
 * @return 0; -1 with a pending error on failure.
 */

static int ix_grow(struct vindex *ix, uint64_t need_slots, uint64_t need_upper)
{
	struct hnsw_header *h = ix_hdr(ix);
	uint64_t cap = h->capacity, upper_end = h->upper_size + need_upper;
	bool changed = false;

	if (need_slots > cap) {
		uint64_t step = cap < (1u << 20) ? (cap < 1024 ? 1024 : cap) : (1u << 20);

		cap = cap + step;
		if (cap < need_slots)
			cap = need_slots;

		if (ftruncate(ix->fds[FILE_VECTORS], (off_t)(cap * ix->dim * sizeof(float))) < 0 ||
		    ftruncate(ix->fds[FILE_GRAPH], (off_t)(HEADER_SIZE + cap * ix->record_size)) < 0) {
			sp_raise_errno(errno, ix->dir);

			return -1;
		}

		changed = true;
	}

	if (upper_end > ix->lens[FILE_UPPER]) {
		uint64_t size = ix->lens[FILE_UPPER] * 2;

		if (size < upper_end)
			size = upper_end;

		if (size < 65536)
			size = 65536;

		if (ftruncate(ix->fds[FILE_UPPER], (off_t)size) < 0) {
			sp_raise_errno(errno, ix->dir);

			return -1;
		}

		changed = true;
	}

	if (changed && ix_map(ix) < 0)
		return -1;

	h = ix_hdr(ix);
	if (cap > h->capacity)
		h->capacity = cap;

	return 0;
}

/**
 * @brief Writes the mapped files of an index to disk.
 *
 * @param ix  Index, writable.
 * @return 0; -1 with a pending error on failure.
 */

static int ix_sync(struct vindex *ix)
{
	int f;

	for (f = 0; f < 3; f++) {
		if (ix->maps[f] && msync(ix->maps[f], ix->lens[f], MS_SYNC) < 0) {
			sp_raise_errno(errno, ix->dir);

			return -1;
		}
	}

	return 0;
}

/**
 * @brief Writes the graph header page to disk.
 *
 * @param ix  Index, writable.
 */

static void ix_sync_header(struct vindex *ix)
{
	msync(ix->maps[FILE_GRAPH], HEADER_SIZE, MS_SYNC);
}

/* ---------------------------------------------------------------------- */
/* Graph search and construction                                          */
/* ---------------------------------------------------------------------- */

/**
 * @brief Starts a new round of visit marks.
 *
 * @param ix     Index.
 * @param slots  Slots the round may visit.
 */

static void ix_new_visit(struct vindex *ix, uint64_t slots)
{
	if (ix->visited_len < slots) {
		size_t n = (size_t)slots + (size_t)slots / 2 + 64;

		ix->visited = static_cast<uint32_t*>(sp_alloc_atomic(n * sizeof(uint32_t)));
		memset(ix->visited, 0, n * sizeof(uint32_t));
		ix->visited_len = n;
		ix->visit_tag = 0;
	}

	if (++ix->visit_tag == 0) {
		memset(ix->visited, 0, ix->visited_len * sizeof(uint32_t));
		ix->visit_tag = 1;
	}
}

/**
 * @brief Marks a slot visited.
 *
 * @param ix  Index.
 * @param s   Slot, below the bound given to ix_new_visit().
 * @return true when it was already visited in this round.
 */

static bool ix_visit(struct vindex *ix, uint32_t s)
{
	if (ix->visited[s] == ix->visit_tag)
		return true;

	ix->visited[s] = ix->visit_tag;

	return false;
}

/**
 * @brief Distance of a query to a stored node.
 *
 * @param ix  Index.
 * @param q   Query vector.
 * @param qn  Its norm.
 * @param s   Slot, mapped.
 * @return The distance.
 */

static float ix_qdist(const struct vindex *ix, const float *q, float qn, uint32_t s)
{
	return vdistance(ix_hdr(ix)->space, q, qn, ix_vec(ix, s), ix_node(ix, s)->norm, ix->dim);
}

/**
 * @brief Tells whether a search may return a node.
 *
 * @param ix   Index.
 * @param acc  Acceptance rules; NULL accepts every node.
 * @param s    Slot.
 * @return true when it is a valid result.
 */

static bool ix_accepts(const struct vindex *ix, const struct accept *acc, uint32_t s)
{
	if (!acc)
		return true;

	if (s >= acc->limit)
		return false;

	if (acc->skip_deleted && (ix_node(ix, s)->flags & NODE_DELETED))
		return false;

	if (acc->allowed && ((size_t)s / 8 >= acc->allowed_len ||
			     !(acc->allowed[s / 8] & (1u << (s % 8)))))
		return false;

	return true;
}

/**
 * @brief Descends one layer greedily towards a query.
 *
 * @param ix     Index.
 * @param q      Query vector.
 * @param qn     Its norm.
 * @param ep     Entry slot.
 * @param d      In: distance of the entry; out: of the slot returned.
 * @param level  Layer.
 * @param limit  Slots at or beyond this are not followed.
 * @return The nearest slot reached.
 */

static uint32_t ix_greedy(const struct vindex *ix, const float *q, float qn, uint32_t ep, float *d,
			  uint32_t level, uint64_t limit)
{
	bool changed = true;

	while (changed) {
		struct hnsw_node *node = ix_node(ix, ep);
		uint32_t n, i, *links;

		changed = false;
		links = node ? ix_links(ix, node, level, &n) : NULL;
		for (i = 0; links && i < n; i++) {
			uint32_t c = links[i];
			float dc;

			if (c >= limit || !ix_node(ix, c))
				continue;

			dc = ix_qdist(ix, q, qn, c);
			if (dc < *d) {
				*d = dc;
				ep = c;
				changed = true;
			}
		}
	}

	return ep;
}

/**
 * @brief Searches one layer with a beam of ef candidates.
 *
 * Every node is traversed, but only the ones acc accepts enter the results.
 *
 * @param ix     Index.
 * @param q      Query vector.
 * @param qn     Its norm.
 * @param ep     Entry slot.
 * @param ep_d   Its distance.
 * @param level  Layer.
 * @param ef     Beam width.
 * @param acc    Acceptance rules; NULL accepts every node.
 * @param limit  Slots at or beyond this are not followed.
 * @param top    Receives the results, a farthest-on-top heap of at most ef.
 */

static void ix_search_layer(struct vindex *ix, const float *q, float qn, uint32_t ep, float ep_d,
			    uint32_t level, size_t ef, const struct accept *acc, uint64_t limit,
			    struct heap *top)
{
	struct heap cands = { .max = false };
	float bound = INFINITY;

	ix_new_visit(ix, limit);
	ix_visit(ix, ep);
	top->len = 0;
	top->max = true;
	if (ix_accepts(ix, acc, ep)) {
		heap_push(top, (struct cand){ ep_d, ep });
		bound = ep_d;
	}

	heap_push(&cands, (struct cand){ ep_d, ep });
	while (cands.len) {
		struct cand c = heap_pop(&cands);
		struct hnsw_node *node;
		uint32_t n, i, *links;

		if (c.d > bound && top->len >= ef)
			break;

		node = ix_node(ix, c.s);
		links = node ? ix_links(ix, node, level, &n) : NULL;
		for (i = 0; links && i < n; i++) {
			uint32_t s = links[i];
			float d;

			if (s >= limit || !ix_node(ix, s) || ix_visit(ix, s))
				continue;

			d = ix_qdist(ix, q, qn, s);
			if (top->len < ef || d < bound) {
				heap_push(&cands, (struct cand){ d, s });
				if (ix_accepts(ix, acc, s)) {
					heap_push(top, (struct cand){ d, s });
					if (top->len > ef)
						heap_pop(top);
				}

				if (top->len)
					bound = top->items[0].d;
			}
		}
	}
}

/**
 * @brief Keeps the candidates that are not closer to an already kept one.
 *
 * The heuristic keeps the graph navigable across clusters.
 *
 * @param ix     Index.
 * @param cands  Candidates, nearest first.
 * @param n      Their number.
 * @param m      Links to keep at most.
 * @param out    Receives the slots kept.
 * @return The number kept.
 */

static uint32_t ix_select(const struct vindex *ix, const struct cand *cands, size_t n, uint32_t m,
			  uint32_t *out)
{
	uint32_t kept = 0, space = ix_hdr(ix)->space;
	size_t i, j;

	for (i = 0; i < n && kept < m; i++) {
		const float *cv = ix_vec(ix, cands[i].s);
		float cn = ix_node(ix, cands[i].s)->norm;
		bool good = true;

		for (j = 0; j < kept; j++) {
			float d = vdistance(space, cv, cn, ix_vec(ix, out[j]), ix_node(ix, out[j])->norm,
					    ix->dim);

			if (d < cands[i].d) {
				good = false;
				break;
			}
		}

		if (good)
			out[kept++] = cands[i].s;
	}

	return kept;
}

/**
 * @brief Adds a back link from a neighbour to a new node, pruning when full.
 *
 * @param ix     Index, writable.
 * @param n      Neighbour slot.
 * @param s      New node.
 * @param level  Layer.
 */

static void ix_add_link(struct vindex *ix, uint32_t n, uint32_t s, uint32_t level)
{
	struct hnsw_node *node = ix_node(ix, n);
	uint32_t cap = level ? ix->m : 2 * ix->m;
	uint32_t count, i, *links = ix_links(ix, node, level, &count);
	uint32_t tmp[2 * VECTOR_STORE_HNSW_M + 1];
	struct cand cands[2 * VECTOR_STORE_HNSW_M + 1];
	const float *nv;

	if (!links)
		return;

	for (i = 0; i < count; i++)
		if (links[i] == s)
			return;

	if (count < cap) {
		memcpy(tmp, links, count * sizeof(uint32_t));
		tmp[count] = s;
		ix_set_links(ix, node, level, tmp, count + 1);

		return;
	}

	nv = ix_vec(ix, n);
	for (i = 0; i < count; i++)
		cands[i] = (struct cand){ vdistance(ix_hdr(ix)->space, nv, node->norm, ix_vec(ix, links[i]),
						    ix_node(ix, links[i])->norm, ix->dim),
					  links[i] };
	cands[count] = (struct cand){ vdistance(ix_hdr(ix)->space, nv, node->norm, ix_vec(ix, s),
						ix_node(ix, s)->norm, ix->dim),
				      s };
	cands_sort(cands, count + 1);
	i = ix_select(ix, cands, count + 1, cap, tmp);
	ix_set_links(ix, node, level, tmp, i);
}

/**
 * @brief Links an initialised node into the graph.
 *
 * @param ix  Index, writable; the node's record and vector are in place.
 * @param s   Slot.
 */

static void ix_link(struct vindex *ix, uint32_t s)
{
	struct hnsw_header *h = ix_hdr(ix);
	struct hnsw_node *node = ix_node(ix, s);
	const float *q = ix_vec(ix, s);
	uint32_t level = node->level, lc, top_level;
	uint32_t ep;
	float d;
	struct heap top = { .max = true };
	uint32_t sel[2 * VECTOR_STORE_HNSW_M];

	if (h->entry == NO_ENTRY || h->entry >= h->slots || h->entry == s) {
		h->max_level = level;
		h->entry = s;

		return;
	}

	ep = (uint32_t)h->entry;
	top_level = h->max_level;
	d = ix_qdist(ix, q, node->norm, ep);
	for (lc = top_level; lc > level; lc--)
		ep = ix_greedy(ix, q, node->norm, ep, &d, lc, h->slots);

	for (lc = (level < top_level ? level : top_level) + 1; lc-- > 0;) {
		struct cand *c;
		uint32_t n, i;

		ix_search_layer(ix, q, node->norm, ep, d, lc, VECTOR_STORE_HNSW_EF_CONSTRUCTION, NULL,
				h->slots, &top);
		c = static_cast<struct cand*>(sp_alloc_atomic((top.len + 1) * sizeof(*c)));
		memcpy(c, top.items, top.len * sizeof(*c));
		n = (uint32_t)top.len;

		/* The node itself can come back when it is linked again after a recovery. */

		for (i = 0; i < n; i++) {
			if (c[i].s == s) {
				c[i] = c[--n];
				i--;
			}
		}

		cands_sort(c, n);
		if (n) {
			ep = c[0].s;
			d = c[0].d;
		}

		n = ix_select(ix, c, n, ix->m, sel);
		ix_set_links(ix, node, lc, sel, n);
		for (i = 0; i < n; i++)
			ix_add_link(ix, sel[i], s, lc);
	}

	if (level > h->max_level) {
		h->max_level = level;
		h->entry = s;
	}
}

/**
 * @brief Finds the nearest accepted nodes of a query through the graph.
 *
 * @param ix   Index.
 * @param q    Query vector.
 * @param qn   Its norm.
 * @param k    Results wanted.
 * @param acc  Acceptance rules.
 * @param out  Receives the results, nearest first.
 * @return The number of results, at most k.
 */

static size_t ix_search(struct vindex *ix, const float *q, float qn, size_t k,
			const struct accept *acc, struct cand **out)
{
	struct hnsw_header *h = ix_hdr(ix);
	uint64_t limit = acc->limit < ix_mapped_slots(ix) ? acc->limit : ix_mapped_slots(ix);
	uint64_t entry = h->entry;
	uint32_t lc, ep;
	float d;
	struct heap top = { .max = true };
	size_t ef = k > VECTOR_STORE_HNSW_EF_SEARCH ? k : VECTOR_STORE_HNSW_EF_SEARCH;
	struct cand *res;
	size_t n;

	*out = NULL;
	if (entry == NO_ENTRY || entry >= limit)
		return 0;

	ep = (uint32_t)entry;
	d = ix_qdist(ix, q, qn, ep);
	for (lc = h->max_level; lc > 0; lc--)
		ep = ix_greedy(ix, q, qn, ep, &d, lc, limit);

	ix_search_layer(ix, q, qn, ep, d, 0, ef, acc, limit, &top);
	n = top.len;
	res = static_cast<struct cand*>(sp_alloc_atomic((n + 1) * sizeof(*res)));
	memcpy(res, top.items, n * sizeof(*res));
	cands_sort(res, n);
	*out = res;

	return n < k ? n : k;
}

/**
 * @brief Finds the nearest accepted nodes by comparing the query with each of them.
 *
 * @param ix     Index.
 * @param q      Query vector.
 * @param qn     Its norm.
 * @param k      Results wanted.
 * @param slots  Slots to compare with.
 * @param n      Their number.
 * @param acc    Acceptance rules.
 * @param out    Receives the results, nearest first.
 * @return The number of results, at most k.
 */

static size_t ix_brute(struct vindex *ix, const float *q, float qn, size_t k, const uint32_t *slots,
		       size_t n, const struct accept *acc, struct cand **out)
{
	struct heap top = { .max = true };
	struct cand *res;
	size_t i;

	for (i = 0; i < n; i++) {
		uint32_t s = slots[i];
		float d;

		if (!ix_node(ix, s) || !ix_accepts(ix, acc, s))
			continue;

		d = ix_qdist(ix, q, qn, s);
		if (top.len < k || d < top.items[0].d) {
			heap_push(&top, (struct cand){ d, s });
			if (top.len > k)
				heap_pop(&top);
		}
	}

	res = static_cast<struct cand*>(sp_alloc_atomic((top.len + 1) * sizeof(*res)));
	memcpy(res, top.items, top.len * sizeof(*res));
	cands_sort(res, top.len);
	*out = res;

	return top.len;
}

/* ---------------------------------------------------------------------- */
/* Validation                                                             */
/* ---------------------------------------------------------------------- */

/**
 * @brief Checks a collection name.
 *
 * @param name   Name.
 * @param field  Field named in the message: "name" or "new_name".
 * @return 0; -1 with a pending InvalidArgumentError when it is refused.
 */

static int check_name(const char *name, const char *field)
{
	size_t n = name ? strlen(name) : 0, i;
	bool ok = n >= 3 && n <= 512;

	for (i = 0; ok && i < n; i++) {
		char c = name[i];
		bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');

		if (!alnum && c != '.' && c != '_' && c != '-')
			ok = false;
		else if ((i == 0 || i == n - 1) && !alnum)
			ok = false;
	}

	if (ok)
		return 0;

	return SP_RAISE_INT(&InvalidArgumentError,
			    "Validation error: %s: Expected a name containing 3-512 characters from "
			    "[a-zA-Z0-9._-], starting and ending with a character in [a-zA-Z0-9]. "
			    "Got: %s",
			    field, name ? name : "");
}

/**
 * @brief Tells whether a value may be stored in metadata.
 *
 * @param v  Value.
 * @return true for a str, an int, a float or a bool.
 */

static bool is_scalar(const sp_val *v)
{
	enum spv_kind k = spv_kind(v);

	return k == SPV_STR || k == SPV_INT || k == SPV_FLOAT || k == SPV_BOOL;
}

/**
 * @brief Checks the metadata of a collection and reads its distance.
 *
 * @param metadata  Dict or NULL.
 * @param space     Receives the distance it names, l2 by default.
 * @return 0; -1 with a pending InvalidArgumentError when it is refused.
 */

static int check_collection_metadata(const sp_val *metadata, enum vector_store_space *space)
{
	const char *k;
	sp_val *v;

	*space = VECTOR_STORE_SPACE_L2;
	if (!metadata)
		return 0;

	if (!spv_is_dict(metadata))
		return SP_RAISE_INT(&InvalidArgumentError,
				    "Validation error: metadata: Expected a dict, got %s",
				    spv_repr(metadata));

	if (spv_len(metadata) == 0)
		return SP_RAISE_INT(&InvalidArgumentError,
				    "Validation error: metadata: Metadata cannot be empty");

	SPV_DICT_FOREACH(metadata, k, v) {
		if (!is_scalar(v))
			return SP_RAISE_INT(&InvalidArgumentError,
					    "Validation error: metadata: Expected a str, int, float or "
					    "bool value for %s, got %s",
					    k, spv_repr(v));
	}

	v = spv_get(metadata, VECTOR_STORE_SPACE_KEY);
	if (v && !vector_store_space_parse(spv_as_str(v), space))
		return SP_RAISE_INT(&InvalidArgumentError,
				    "Failed to parse hnsw parameters from segment metadata");

	return 0;
}

/**
 * @brief Checks the metadata of one record.
 *
 * @param md  Dict or None.
 * @param op  Operation named in the message.
 * @return 0; -1 with a pending ValueError when it is refused.
 */

static int check_record_metadata(const sp_val *md, const char *op)
{
	const char *k;
	sp_val *v;

	if (!md)
		return 0;

	if (!spv_is_dict(md))
		return SP_RAISE_INT(&ValueError,
				    "Expected metadata to be a dict or None, got %s as metadata in %s.",
				    spv_repr(md), op);

	if (spv_len(md) == 0)
		return SP_RAISE_INT(&ValueError,
				    "Expected metadata to be a non-empty dict, got 0 metadata attributes "
				    "in %s.",
				    op);

	SPV_DICT_FOREACH(md, k, v) {
		(void)k;
		if (v && !is_scalar(v))
			return SP_RAISE_INT(&ValueError,
					    "Expected metadata value to be a str, int, float, bool, or "
					    "None, got %s which is a %s in %s.",
					    spv_repr(v), spv_is_list(v) ? "list" : "dict", op);
	}

	return 0;
}

/* ---------------------------------------------------------------------- */
/* Filters                                                                */
/* ---------------------------------------------------------------------- */

/**
 * @brief Gives the JSON path of a metadata key.
 *
 * @param key  Key.
 * @param op   Operation named in the message.
 * @return '$."key"'; NULL with a pending ValueError for a key holding a
 *         double quote.
 */

static char *json_path(const char *key, const char *op)
{
	if (strchr(key, '"'))
		return static_cast<char*>(sp_raise(&ValueError, "Expected where key without a double quote, got %s in %s.",
				sp_repr(key), op));

	return sp_cat("$.\"", key, "\"", NULL);
}

/**
 * @brief Writes the test of a metadata key against one value, type for type.
 *
 * @param sql     Receives the SQL.
 * @param params  Receives its parameters.
 * @param path    JSON path of the key.
 * @param value   A str, an int, a float or a bool.
 */

static void sql_eq(struct sp_buf *sql, sp_val *params, const char *path, const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
		sp_buf_addf(sql, "(json_type(metadata, ?) = '%s')", value->u.b ? "true" : "false");
		spv_append(params, spv_str(path));
		break;
	case SPV_STR:
		sp_buf_add(sql, "(json_type(metadata, ?) = 'text' AND json_extract(metadata, ?) = ?)");
		spv_append(params, spv_str(path));
		spv_append(params, spv_str(path));
		spv_append(params, (sp_val *)value);
		break;
	default:
		sp_buf_add(sql, "(json_type(metadata, ?) IN ('integer', 'real') AND "
				"json_extract(metadata, ?) = ?)");
		spv_append(params, spv_str(path));
		spv_append(params, spv_str(path));
		spv_append(params, (sp_val *)value);
		break;
	}
}

/**
 * @brief Translates a metadata filter into SQL.
 *
 * @param where   Filter.
 * @param op      Operation named in the messages.
 * @param sql     Receives the SQL condition.
 * @param params  Receives its parameters.
 * @return 0; -1 with a pending ValueError when the filter is malformed.
 */

static int compile_where(const sp_val *where, const char *op, struct sp_buf *sql, sp_val *params)
{
	const char *key = NULL, *k;
	sp_val *value = NULL, *v;
	char *path;
	size_t i;

	if (!spv_is_dict(where))
		return SP_RAISE_INT(&ValueError, "Expected where to be a dict, got %s in %s.",
				    spv_repr(where), op);

	if (spv_len(where) != 1)
		return SP_RAISE_INT(&ValueError, "Expected where to have exactly one operator, got %s in %s.",
				    spv_repr(where), op);

	SPV_DICT_FOREACH(where, k, v) {
		key = k;
		value = v;
	}

	if (sp_streq(key, "$and") || sp_streq(key, "$or")) {
		if (!spv_is_list(value))
			return SP_RAISE_INT(&ValueError,
					    "Expected where value for $and or $or to be a list of where "
					    "expressions, got %s in %s.",
					    spv_repr(value), op);

		if (spv_len(value) < 2)
			return SP_RAISE_INT(&ValueError,
					    "Expected where value for $and or $or to be a list with at "
					    "least two where expressions, got %s in %s.",
					    spv_repr(value), op);

		sp_buf_add(sql, "(");
		for (i = 0; i < spv_len(value); i++) {
			if (i)
				sp_buf_add(sql, sp_streq(key, "$and") ? " AND " : " OR ");

			if (compile_where(spv_at(value, (int64_t)i), op, sql, params) < 0)
				return -1;
		}
		sp_buf_add(sql, ")");

		return 0;
	}

	path = json_path(key, op);
	if (!path)
		return -1;

	if (is_scalar(value)) {
		sql_eq(sql, params, path, value);

		return 0;
	}

	if (!spv_is_dict(value))
		return SP_RAISE_INT(&ValueError,
				    "Expected where value to be a str, int, float, or operator "
				    "expression, got %s in %s.",
				    spv_repr(value), op);

	if (spv_len(value) != 1)
		return SP_RAISE_INT(&ValueError,
				    "Expected operator expression to have exactly one operator, got %s "
				    "in %s.",
				    spv_repr(value), op);

	SPV_DICT_FOREACH(value, k, v) {
		key = k;
	}
	v = spv_get(value, key);

	if (sp_streq(key, "$gt") || sp_streq(key, "$gte") || sp_streq(key, "$lt") ||
	    sp_streq(key, "$lte")) {
		const char *cmp = sp_streq(key, "$gt") ? ">" : sp_streq(key, "$gte") ? ">=" :
				  sp_streq(key, "$lt") ? "<" : "<=";

		if (!spv_is_number(v))
			return SP_RAISE_INT(&ValueError,
					    "Expected operand value to be an int or a float for operator "
					    "%s, got %s in %s.",
					    key, spv_to_str(v), op);

		sp_buf_addf(sql, "(json_type(metadata, ?) IN ('integer', 'real') AND "
				 "json_extract(metadata, ?) %s ?)", cmp);
		spv_append(params, spv_str(path));
		spv_append(params, spv_str(path));
		spv_append(params, v);

		return 0;
	}

	if (sp_streq(key, "$eq") || sp_streq(key, "$ne")) {
		if (!is_scalar(v))
			return SP_RAISE_INT(&ValueError,
					    "Expected where operand value to be a str, int, float, or "
					    "bool, got %s in %s.",
					    spv_repr(v), op);

		if (sp_streq(key, "$ne"))
			sp_buf_add(sql, "NOT COALESCE(");

		sql_eq(sql, params, path, v);
		if (sp_streq(key, "$ne"))
			sp_buf_add(sql, ", 0)");

		return 0;
	}

	if (sp_streq(key, "$in") || sp_streq(key, "$nin")) {
		bool same = spv_is_list(v) && spv_len(v) > 0;

		if (!spv_is_list(v))
			return SP_RAISE_INT(&ValueError,
					    "Expected operand value to be an list for operator %s, got %s "
					    "in %s.",
					    key, spv_to_str(v), op);

		for (i = 0; same && i < spv_len(v); i++) {
			sp_val *a = spv_at(v, 0), *b = spv_at(v, (int64_t)i);

			if (!is_scalar(b) ||
			    (spv_is_number(a) ? !spv_is_number(b) : spv_kind(a) != spv_kind(b)))
				same = false;
		}

		if (!same)
			return SP_RAISE_INT(&ValueError,
					    "Expected where operand value to be a non-empty list, and all "
					    "values to be of the same type got %s in %s.",
					    spv_repr(v), op);

		sp_buf_add(sql, sp_streq(key, "$nin") ? "NOT COALESCE((" : "(");
		for (i = 0; i < spv_len(v); i++) {
			if (i)
				sp_buf_add(sql, " OR ");

			sql_eq(sql, params, path, spv_at(v, (int64_t)i));
		}
		sp_buf_add(sql, sp_streq(key, "$nin") ? "), 0)" : ")");

		return 0;
	}

	return SP_RAISE_INT(&ValueError,
			    "Expected where operator to be one of $gt, $gte, $lt, $lte, $ne, $eq, $in, "
			    "$nin, got %s in %s.",
			    key, op);
}

/**
 * @brief Translates a document filter into SQL.
 *
 * Substrings of three characters or more go through the trigram index, and
 * the match is confirmed on the text; shorter ones scan the documents.
 *
 * @param where   Filter.
 * @param op      Operation named in the messages.
 * @param sql     Receives the SQL condition.
 * @param params  Receives its parameters.
 * @return 0; -1 with a pending ValueError when the filter is malformed.
 */

static int compile_where_document(const sp_val *where, const char *op, struct sp_buf *sql,
				  sp_val *params)
{
	const char *key = NULL, *k, *needle;
	sp_val *value = NULL, *v;
	size_t i;
	bool negate;

	if (!spv_is_dict(where))
		return SP_RAISE_INT(&ValueError, "Expected where document to be a dict, got %s in %s.",
				    spv_repr(where), op);

	if (spv_len(where) != 1)
		return SP_RAISE_INT(&ValueError,
				    "Expected where document to have exactly one operator, got %s in %s.",
				    spv_repr(where), op);

	SPV_DICT_FOREACH(where, k, v) {
		key = k;
		value = v;
	}

	if (sp_streq(key, "$and") || sp_streq(key, "$or")) {
		if (!spv_is_list(value))
			return SP_RAISE_INT(&ValueError,
					    "Expected document value for $and or $or to be a list of where "
					    "document expressions, got %s in %s.",
					    spv_repr(value), op);

		if (spv_len(value) < 2)
			return SP_RAISE_INT(&ValueError,
					    "Expected document value for $and or $or to be a list with at "
					    "least two where document expressions, got %s in %s.",
					    spv_repr(value), op);

		sp_buf_add(sql, "(");
		for (i = 0; i < spv_len(value); i++) {
			if (i)
				sp_buf_add(sql, sp_streq(key, "$and") ? " AND " : " OR ");

			if (compile_where_document(spv_at(value, (int64_t)i), op, sql, params) < 0)
				return -1;
		}
		sp_buf_add(sql, ")");

		return 0;
	}

	if (!sp_streq(key, "$contains") && !sp_streq(key, "$not_contains"))
		return SP_RAISE_INT(&ValueError,
				    "Expected where document operator to be one of $contains, "
				    "$not_contains, $and, $or, got %s in %s.",
				    key, op);

	if (!spv_is_str(value))
		return SP_RAISE_INT(&ValueError,
				    "Expected where document operand value for operator %s to be a str, "
				    "got %s in %s.",
				    key, spv_to_str(value), op);

	needle = value->u.s;
	negate = sp_streq(key, "$not_contains");
	sp_buf_add(sql, negate ? "NOT COALESCE(" : "(");
	if (sp_cplen(needle) >= 3) {
		sp_buf_add(sql, "seq IN (SELECT rowid FROM documents WHERE documents MATCH ?) AND "
				"instr(document, ?) > 0");
		spv_append(params, spv_str(sp_cat("\"", sp_replace(needle, "\"", "\"\""), "\"", NULL)));
	} else {
		sp_buf_add(sql, "instr(document, ?) > 0");
	}
	spv_append(params, spv_str(needle));
	sp_buf_add(sql, negate ? ", 0)" : ")");

	return 0;
}

/**
 * @brief Builds the WHERE clause of a selection by ids and filters.
 *
 * @param ids             Ids, or NULL.
 * @param where           Metadata filter, or NULL.
 * @param where_document  Document filter, or NULL.
 * @param op              Operation named in the messages.
 * @param params          Receives the parameters.
 * @return The clause, "1" when nothing selects; NULL with a pending error.
 */

static char *compile_selection(const struct sp_strv *ids, const sp_val *where,
			       const sp_val *where_document, const char *op, sp_val *params)
{
	struct sp_buf *sql = sp_buf_new();
	bool any = false;

	if (ids) {
		sp_buf_add(sql, "id IN (SELECT value FROM json_each(?))");
		spv_append(params, spv_str(sp_json_dumps_ex(spv_from_strv(ids), SP_JSON_UNICODE, -1)));
		any = true;
	}

	if (where) {
		if (any)
			sp_buf_add(sql, " AND ");

		if (compile_where(where, op, sql, params) < 0)
			return NULL;

		any = true;
	}

	if (where_document) {
		if (any)
			sp_buf_add(sql, " AND ");

		if (compile_where_document(where_document, op, sql, params) < 0)
			return NULL;

		any = true;
	}

	return const_cast<char*>(any ? sp_buf_str(sql) : "1");
}

/* ---------------------------------------------------------------------- */
/* Store and collection handles                                           */
/* ---------------------------------------------------------------------- */

static const char catalog_schema[] =
	"BEGIN IMMEDIATE;"
	"CREATE TABLE IF NOT EXISTS store(key TEXT PRIMARY KEY, value TEXT);"
	"CREATE TABLE IF NOT EXISTS collections(seq INTEGER PRIMARY KEY AUTOINCREMENT,"
	" uuid TEXT NOT NULL UNIQUE, name TEXT NOT NULL UNIQUE, metadata TEXT);"
	"INSERT OR IGNORE INTO store(key, value) VALUES ('format', '1');"
	"COMMIT;";

static const char items_schema[] =
	"BEGIN IMMEDIATE;"
	"CREATE TABLE state(key TEXT PRIMARY KEY, value);"
	"CREATE TABLE items(seq INTEGER PRIMARY KEY, id TEXT NOT NULL UNIQUE,"
	" slot INTEGER NOT NULL UNIQUE, document TEXT, metadata TEXT);"
	"CREATE VIRTUAL TABLE documents USING fts5(document, content='items', content_rowid='seq',"
	" tokenize='trigram case_sensitive 1');"
	"CREATE TRIGGER items_ai AFTER INSERT ON items BEGIN"
	" INSERT INTO documents(rowid, document) VALUES (new.seq, new.document); END;"
	"CREATE TRIGGER items_ad AFTER DELETE ON items BEGIN"
	" INSERT INTO documents(documents, rowid, document) VALUES ('delete', old.seq, old.document);"
	" END;"
	"CREATE TRIGGER items_au AFTER UPDATE OF document ON items BEGIN"
	" INSERT INTO documents(documents, rowid, document) VALUES ('delete', old.seq, old.document);"
	" INSERT INTO documents(rowid, document) VALUES (new.seq, new.document); END;"
	"INSERT INTO state(key, value) VALUES ('format', 1), ('dimension', 0), ('count', 0),"
	" ('generation', 0), ('next_slot', 0);"
	"INSERT INTO state(key, value) VALUES ('space', ";

/**
 * @brief Checks that a store is of the format this code reads.
 *
 * @param db    Catalogue connection.
 * @param path  Directory of the store, for the message.
 * @return 0; -1 with a pending VectorStoreError otherwise.
 */

static int check_format(sqlite3 *db, const char *path)
{
	sqlite3_stmt *st = db_prepare(db, "SELECT value FROM store WHERE key = 'format'");
	char *format = NULL;

	if (!st)
		return -1;

	if (sqlite3_step(st) == SQLITE_ROW)
		format = col_text(st, 0);

	sqlite3_finalize(st);
	if (!sp_streq(format, "1"))
		return SP_RAISE_INT(&VectorStoreError, "unsupported vector store format %s in %s",
				    format ? format : "None", path);

	return 0;
}

/**
 * @brief Opens a store.
 *
 * @param path      Directory.
 * @param readonly  Whether to read its files as immutable.
 * @return The store; NULL with a pending error on failure.
 */

static struct vector_store *store_open(const char *path, bool readonly, enum db_mode mode)
{
	struct vector_store *s = SP_NEW(struct vector_store);
	char *cat = path_join(path, VECTOR_STORE_CATALOG_FILE);

	s->path = sp_strdup(path);
	s->readonly = readonly;
	s->mode = mode;
	s->collections = sp_map_new();
	pthread_mutex_init(&s->lock, NULL);
	s->catalog = db_open(cat, static_cast<db_mode>(readonly ? s->mode : DB_WRITE), false);
	if (!s->catalog)
		return NULL;

	if (!readonly && db_exec(s->catalog, catalog_schema) < 0) {
		sqlite3_exec(s->catalog, "ROLLBACK", NULL, NULL, NULL);
		sqlite3_close(s->catalog);

		return NULL;
	}

	if (check_format(s->catalog, path) < 0) {
		sqlite3_close(s->catalog);

		return NULL;
	}

	return s;
}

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

char *vector_store_dir_in(const char *parent)
{
	char *current = sp_path_join(parent, VECTOR_STORE_DIR, NULL);
	char *legacy = sp_path_join(parent, VECTOR_STORE_LEGACY_DIR, NULL);

	return !sp_fs_exists(current) && vector_store_exists(legacy) ? legacy : current;
}

/**
 * @brief Tells whether a directory holds a store.
 *
 * @param path  Directory.
 * @return true when the catalogue file is there.
 */

bool vector_store_exists(const char *path)
{
	struct stat st;

	return path && stat(path_join(path, VECTOR_STORE_CATALOG_FILE), &st) == 0 &&
	       S_ISREG(st.st_mode);
}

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

struct vector_store *vector_store_open(const char *path)
{
	char *cat = path_join(path, VECTOR_STORE_CATALOG_FILE);

	if (vector_store_exists(path) && (access(path, W_OK) != 0 || access(cat, W_OK) != 0))
		return store_open(path, true, DB_READ);

	if (mkdir_p(path) < 0)
		return NULL;

	return store_open(path, false, DB_WRITE);
}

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

struct vector_store *vector_store_open_readonly(const char *path)
{
	if (!vector_store_exists(path))
		return static_cast<struct vector_store*>(sp_raise_with(&FileNotFoundError, spv_int(ENOENT), "no vector store in %s",
				     path));

	return store_open(path, true, DB_IMMUTABLE);
}

/**
 * @brief Releases the database and the mappings of a collection handle.
 *
 * @param c  Collection.
 */

static void coll_release(struct vector_collection *c)
{
	if (c->index) {
		ix_close(c->index);
		c->index = NULL;
	}

	if (c->db) {
		sqlite3_close(c->db);
		c->db = NULL;
	}
}

/**
 * @brief Releases the files and mappings of a store now instead of at collection time.
 *
 * The store and the collections obtained from it must not be used afterwards.
 *
 * @param store  Store; NULL is accepted.
 */

void vector_store_close(struct vector_store *store)
{
	struct sp_vec *all;
	size_t i;

	if (!store || store->closed)
		return;

	pthread_mutex_lock(&store->lock);
	all = sp_map_values(store->collections);
	for (i = 0; i < all->len; i++) {
		struct vector_collection *c = static_cast<struct vector_collection*>(all->items[i]);

		pthread_mutex_lock(&c->lock);
		coll_release(c);
		pthread_mutex_unlock(&c->lock);
	}

	sp_map_clear(store->collections);
	sqlite3_close(store->catalog);
	store->catalog = NULL;
	store->closed = true;
	pthread_mutex_unlock(&store->lock);
}

/**
 * @brief Gives the directory a store was opened on.
 *
 * @param store  Store.
 * @return The path given at opening.
 */

const char *vector_store_path(const struct vector_store *store)
{
	return store->path;
}

/**
 * @brief Tells whether a store was opened read-only.
 *
 * @param store  Store.
 * @return true when no call may change it.
 */

bool vector_store_readonly(const struct vector_store *store)
{
	return store->readonly;
}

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
					 void *ctx)
{
	store->embed = fn;
	store->embed_ctx = ctx;
}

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
					       size_t *dim)
{
	sp_val *semantics = spv_dict_of("model", spv_str(VECTOR_STORE_DEFAULT_MODEL),
					"prefix", spv_str(""),
					"max_seq_length", spv_int(VECTOR_STORE_DEFAULT_MAX_SEQ),
					"normalize", spv_bool(true),
					"batch_size", spv_int(32),
					"trust_remote_code", spv_bool(false), NULL);
	struct vector_store_vectors *v = embedding_endpoint_embed(texts, semantics, false);

	if (!v)
		return NULL;

	*dim = v->dim;

	return static_cast<float*>(v->data ? (float *)v->data : sp_alloc_atomic(sizeof(float)));
}

/**
 * @brief Gives the handle of a collection, one per collection and store.
 *
 * @param store     Store; its lock is held.
 * @param id        Identifier of the collection.
 * @param name      Its current name.
 * @param metadata  Its current metadata, JSON text or NULL.
 * @return The handle, its name and metadata refreshed.
 */

static struct vector_collection *coll_handle(struct vector_store *store, const char *id,
					     const char *name, const char *metadata)
{
	struct vector_collection *c = static_cast<struct vector_collection*>(sp_map_get(store->collections, id));
	sp_val *md = metadata ? sp_json_loads(metadata) : NULL;
	enum vector_store_space space = VECTOR_STORE_SPACE_L2;

	if (sp_err()) {
		sp_err_clear();
		md = NULL;
	}

	if (!c) {
		c = SP_NEW(struct vector_collection);
		c->store = store;
		c->id = sp_strdup(id);
		c->dir = path_join(store->path, id);
		pthread_mutex_init(&c->lock, NULL);
		sp_map_set(store->collections, id, c);
	}

	vector_store_space_parse(spv_as_str(spv_get(md, VECTOR_STORE_SPACE_KEY)), &space);
	c->name = sp_strdup(name);
	c->metadata = spv_is_dict(md) ? md : NULL;
	c->space = space;

	return c;
}

/**
 * @brief Fails when a store was closed.
 *
 * @param store  Store.
 * @return 0; -1 with a pending VectorStoreError when it was closed.
 */

static int store_check_open(const struct vector_store *store)
{
	if (store->closed)
		return SP_RAISE_INT(&VectorStoreError, "vector store %s is closed", store->path);

	return 0;
}

/**
 * @brief Removes the collection directories the catalogue no longer names.
 *
 * Run inside a write transaction of the catalogue, so that no collection is
 * being created meanwhile.
 *
 * @param store  Store, writable; its lock is held.
 */

static void sweep_orphans(struct vector_store *store)
{
	DIR *d = opendir(store->path);
	struct dirent *e;
	sqlite3_stmt *st = db_prepare(store->catalog, "SELECT 1 FROM collections WHERE uuid = ?");

	if (!st) {
		sp_err_clear();
		if (d)
			closedir(d);

		return;
	}

	while (d && (e = readdir(d))) {
		if (!is_uuid(e->d_name))
			continue;

		sqlite3_reset(st);
		sqlite3_bind_text(st, 1, e->d_name, -1, SQLITE_TRANSIENT);
		if (sqlite3_step(st) == SQLITE_DONE)
			rmtree(path_join(store->path, e->d_name));
	}

	sqlite3_finalize(st);
	if (d)
		closedir(d);
}

/**
 * @brief Lists the collections of a store.
 *
 * @param store  Store.
 * @return The collections in creation order (struct vector_collection *);
 *         NULL with a pending error on failure.
 * @exception VectorStoreError when the catalogue cannot be read.
 */

struct sp_vec *vector_store_list_collections(struct vector_store *store)
{
	struct sp_vec *out = sp_vec_new();
	sqlite3_stmt *st;
	int rc;

	if (store_check_open(store) < 0)
		return NULL;

	pthread_mutex_lock(&store->lock);
	st = db_prepare(store->catalog, "SELECT uuid, name, metadata FROM collections ORDER BY seq");
	if (!st) {
		pthread_mutex_unlock(&store->lock);

		return NULL;
	}

	while ((rc = sqlite3_step(st)) == SQLITE_ROW)
		sp_vec_push(out, coll_handle(store, col_text(st, 0), col_text(st, 1), col_text(st, 2)));

	sqlite3_finalize(st);
	if (rc != SQLITE_DONE)
		raise_sqlite(store->catalog, "listing collections");

	pthread_mutex_unlock(&store->lock);

	return sp_err() ? NULL : out;
}

/**
 * @brief Looks a collection up in the catalogue.
 *
 * @param store  Store; its lock is held.
 * @param name   Collection name.
 * @return The handle; NULL without a pending error when the name is unknown,
 *         with one on failure.
 */

static struct vector_collection *catalog_find(struct vector_store *store, const char *name)
{
	sqlite3_stmt *st = db_prepare(store->catalog,
				      "SELECT uuid, name, metadata FROM collections WHERE name = ?");
	struct vector_collection *c = NULL;
	int rc;

	if (!st)
		return NULL;

	sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
	rc = sqlite3_step(st);
	if (rc == SQLITE_ROW)
		c = coll_handle(store, col_text(st, 0), col_text(st, 1), col_text(st, 2));
	else if (rc != SQLITE_DONE)
		raise_sqlite(store->catalog, "reading the catalogue");

	sqlite3_finalize(st);

	return c;
}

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
						      const char *name)
{
	struct vector_collection *c;

	if (store_check_open(store) < 0)
		return NULL;

	pthread_mutex_lock(&store->lock);
	c = catalog_find(store, name);
	pthread_mutex_unlock(&store->lock);
	if (!c && !sp_err())
		sp_raise(&NotFoundError, "Collection [%s] does not exist", name ? name : "None");

	return c;
}

/**
 * @brief Creates a collection whose name and metadata were checked.
 *
 * @param store     Store, writable.
 * @param name      Name.
 * @param metadata  Metadata or NULL.
 * @param existing  Whether an existing collection is returned instead of refused.
 * @return The collection; NULL with a pending error on failure.
 */

static struct vector_collection *catalog_create(struct vector_store *store, const char *name,
						const sp_val *metadata, bool existing)
{
	struct vector_collection *c;
	char *id, *dir, *md_text = NULL;
	enum vector_store_space space = VECTOR_STORE_SPACE_L2;
	sqlite3 *items;
	sqlite3_stmt *st;
	int rc;

	pthread_mutex_lock(&store->lock);
	if (db_exec(store->catalog, "BEGIN IMMEDIATE") < 0)
		goto fail_unlocked_txn;

	c = catalog_find(store, name);
	if (c || sp_err()) {
		sqlite3_exec(store->catalog, "ROLLBACK", NULL, NULL, NULL);
		pthread_mutex_unlock(&store->lock);
		if (c && !existing)
			return static_cast<struct vector_collection*>(sp_raise(&InternalError, "Collection [%s] already exists", name));

		return c;
	}

	sweep_orphans(store);
	id = sp_uuid4();
	dir = path_join(store->path, id);
	if (mkdir_p(dir) < 0)
		goto fail;

	items = db_open(path_join(dir, ITEMS_FILE), DB_WRITE, false);
	if (!items)
		goto fail_dir;

	vector_store_space_parse(spv_as_str(spv_get(metadata, VECTOR_STORE_SPACE_KEY)), &space);
	if (db_exec(items, sp_cat(items_schema, "'", vector_store_space_str(space), "');", NULL)) < 0 ||
	    db_exec(items, "COMMIT") < 0) {
		sqlite3_close(items);
		goto fail_dir;
	}

	sqlite3_close(items);
	sync_dir(dir);
	if (metadata)
		md_text = sp_json_dumps_ex(metadata, SP_JSON_UNICODE, -1);

	st = db_prepare(store->catalog,
			"INSERT INTO collections(uuid, name, metadata) VALUES (?, ?, ?)");
	if (!st)
		goto fail_dir;

	sqlite3_bind_text(st, 1, id, -1, SQLITE_TRANSIENT);
	sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
	if (md_text)
		sqlite3_bind_text(st, 3, md_text, -1, SQLITE_TRANSIENT);
	else
		sqlite3_bind_null(st, 3);

	rc = sqlite3_step(st);
	sqlite3_finalize(st);
	if (rc != SQLITE_DONE) {
		raise_sqlite(store->catalog, "creating the collection");
		goto fail_dir;
	}

	if (db_exec(store->catalog, "COMMIT") < 0)
		goto fail_dir;

	c = coll_handle(store, id, name, md_text);
	pthread_mutex_unlock(&store->lock);

	return c;

fail_dir:
	rmtree(dir);
fail:
	sqlite3_exec(store->catalog, "ROLLBACK", NULL, NULL, NULL);
fail_unlocked_txn:
	pthread_mutex_unlock(&store->lock);

	return NULL;
}

/**
 * @brief Fails when a store may not be changed.
 *
 * @param store  Store.
 * @return 0; -1 with a pending PermissionError when it is read-only.
 */

static int store_check_writable(const struct vector_store *store)
{
	if (store_check_open(store) < 0)
		return -1;

	if (store->readonly)
		return SP_RAISE_INT(&PermissionError, "vector store %s is read-only", store->path);

	return 0;
}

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
							 const sp_val *metadata)
{
	enum vector_store_space space;

	if (check_name(name, "name") < 0 || check_collection_metadata(metadata, &space) < 0 ||
	    store_check_writable(store) < 0)
		return NULL;

	return catalog_create(store, name, metadata, false);
}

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
								const sp_val *metadata)
{
	enum vector_store_space space;
	struct vector_collection *c;

	if (check_name(name, "name") < 0 || check_collection_metadata(metadata, &space) < 0 ||
	    store_check_open(store) < 0)
		return NULL;

	if (store->readonly) {
		pthread_mutex_lock(&store->lock);
		c = catalog_find(store, name);
		pthread_mutex_unlock(&store->lock);
		if (!c && !sp_err())
			sp_raise(&PermissionError, "vector store %s is read-only", store->path);

		return c;
	}

	return catalog_create(store, name, metadata, true);
}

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

int vector_store_delete_collection(struct vector_store *store, const char *name)
{
	struct vector_collection *c;
	sqlite3_stmt *st;
	int rc;

	if (store_check_writable(store) < 0)
		return -1;

	pthread_mutex_lock(&store->lock);
	if (db_exec(store->catalog, "BEGIN IMMEDIATE") < 0) {
		pthread_mutex_unlock(&store->lock);

		return -1;
	}

	c = catalog_find(store, name);
	if (!c) {
		sqlite3_exec(store->catalog, "ROLLBACK", NULL, NULL, NULL);
		pthread_mutex_unlock(&store->lock);
		if (!sp_err())
			sp_raise(&NotFoundError, "Collection [%s] does not exist", name ? name : "None");

		return -1;
	}

	st = db_prepare(store->catalog, "DELETE FROM collections WHERE uuid = ?");
	rc = st ? (sqlite3_bind_text(st, 1, c->id, -1, SQLITE_TRANSIENT), sqlite3_step(st))
		: SQLITE_ERROR;
	sqlite3_finalize(st);
	if (rc != SQLITE_DONE || db_exec(store->catalog, "COMMIT") < 0) {
		if (!sp_err())
			raise_sqlite(store->catalog, "deleting the collection");

		sqlite3_exec(store->catalog, "ROLLBACK", NULL, NULL, NULL);
		pthread_mutex_unlock(&store->lock);

		return -1;
	}

	sp_map_del(store->collections, c->id);
	pthread_mutex_unlock(&store->lock);

	pthread_mutex_lock(&c->lock);
	coll_release(c);
	pthread_mutex_unlock(&c->lock);
	rmtree(c->dir);
	sync_dir(store->path);

	return 0;
}

/**
 * @brief Gives the name of a collection.
 *
 * @param self  Collection.
 * @return The name it was opened under, or was last renamed to through this
 *         handle.
 */

const char *vector_collection_name(const struct vector_collection *self)
{
	return self->name;
}

/**
 * @brief Gives the identifier of a collection, which a renaming keeps.
 *
 * @param self  Collection.
 * @return A UUID in its 36-character form.
 */

const char *vector_collection_id(const struct vector_collection *self)
{
	return self->id;
}

/**
 * @brief Gives the metadata kept with a collection.
 *
 * @param self  Collection.
 * @return The dict as it was when the handle was obtained or last modified
 *         through it; NULL when the collection has none.
 */

sp_val *vector_collection_metadata(const struct vector_collection *self)
{
	return self->metadata;
}

/**
 * @brief Gives the distance a collection ranks by.
 *
 * @param self  Collection.
 * @return The distance chosen at creation.
 */

enum vector_store_space vector_collection_space(const struct vector_collection *self)
{
	return self->space;
}

/* ---------------------------------------------------------------------- */
/* Collection internals                                                   */
/* ---------------------------------------------------------------------- */

/**
 * @brief Checks that a collection still exists and opens its database.
 *
 * @param c  Collection; its lock is held.
 * @return 0; -1 with a pending NotFoundError when it was deleted.
 */

static int coll_alive(struct vector_collection *c)
{
	struct vector_store *store = c->store;
	sqlite3_stmt *st;
	int rc;

	if (store_check_open(store) < 0)
		return -1;

	pthread_mutex_lock(&store->lock);
	st = db_prepare(store->catalog, "SELECT 1 FROM collections WHERE uuid = ?");
	rc = st ? (sqlite3_bind_text(st, 1, c->id, -1, SQLITE_TRANSIENT), sqlite3_step(st))
		: SQLITE_ERROR;
	sqlite3_finalize(st);
	pthread_mutex_unlock(&store->lock);
	if (rc == SQLITE_DONE) {
		coll_release(c);

		return SP_RAISE_INT(&NotFoundError, "Collection [%s] does not exist", c->name);
	}

	if (rc != SQLITE_ROW) {
		if (!sp_err())
			raise_sqlite(store->catalog, "reading the catalogue");

		return -1;
	}

	if (!c->db) {
		c->db = db_open(path_join(c->dir, ITEMS_FILE),
				static_cast<db_mode>(store->readonly ? store->mode : DB_WRITE), true);
		if (!c->db)
			return -1;

		st = db_prepare(c->db, "SELECT value FROM state WHERE key = 'space'");
		if (!st)
			return -1;

		if (sqlite3_step(st) == SQLITE_ROW)
			vector_store_space_parse((const char *)sqlite3_column_text(st, 0), &c->space);

		sqlite3_finalize(st);
	}

	return 0;
}

/**
 * @brief Reads the state of a collection in the current transaction.
 *
 * @param c   Collection.
 * @param st  Receives the state.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_state(struct vector_collection *c, struct coll_state *st)
{
	sqlite3_stmt *q = db_prepare(c->db, "SELECT key, value FROM state");
	int rc;

	if (!q)
		return -1;

	memset(st, 0, sizeof(*st));
	while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
		const char *k = (const char *)sqlite3_column_text(q, 0);
		int64_t v = sqlite3_column_int64(q, 1);

		if (sp_streq(k, "dimension"))
			st->dimension = v;
		else if (sp_streq(k, "count"))
			st->count = v;
		else if (sp_streq(k, "generation"))
			st->generation = v;
		else if (sp_streq(k, "next_slot"))
			st->next_slot = v;
	}

	sqlite3_finalize(q);
	if (rc != SQLITE_DONE) {
		raise_sqlite(c->db, "reading the collection state");

		return -1;
	}

	return 0;
}

/**
 * @brief Writes the state of a collection in the current transaction.
 *
 * @param c   Collection.
 * @param st  State.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_state_save(struct vector_collection *c, const struct coll_state *st)
{
	sqlite3_stmt *q = db_prepare(c->db, "UPDATE state SET value = ? WHERE key = ?");
	const char *keys[4] = { "dimension", "count", "generation", "next_slot" };
	int64_t vals[4] = { st->dimension, st->count, st->generation, st->next_slot };
	int i;

	if (!q)
		return -1;

	for (i = 0; i < 4; i++) {
		sqlite3_reset(q);
		sqlite3_bind_int64(q, 1, vals[i]);
		sqlite3_bind_text(q, 2, keys[i], -1, SQLITE_STATIC);
		if (sqlite3_step(q) != SQLITE_DONE) {
			raise_sqlite(c->db, "writing the collection state");
			sqlite3_finalize(q);

			return -1;
		}
	}

	sqlite3_finalize(q);

	return 0;
}

/**
 * @brief Maps the generation of the index a state names.
 *
 * @param c         Collection.
 * @param st        State read in the current transaction, with a dimension.
 * @param writable  Whether the caller writes to it.
 * @return 0; -1 with a pending error on failure (FileNotFoundError when the
 *         generation was replaced meanwhile).
 */

static int coll_index(struct vector_collection *c, const struct coll_state *st, bool writable)
{
	char *dir;

	if (c->index && c->index->generation == st->generation &&
	    (c->index->writable || !writable))
		return ix_map(c->index);

	ix_close(c->index);
	c->index = NULL;
	dir = ix_dir(c->dir, st->generation);
	c->index = ix_open(dir, st->generation, writable);
	if (!c->index && writable && sp_err_is(&FileNotFoundError) && st->next_slot == 0) {
		sp_err_clear();
		if (ix_create(dir, (uint32_t)st->dimension, c->space) < 0)
			return -1;

		c->index = ix_open(dir, st->generation, writable);
	}

	if (!c->index)
		return -1;

	if (c->index->dim != (uint32_t)st->dimension) {
		ix_close(c->index);
		c->index = NULL;

		return SP_RAISE_INT(&InternalError, "damaged index in %s: dimension mismatch", dir);
	}

	return 0;
}

/**
 * @brief Begins a read transaction, the snapshot every read works in.
 *
 * @param c   Collection; its lock is held and its database open.
 * @param st  Receives the state of the snapshot.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_begin_read(struct vector_collection *c, struct coll_state *st)
{
	if (db_exec(c->db, "BEGIN") < 0)
		return -1;

	if (coll_state(c, st) < 0) {
		sqlite3_exec(c->db, "ROLLBACK", NULL, NULL, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Ends a read transaction.
 *
 * @param c  Collection.
 */

static void coll_end_read(struct vector_collection *c)
{
	sqlite3_exec(c->db, "COMMIT", NULL, NULL, NULL);
}

/**
 * @brief Begins a read transaction whose index generation is mapped.
 *
 * A generation can be replaced between the start of the snapshot and the
 * opening of its files: the snapshot is then taken again.
 *
 * @param c   Collection; its lock is held and its database open.
 * @param st  Receives the state of the snapshot.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_begin_read_index(struct vector_collection *c, struct coll_state *st)
{
	int attempt;

	for (attempt = 0;; attempt++) {
		if (coll_begin_read(c, st) < 0)
			return -1;

		if (st->dimension == 0 || coll_index(c, st, false) == 0)
			return 0;

		coll_end_read(c);
		if (!sp_err_is(&FileNotFoundError) || attempt >= 5)
			return -1;

		sp_err_clear();
	}
}

/**
 * @brief Initialises the record and the vector of a new node.
 *
 * @param ix  Index, writable, with room for the slot.
 * @param s   Slot.
 * @param v   Its vector.
 */

static void ix_init_node(struct vindex *ix, uint64_t s, const float *v)
{
	struct hnsw_header *h = ix_hdr(ix);
	struct hnsw_node *node = ix_node(ix, s);
	uint64_t bytes;

	if (v != ix_vec(ix, s))
		memcpy(ix_vec(ix, s), v, ix->dim * sizeof(float));

	memset(node, 0, ix->record_size);
	node->level = (uint8_t)level_of(s, ix->m);
	node->norm = vnorm(ix_vec(ix, s), ix->dim);
	if (node->level) {
		bytes = (uint64_t)node->level * (4 + 4 * ix->m);
		node->upper = h->upper_size;
		memset(ix->maps[FILE_UPPER] + h->upper_size, 0, bytes);
		h->upper_size += bytes;
	}
}

/**
 * @brief Gives the bytes of upper.bin a range of new nodes needs.
 *
 * @param ix     Index.
 * @param first  First slot.
 * @param end    Slot after the last one.
 * @return The bytes.
 */

static uint64_t ix_upper_need(const struct vindex *ix, uint64_t first, uint64_t end)
{
	uint64_t s, total = 0;

	for (s = first; s < end; s++)
		total += (uint64_t)level_of(s, ix->m) * (4 + 4 * ix->m);

	return total;
}

/**
 * @brief Brings the graph back to a consistent state after an interrupted writer.
 *
 * Links naming slots not linked at the last sync are dropped, those nodes
 * are flagged, and the records of items from clean_slots on are linked
 * again.
 *
 * @param c  Collection, in a write transaction, its index mapped writable.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_recover(struct vector_collection *c)
{
	struct vindex *ix = c->index;
	struct hnsw_header *h = ix_hdr(ix);
	uint64_t clean = h->clean_slots, slots = h->slots, s, best = NO_ENTRY;
	uint32_t level, best_level = 0, n, i, kept, *links;
	uint32_t tmp[2 * VECTOR_STORE_HNSW_M];
	sqlite3_stmt *q;
	struct sp_vec relink = { 0 };

	if (clean > slots)
		clean = slots;

	for (s = 0; s < slots; s++) {
		struct hnsw_node *node = ix_node(ix, s);

		if (!node)
			break;

		if (s >= clean) {
			node->flags |= NODE_DELETED;
			for (level = 0; level <= node->level; level++)
				if (ix_links(ix, node, level, &n))
					ix_set_links(ix, node, level, tmp, 0);

			continue;
		}

		for (level = 0; level <= node->level; level++) {
			links = ix_links(ix, node, level, &n);
			for (i = 0, kept = 0; links && i < n; i++)
				if (links[i] < clean)
					tmp[kept++] = links[i];

			if (links && kept != n)
				ix_set_links(ix, node, level, tmp, kept);
		}

		if (best == NO_ENTRY || node->level > best_level) {
			best = s;
			best_level = node->level;
		}
	}

	if (h->entry == NO_ENTRY || h->entry >= clean) {
		h->entry = best;
		h->max_level = best == NO_ENTRY ? 0 : best_level;
	}

	q = db_prepare(c->db, "SELECT slot FROM items WHERE slot >= ? ORDER BY slot");
	if (!q)
		return -1;

	sqlite3_bind_int64(q, 1, (int64_t)clean);
	while (sqlite3_step(q) == SQLITE_ROW) {
		uint64_t *slot = static_cast<uint64_t*>(sp_alloc_atomic(sizeof(*slot)));

		*slot = (uint64_t)sqlite3_column_int64(q, 0);
		sp_vec_push(&relink, slot);
	}
	sqlite3_finalize(q);

	if (ix_grow(ix, slots, ix_upper_need(ix, 0, 0) + (uint64_t)relink.len * MAX_LEVEL *
							    (4 + 4 * ix->m)) < 0)
		return -1;

	for (i = 0; i < relink.len; i++) {
		uint64_t slot = *(uint64_t *)relink.items[i];

		if (slot >= slots || !ix_node(ix, slot))
			return SP_RAISE_INT(&InternalError, "damaged index in %s: record beyond the graph",
					    ix->dir);

		ix_init_node(ix, slot, ix_vec(ix, slot));
		ix_link(ix, (uint32_t)slot);
	}

	if (ix_sync(ix) < 0)
		return -1;

	h = ix_hdr(ix);
	h->clean_slots = h->slots;
	h->dirty = 0;
	ix_sync_header(ix);

	return 0;
}

/**
 * @brief Builds the next generation of the index from the live records.
 *
 * Runs inside the write transaction, which also switches the generation:
 * readers keep the old one until their snapshot ends.
 *
 * @param c    Collection, in a write transaction.
 * @param st   State of the transaction; updated.
 * @param old  Receives the generation replaced, to remove once committed;
 *             NULL when there was none mapped.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_rebuild(struct vector_collection *c, struct coll_state *st, struct vindex **old)
{
	struct vindex *src = c->index, *nix;
	int64_t gen = st->generation + 1;
	char *dir = ix_dir(c->dir, gen);
	sqlite3_stmt *q;
	int64_t *seqs = NULL, *slots = NULL;
	size_t n = 0, cap = 0, i;
	struct hnsw_header *h;

	*old = NULL;
	if (!src)
		return SP_RAISE_INT(&InternalError, "damaged index in %s: no vectors to rebuild from",
				    c->dir);

	q = db_prepare(c->db, "SELECT seq, slot FROM items ORDER BY seq");
	if (!q)
		return -1;

	while (sqlite3_step(q) == SQLITE_ROW) {
		if (n == cap) {
			cap = cap ? cap * 2 : 1024;
			seqs = static_cast<int64_t*>(sp_realloc(seqs, cap * sizeof(*seqs)));
			slots = static_cast<int64_t*>(sp_realloc(slots, cap * sizeof(*slots)));
		}

		seqs[n] = sqlite3_column_int64(q, 0);
		slots[n++] = sqlite3_column_int64(q, 1);
	}
	sqlite3_finalize(q);

	if (ix_create(dir, src->dim, c->space) < 0)
		return -1;

	nix = ix_open(dir, gen, true);
	if (!nix)
		return -1;

	if (ix_grow(nix, n, ix_upper_need(nix, 0, n)) < 0)
		goto fail;

	for (i = 0; i < n; i++) {
		if (slots[i] < 0 || !ix_node(src, (uint64_t)slots[i])) {
			sp_raise(&InternalError, "damaged index in %s: vector %lld missing", src->dir,
				 (long long)slots[i]);
			goto fail;
		}

		ix_init_node(nix, i, ix_vec(src, (uint64_t)slots[i]));
	}

	h = ix_hdr(nix);
	h->dirty = 1;
	h->slots = n;
	for (i = 0; i < n; i++)
		ix_link(nix, (uint32_t)i);

	if (ix_sync(nix) < 0)
		goto fail;

	h = ix_hdr(nix);
	h->clean_slots = n;
	h->dirty = 0;
	ix_sync_header(nix);
	sync_dir(c->dir);

	if (db_exec(c->db, "UPDATE items SET slot = -1 - slot") < 0)
		goto fail;

	q = db_prepare(c->db, "UPDATE items SET slot = ? WHERE seq = ?");
	if (!q)
		goto fail;

	for (i = 0; i < n; i++) {
		sqlite3_reset(q);
		sqlite3_bind_int64(q, 1, (int64_t)i);
		sqlite3_bind_int64(q, 2, seqs[i]);
		if (sqlite3_step(q) != SQLITE_DONE) {
			raise_sqlite(c->db, "renumbering the records");
			sqlite3_finalize(q);
			goto fail;
		}
	}
	sqlite3_finalize(q);

	st->generation = gen;
	st->next_slot = (int64_t)n;
	if (coll_state_save(c, st) < 0)
		goto fail;

	*old = src;
	c->index = nix;

	return 0;

fail:
	ix_close(nix);
	rmtree(dir);

	return -1;
}

/**
 * @brief Removes a replaced generation once the switch is committed.
 *
 * @param old  Generation replaced; NULL is accepted.
 */

static void drop_generation(struct vindex *old)
{
	if (!old)
		return;

	ix_close(old);
	rmtree(old->dir);
}

/**
 * @brief Begins a write transaction: the collection's writer lock.
 *
 * @param c   Collection; its lock is held and its database open.
 * @param st  Receives the state.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_begin_write(struct vector_collection *c, struct coll_state *st)
{
	if (db_exec(c->db, "BEGIN IMMEDIATE") < 0)
		return -1;

	if (coll_state(c, st) < 0) {
		sqlite3_exec(c->db, "ROLLBACK", NULL, NULL, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Maps the index for writing and repairs what an interrupted writer left.
 *
 * @param c     Collection, in a write transaction, with a dimension.
 * @param st    State of the transaction; updated by a rebuild.
 * @param old   Receives a generation replaced by a rebuild, or NULL.
 * @param free  Receives the first slot never given out.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_writer_index(struct vector_collection *c, struct coll_state *st,
			     struct vindex **old, uint64_t *free)
{
	struct hnsw_header *h;
	uint64_t s;

	*old = NULL;
	if (coll_index(c, st, true) < 0) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();
			sp_raise(&InternalError, "damaged index in %s: generation %lld missing", c->dir,
				 (long long)st->generation);
		}

		return -1;
	}

	h = ix_hdr(c->index);
	if (h->dirty && coll_recover(c) < 0)
		return -1;

	h = ix_hdr(c->index);
	if (h->slots < (uint64_t)st->next_slot) {
		if (coll_rebuild(c, st, old) < 0)
			return -1;

		h = ix_hdr(c->index);
	}

	for (s = (uint64_t)st->next_slot; s < h->slots; s++) {
		struct hnsw_node *node = ix_node(c->index, s);

		if (node)
			node->flags |= NODE_DELETED;
	}

	*free = h->slots;

	return 0;
}

/**
 * @brief Appends vectors at consecutive slots and links their nodes.
 *
 * The vectors are synced before the graph is touched, and the graph is
 * marked dirty until its links are synced.
 *
 * @param ix     Index, writable.
 * @param first  First slot.
 * @param vecs   Source vector of each new slot.
 * @param n      Number of slots.
 * @return 0; -1 with a pending error on failure.
 */

static int ix_append(struct vindex *ix, uint64_t first, const float **vecs, size_t n)
{
	struct hnsw_header *h;
	size_t i;

	if (!n)
		return 0;

	if (ix_grow(ix, first + n, ix_upper_need(ix, first, first + n)) < 0)
		return -1;

	for (i = 0; i < n; i++)
		ix_init_node(ix, first + i, vecs[i]);

	if (msync(ix->maps[FILE_VECTORS], ix->lens[FILE_VECTORS], MS_SYNC) < 0) {
		sp_raise_errno(errno, ix->dir);

		return -1;
	}

	h = ix_hdr(ix);
	h->dirty = 1;
	ix_sync_header(ix);
	h->slots = first + n;
	for (i = 0; i < n; i++)
		ix_link(ix, (uint32_t)(first + i));

	if (ix_sync(ix) < 0)
		return -1;

	h = ix_hdr(ix);
	h->clean_slots = h->slots;
	h->dirty = 0;
	ix_sync_header(ix);

	return 0;
}

/**
 * @brief Flags the nodes of records that no longer exist.
 *
 * Done once their deletion is committed: a flag set before would hide a live
 * record if the transaction rolled back.
 *
 * @param c      Collection, its index mapped writable.
 * @param slots  Slots (int64_t *).
 */

static void coll_flag(struct vector_collection *c, const struct sp_vec *slots)
{
	size_t i;

	for (i = 0; c->index && c->index->writable && i < slots->len; i++) {
		struct hnsw_node *node = ix_node(c->index, (uint64_t)*(int64_t *)slots->items[i]);

		if (node)
			node->flags |= NODE_DELETED;
	}
}

/**
 * @brief Rebuilds the index when more than a quarter of its nodes are flagged.
 *
 * @param c  Collection; its lock is held.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_maybe_rebuild(struct vector_collection *c)
{
	struct coll_state st;
	struct vindex *old = NULL, *old2 = NULL;
	struct hnsw_header *h;
	uint64_t free;

	if (!c->index)
		return 0;

	h = ix_hdr(c->index);
	if (h->slots == 0)
		return 0;

	if (coll_begin_write(c, &st) < 0)
		return -1;

	if (st.dimension == 0 || coll_writer_index(c, &st, &old, &free) < 0)
		goto done;

	h = ix_hdr(c->index);
	if ((h->slots - (uint64_t)st.count) * 4 > h->slots && coll_rebuild(c, &st, &old2) < 0)
		goto done;

done:
	if (sp_err() || db_exec(c->db, "COMMIT") < 0) {
		sqlite3_exec(c->db, "ROLLBACK", NULL, NULL, NULL);
		if (old2) {
			drop_generation(c->index);
			c->index = old2;
		}

		if (old) {
			drop_generation(c->index);
			c->index = old;
		}

		return -1;
	}

	drop_generation(old);
	drop_generation(old2);

	return 0;
}

/**
 * @brief Embeds texts with the function of a collection's store.
 *
 * @param c      Collection.
 * @param texts  Texts.
 * @param dim    Receives the components per vector.
 * @return texts->len * *dim values; NULL with a pending error on failure.
 */

static float *coll_embed(struct vector_collection *c, const struct sp_strv *texts, size_t *dim)
{
	vector_store_embed_fn fn = c->store->embed ? c->store->embed
						   : vector_store_default_embedding_function;
	float *v;

	*dim = 0;
	v = fn(c->store->embed ? c->store->embed_ctx : NULL, texts, dim);
	if (!v && !sp_err())
		sp_raise(&InternalError, "the embedding function returned no vectors");

	if (v && texts->len && *dim == 0)
		return static_cast<float*>(sp_raise(&InternalError, "the embedding function returned empty vectors"));

	return v;
}

/**
 * @brief Checks the arguments of an add or an upsert.
 *
 * @param ids         Ids.
 * @param documents   Documents or NULL.
 * @param metadatas   Metadata list or NULL.
 * @param embeddings  Embeddings or NULL.
 * @param dim         Their dimension.
 * @param op          "add" or "upsert".
 * @return 0; -1 with a pending ValueError when they are refused.
 */

static int check_records(const struct sp_strv *ids, const struct sp_strv *documents,
			 const sp_val *metadatas, const float *embeddings, size_t dim,
			 const char *op)
{
	size_t n = ids ? ids->len : 0, i;
	struct sp_set *seen = sp_set_new(), *dupset = sp_set_new();
	struct sp_strv *dups = sp_strv_new();

	if (embeddings && dim == 0)
		return SP_RAISE_INT(&ValueError,
				    "Expected Embeddings to be non-empty list or numpy array, got [] in "
				    "%s.",
				    op);

	if (n == 0)
		return SP_RAISE_INT(&ValueError, "Expected IDs to be a non-empty list, got 0 IDs in %s.",
				    op);

	for (i = 0; i < n; i++) {
		const char *id = ids->items[i] ? ids->items[i] : "";

		if (!sp_set_add(seen, id) && sp_set_add(dupset, id))
			sp_strv_push(dups, id);
	}

	if (dups->len)
		return SP_RAISE_INT(&ValueError, "Expected IDs to be unique, found duplicates of: %s in %s.",
				    sp_join(", ", dups), op);

	if ((documents && documents->len != n) ||
	    (metadatas && (!spv_is_list(metadatas) || spv_len(metadatas) != n))) {
		struct sp_buf *b = sp_buf_new();

		sp_buf_addf(b, "Unequal lengths for fields: ids: %zu", n);
		if (embeddings)
			sp_buf_addf(b, ", embeddings: %zu", n);

		if (metadatas)
			sp_buf_addf(b, ", metadatas: %zu", spv_len(metadatas));

		if (documents)
			sp_buf_addf(b, ", documents: %zu", documents->len);

		return SP_RAISE_INT(&ValueError, "%s in %s.", sp_buf_str(b), op);
	}

	for (i = 0; metadatas && i < n; i++)
		if (check_record_metadata(spv_at(metadatas, (int64_t)i), op) < 0)
			return -1;

	if (!embeddings && !documents)
		return SP_RAISE_INT(&ValueError, sp_streq(op, "add")
					? "Exactly one of documents, images, uris must be provided in add."
					: "Exactly one of documents, images must be provided in upsert.");

	for (i = 0; !embeddings && i < n; i++)
		if (!documents->items[i])
			return SP_RAISE_INT(&ValueError, "Expected document to be a str, got None in %s.",
					    op);

	return 0;
}

/**
 * @brief Gives the metadata of a new record: the given dict without its None values.
 *
 * @param md  Dict or None.
 * @return JSON text; NULL when nothing is left.
 */

static char *metadata_new(const sp_val *md)
{
	sp_val *out = spv_dict(), *v;
	const char *k;

	SPV_DICT_FOREACH(md, k, v) {
		if (v)
			spv_set(out, k, v);
	}

	return spv_len(out) ? sp_json_dumps_ex(out, SP_JSON_UNICODE, -1) : NULL;
}

/**
 * @brief Merges given metadata over a stored record's.
 *
 * @param stored  Stored JSON text, or NULL.
 * @param md      Given dict, or None to keep the stored one.
 * @return JSON text; NULL when nothing is left. A None value removes its key.
 */

static char *metadata_merge(const char *stored, const sp_val *md)
{
	sp_val *out = stored ? sp_json_loads(stored) : NULL, *v;
	const char *k;

	if (!md)
		return stored ? sp_strdup(stored) : NULL;

	if (sp_err() || !spv_is_dict(out)) {
		sp_err_clear();
		out = spv_dict();
	}

	SPV_DICT_FOREACH(md, k, v) {
		if (v)
			spv_set(out, k, v);
		else
			spv_del(out, k);
	}

	return spv_len(out) ? sp_json_dumps_ex(out, SP_JSON_UNICODE, -1) : NULL;
}

/**
 * @brief Binds a text parameter, NULL as SQL NULL.
 *
 * @param st   Statement.
 * @param idx  Parameter position.
 * @param s    Text or NULL.
 */

static void bind_text_or_null(sqlite3_stmt *st, int idx, const char *s)
{
	if (s)
		sqlite3_bind_text(st, idx, s, -1, SQLITE_TRANSIENT);
	else
		sqlite3_bind_null(st, idx);
}

/**
 * @brief Adds records, or adds and updates them.
 *
 * @param c           Collection.
 * @param ids         Ids.
 * @param documents   Documents or NULL.
 * @param metadatas   Metadata list or NULL.
 * @param embeddings  Embeddings or NULL.
 * @param dim         Their dimension.
 * @param upsert      Whether existing records are updated rather than kept.
 * @return 0; -1 with a pending error on failure.
 */

static int coll_write(struct vector_collection *c, const struct sp_strv *ids,
		      const struct sp_strv *documents, const sp_val *metadatas,
		      const float *embeddings, size_t dim, bool upsert)
{
	const char *op = upsert ? "upsert" : "add";
	struct coll_state st;
	struct vindex *old = NULL;
	uint64_t first = 0;
	sqlite3_stmt *find = NULL, *ins = NULL, *upd = NULL;
	const float **vecs;
	size_t n = ids ? ids->len : 0, nvec = 0, i;
	struct sp_vec *flag = sp_vec_new();
	int rc;

	if (check_records(ids, documents, metadatas, embeddings, dim, op) < 0 ||
	    store_check_writable(c->store) < 0)
		return -1;

	if (!embeddings) {
		embeddings = coll_embed(c, documents, &dim);
		if (!embeddings)
			return -1;
	}

	vecs = static_cast<const float**>(sp_alloc(n * sizeof(*vecs)));
	pthread_mutex_lock(&c->lock);
	if (coll_alive(c) < 0 || coll_begin_write(c, &st) < 0) {
		pthread_mutex_unlock(&c->lock);

		return -1;
	}

	if (st.dimension == 0) {
		st.dimension = (int64_t)dim;
	} else if ((size_t)st.dimension != dim) {
		sp_raise(&InvalidArgumentError, "Collection expecting embedding with dimension of %lld, "
			 "got %zu", (long long)st.dimension, dim);
		goto fail;
	}

	if (coll_writer_index(c, &st, &old, &first) < 0)
		goto fail;

	find = db_prepare(c->db, "SELECT seq, slot, document, metadata FROM items WHERE id = ?");
	ins = db_prepare(c->db, "INSERT INTO items(id, slot, document, metadata) VALUES (?, ?, ?, ?)");
	upd = db_prepare(c->db, "UPDATE items SET slot = ?, document = ?, metadata = ? WHERE seq = ?");
	if (!find || !ins || !upd)
		goto fail;

	for (i = 0; i < n; i++) {
		const sp_val *md = metadatas ? spv_at(metadatas, (int64_t)i) : NULL;
		const char *doc = documents ? documents->items[i] : NULL;
		uint64_t slot = first + nvec;

		sqlite3_reset(find);
		sqlite3_bind_text(find, 1, ids->items[i] ? ids->items[i] : "", -1, SQLITE_TRANSIENT);
		rc = sqlite3_step(find);
		if (rc == SQLITE_ROW) {
			int64_t *old_slot;
			char *stored_doc, *stored_md;

			if (!upsert)
				continue;

			old_slot = static_cast<int64_t*>(sp_alloc_atomic(sizeof(*old_slot)));
			*old_slot = sqlite3_column_int64(find, 1);
			sp_vec_push(flag, old_slot);
			stored_doc = col_text(find, 2);
			stored_md = col_text(find, 3);
			sqlite3_reset(upd);
			sqlite3_bind_int64(upd, 1, (int64_t)slot);
			bind_text_or_null(upd, 2, doc ? doc : stored_doc);
			bind_text_or_null(upd, 3, metadata_merge(stored_md, md));
			sqlite3_bind_int64(upd, 4, sqlite3_column_int64(find, 0));
			rc = sqlite3_step(upd);
		} else if (rc == SQLITE_DONE) {
			sqlite3_reset(ins);
			sqlite3_bind_text(ins, 1, ids->items[i] ? ids->items[i] : "", -1,
					  SQLITE_TRANSIENT);
			sqlite3_bind_int64(ins, 2, (int64_t)slot);
			bind_text_or_null(ins, 3, doc);
			bind_text_or_null(ins, 4, metadata_new(md));
			rc = sqlite3_step(ins);
			st.count++;
		}

		if (rc != SQLITE_DONE) {
			raise_sqlite(c->db, op);
			goto fail;
		}

		vecs[nvec++] = embeddings + i * dim;
	}

	if (ix_append(c->index, first, vecs, nvec) < 0)
		goto fail;

	st.next_slot = (int64_t)(first + nvec);
	if (coll_state_save(c, &st) < 0 || db_exec(c->db, "COMMIT") < 0)
		goto fail;

	sqlite3_finalize(find);
	sqlite3_finalize(ins);
	sqlite3_finalize(upd);
	drop_generation(old);
	coll_flag(c, flag);
	rc = flag->len ? coll_maybe_rebuild(c) : 0;
	pthread_mutex_unlock(&c->lock);

	return rc;

fail:
	sqlite3_finalize(find);
	sqlite3_finalize(ins);
	sqlite3_finalize(upd);
	sqlite3_exec(c->db, "ROLLBACK", NULL, NULL, NULL);
	if (old) {
		drop_generation(c->index);
		c->index = old;
	}

	pthread_mutex_unlock(&c->lock);

	return -1;
}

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
			  const float *embeddings, size_t dim)
{
	return coll_write(self, ids, documents, metadatas, embeddings, dim, false);
}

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
			     const float *embeddings, size_t dim)
{
	return coll_write(self, ids, documents, metadatas, embeddings, dim, true);
}

/**
 * @brief Counts the records of a collection.
 *
 * @param self  Collection.
 * @return The count; -1 with a pending error on failure.
 * @exception NotFoundError when the collection was deleted.
 */

int64_t vector_collection_count(struct vector_collection *self)
{
	struct coll_state st;

	pthread_mutex_lock(&self->lock);
	if (coll_alive(self) < 0 || coll_begin_read(self, &st) < 0) {
		pthread_mutex_unlock(&self->lock);

		return -1;
	}

	coll_end_read(self);
	pthread_mutex_unlock(&self->lock);

	return st.count;
}

/**
 * @brief Lists the names of the fields a selection includes.
 *
 * @param include  enum vector_store_include bits, resolved.
 * @return The names, in the order results list them.
 */

static sp_val *included_names(unsigned include)
{
	sp_val *out = spv_list();

	if (include & VECTOR_STORE_INCLUDE_METADATAS)
		spv_append(out, spv_str("metadatas"));

	if (include & VECTOR_STORE_INCLUDE_DOCUMENTS)
		spv_append(out, spv_str("documents"));

	if (include & VECTOR_STORE_INCLUDE_EMBEDDINGS)
		spv_append(out, spv_str("embeddings"));

	if (include & VECTOR_STORE_INCLUDE_DISTANCES)
		spv_append(out, spv_str("distances"));

	return out;
}

/**
 * @brief Resolves a selection against its defaults.
 *
 * @param include  enum vector_store_include bits as given.
 * @param dflt     Bits of the default selection.
 * @return The bits of the fields to return.
 */

static unsigned include_resolve(unsigned include, unsigned dflt)
{
	if (include == VECTOR_STORE_INCLUDE_DEFAULT)
		return dflt;

	return include & ~(unsigned)VECTOR_STORE_INCLUDE_NOTHING;
}

/**
 * @brief Runs a SELECT over the items with a WHERE clause and its parameters.
 *
 * @param c       Collection.
 * @param select  Columns and table, before WHERE.
 * @param where   Condition.
 * @param tail    What follows the condition ("" for nothing).
 * @param params  Parameters of the condition.
 * @return The prepared statement, parameters bound; NULL with a pending error.
 */

static sqlite3_stmt *coll_select(struct vector_collection *c, const char *select,
				 const char *where, const char *tail, const sp_val *params)
{
	sqlite3_stmt *st = db_prepare(c->db, sp_cat(select, " WHERE ", where, " ", tail, NULL));

	if (st)
		bind_all(st, params);

	return st;
}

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
			      const struct vector_store_get_opts *opts)
{
	struct vector_store_get_opts none = { 0 };
	unsigned include;
	sp_val *params = spv_list(), *ids, *docs, *metas, *result;
	struct vector_store_vectors *vectors = NULL;
	struct coll_state st;
	sqlite3_stmt *q;
	char *where, *tail;
	float *data = NULL;
	size_t n = 0, cap = 0;
	int rc;

	if (!opts)
		opts = &none;

	include = include_resolve(opts->include, VECTOR_STORE_INCLUDE_DOCUMENTS |
							 VECTOR_STORE_INCLUDE_METADATAS);
	if (include & VECTOR_STORE_INCLUDE_DISTANCES)
		return static_cast<sp_val*>(sp_raise(&ValueError,
				"Include item cannot be one of distances, got distances in get."));

	if (opts->ids && opts->ids->len == 0)
		return static_cast<sp_val*>(sp_raise(&ValueError, "Expected IDs to be a non-empty list, got 0 IDs in get."));

	where = compile_selection(opts->ids, opts->where, opts->where_document, "get", params);
	if (!where)
		return NULL;

	tail = sp_fmt("ORDER BY seq LIMIT %lld OFFSET %lld",
		      (long long)(opts->limit > 0 ? opts->limit : -1),
		      (long long)(opts->offset > 0 ? opts->offset : 0));
	pthread_mutex_lock(&self->lock);
	if (coll_alive(self) < 0) {
		pthread_mutex_unlock(&self->lock);

		return NULL;
	}

	rc = (include & VECTOR_STORE_INCLUDE_EMBEDDINGS) ? coll_begin_read_index(self, &st)
							 : coll_begin_read(self, &st);
	if (rc < 0) {
		pthread_mutex_unlock(&self->lock);

		return NULL;
	}

	q = coll_select(self, "SELECT id, document, metadata, slot FROM items", where, tail, params);
	if (!q) {
		coll_end_read(self);
		pthread_mutex_unlock(&self->lock);

		return NULL;
	}

	ids = spv_list();
	docs = spv_list();
	metas = spv_list();
	while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
		spv_append(ids, spv_str(col_text(q, 0)));
		if (include & VECTOR_STORE_INCLUDE_DOCUMENTS)
			spv_append(docs, spv_str(col_text(q, 1)));

		if (include & VECTOR_STORE_INCLUDE_METADATAS)
			spv_append(metas, col_json(q, 2));

		if (include & VECTOR_STORE_INCLUDE_EMBEDDINGS) {
			uint64_t slot = (uint64_t)sqlite3_column_int64(q, 3);
			size_t dim = (size_t)st.dimension;

			if (n == cap) {
				cap = cap ? cap * 2 : 64;
				data = static_cast<float*>(sp_realloc(data, cap * dim * sizeof(float) + 1));
			}

			if (self->index && ix_node(self->index, slot))
				memcpy(data + n * dim, ix_vec(self->index, slot), dim * sizeof(float));
			else
				memset(data + n * dim, 0, dim * sizeof(float));

			n++;
		}
	}

	sqlite3_finalize(q);
	if (rc != SQLITE_DONE)
		raise_sqlite(self->db, "get");

	coll_end_read(self);
	pthread_mutex_unlock(&self->lock);
	if (sp_err())
		return NULL;

	if (include & VECTOR_STORE_INCLUDE_EMBEDDINGS) {
		vectors = SP_NEW(struct vector_store_vectors);
		vectors->data = data;
		vectors->count = n;
		vectors->dim = n ? (size_t)st.dimension : 0;
	}

	result = spv_dict();
	spv_set(result, "ids", ids);
	spv_set(result, "embeddings", vectors ? spv_ptr(vectors, VECTOR_STORE_VECTORS_TAG) : NULL);
	spv_set(result, "documents", (include & VECTOR_STORE_INCLUDE_DOCUMENTS) ? docs : NULL);
	spv_set(result, "uris", NULL);
	spv_set(result, "included", included_names(include));
	spv_set(result, "data", NULL);
	spv_set(result, "metadatas", (include & VECTOR_STORE_INCLUDE_METADATAS) ? metas : NULL);

	return result;
}

/**
 * @brief Collects the slots a filter keeps, as a list and a bitmap.
 *
 * @param c       Collection, in a read transaction.
 * @param where   Condition.
 * @param params  Its parameters.
 * @param limit   Slots at or beyond this are left out.
 * @param acc     Receives the bitmap.
 * @param n       Receives the number of slots.
 * @return The slots; NULL with a pending error on failure.
 */

static uint32_t *coll_allowed(struct vector_collection *c, const char *where, const sp_val *params,
			      uint64_t limit, struct accept *acc, size_t *n)
{
	sqlite3_stmt *q = coll_select(c, "SELECT slot FROM items", where, "", params);
	uint32_t *slots = NULL;
	size_t cap = 0;
	uint8_t *bits;
	int rc;

	*n = 0;
	if (!q)
		return NULL;

	acc->allowed_len = (size_t)(limit / 8 + 1);
	bits = static_cast<uint8_t*>(sp_alloc_atomic(acc->allowed_len));
	memset(bits, 0, acc->allowed_len);
	while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
		int64_t s = sqlite3_column_int64(q, 0);

		if (s < 0 || (uint64_t)s >= limit)
			continue;

		if (*n == cap) {
			cap = cap ? cap * 2 : 256;
			slots = static_cast<uint32_t*>(sp_realloc(slots, cap * sizeof(*slots)));
		}

		slots[(*n)++] = (uint32_t)s;
		bits[s / 8] |= (uint8_t)(1u << (s % 8));
	}

	sqlite3_finalize(q);
	if (rc != SQLITE_DONE)
		return static_cast<uint32_t*>(raise_sqlite(c->db, "query"));

	acc->allowed = bits;

	return static_cast<uint32_t*>(slots ? slots : sp_alloc_atomic(sizeof(uint32_t)));
}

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
				const struct vector_store_query_opts *opts)
{
	unsigned include;
	const float *queries;
	size_t nq, dim, i, j;
	int64_t k;
	sp_val *params = spv_list(), *all_ids, *all_docs, *all_metas, *all_dists, *result;
	struct coll_state st;
	char *where;
	bool filtered;
	struct accept acc = { 0 };
	uint32_t *slots = NULL;
	size_t nslots = 0;
	sqlite3_stmt *res = NULL;

	include = include_resolve(opts->include, VECTOR_STORE_INCLUDE_DOCUMENTS |
							 VECTOR_STORE_INCLUDE_METADATAS |
							 VECTOR_STORE_INCLUDE_DISTANCES);
	if (include & VECTOR_STORE_INCLUDE_EMBEDDINGS)
		return static_cast<sp_val*>(sp_raise(&ValueError,
				"Include item cannot be one of embeddings, got embeddings in query."));

	if (opts->n_results < 0)
		return static_cast<sp_val*>(sp_raise(&TypeError,
				"Number of requested results %lld, cannot be negative, or zero. in "
				"query.",
				(long long)opts->n_results));

	k = opts->n_results ? opts->n_results : VECTOR_STORE_DEFAULT_N_RESULTS;
	where = compile_selection(NULL, opts->where, opts->where_document, "query", params);
	if (!where)
		return NULL;

	filtered = opts->where || opts->where_document;
	queries = opts->query_embeddings;
	nq = opts->n_queries;
	dim = opts->dim;
	if (!queries) {
		if (!opts->query_texts)
			return static_cast<sp_val*>(sp_raise(&ValueError,
					"You must provide either embeddings or documents in query."));

		nq = opts->query_texts->len;
		queries = coll_embed(self, opts->query_texts, &dim);
		if (!queries)
			return NULL;
	}

	all_ids = spv_list();
	all_docs = spv_list();
	all_metas = spv_list();
	all_dists = spv_list();
	pthread_mutex_lock(&self->lock);
	if (coll_alive(self) < 0 || coll_begin_read_index(self, &st) < 0) {
		pthread_mutex_unlock(&self->lock);

		return NULL;
	}

	if (st.dimension && nq && dim != (size_t)st.dimension) {
		sp_raise(&InvalidArgumentError, "Collection expecting embedding with dimension of %lld, "
			 "got %zu", (long long)st.dimension, dim);
		goto done;
	}

	acc.limit = (uint64_t)st.next_slot;
	acc.skip_deleted = true;
	if (st.dimension && st.count && filtered) {
		slots = coll_allowed(self, where, params, acc.limit, &acc, &nslots);
		if (!slots)
			goto done;
	} else if (st.dimension && st.count && acc.limit <= BRUTE_FORCE_LIMIT) {
		nslots = (size_t)acc.limit;
		slots = static_cast<uint32_t*>(sp_alloc_atomic((nslots + 1) * sizeof(*slots)));
		for (i = 0; i < nslots; i++)
			slots[i] = (uint32_t)i;
	}

	res = db_prepare(self->db, "SELECT id, document, metadata FROM items WHERE slot = ?");
	if (!res)
		goto done;

	for (i = 0; i < nq; i++) {
		sp_val *ids = spv_list(), *docs = spv_list(), *metas = spv_list(), *dists = spv_list();
		struct cand *found = NULL;
		size_t nfound = 0;

		if (st.dimension && st.count) {
			const float *q = queries + i * dim;
			float qn = vnorm(q, (uint32_t)dim);

			if (slots && nslots <= BRUTE_FORCE_LIMIT)
				nfound = ix_brute(self->index, q, qn, (size_t)k, slots, nslots, &acc,
						  &found);
			else
				nfound = ix_search(self->index, q, qn, (size_t)k, &acc, &found);
		}

		for (j = 0; j < nfound; j++) {
			sqlite3_reset(res);
			sqlite3_bind_int64(res, 1, found[j].s);
			if (sqlite3_step(res) != SQLITE_ROW)
				continue;

			spv_append(ids, spv_str(col_text(res, 0)));
			spv_append(docs, spv_str(col_text(res, 1)));
			spv_append(metas, col_json(res, 2));
			spv_append(dists, spv_float((double)found[j].d));
		}

		spv_append(all_ids, ids);
		spv_append(all_docs, docs);
		spv_append(all_metas, metas);
		spv_append(all_dists, dists);
	}

done:
	sqlite3_finalize(res);
	coll_end_read(self);
	pthread_mutex_unlock(&self->lock);
	if (sp_err())
		return NULL;

	result = spv_dict();
	spv_set(result, "ids", all_ids);
	spv_set(result, "embeddings", NULL);
	spv_set(result, "documents", (include & VECTOR_STORE_INCLUDE_DOCUMENTS) ? all_docs : NULL);
	spv_set(result, "uris", NULL);
	spv_set(result, "included", included_names(include));
	spv_set(result, "data", NULL);
	spv_set(result, "metadatas", (include & VECTOR_STORE_INCLUDE_METADATAS) ? all_metas : NULL);
	spv_set(result, "distances", (include & VECTOR_STORE_INCLUDE_DISTANCES) ? all_dists : NULL);

	return result;
}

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
			     const sp_val *where, const sp_val *where_document)
{
	sp_val *params = spv_list();
	struct sp_vec *flag = sp_vec_new();
	struct coll_state st;
	struct vindex *old = NULL;
	sqlite3_stmt *q;
	char *cond;
	uint64_t free;
	int64_t deleted;
	int rc;

	if (!ids && !where && !where_document)
		return SP_RAISE_INT(&ValueError,
				    "At least one of ids, where, or where_document must be provided in "
				    "delete.");

	if (ids && ids->len == 0)
		return SP_RAISE_INT(&ValueError,
				    "Expected IDs to be a non-empty list, got 0 IDs in delete.");

	cond = compile_selection(ids, where, where_document, "delete", params);
	if (!cond || store_check_writable(self->store) < 0)
		return -1;

	pthread_mutex_lock(&self->lock);
	if (coll_alive(self) < 0 || coll_begin_write(self, &st) < 0) {
		pthread_mutex_unlock(&self->lock);

		return -1;
	}

	if (st.dimension && coll_writer_index(self, &st, &old, &free) < 0)
		goto fail;

	q = coll_select(self, "SELECT slot FROM items", cond, "", params);
	if (!q)
		goto fail;

	while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
		int64_t *slot = static_cast<int64_t*>(sp_alloc_atomic(sizeof(*slot)));

		*slot = sqlite3_column_int64(q, 0);
		sp_vec_push(flag, slot);
	}

	sqlite3_finalize(q);
	if (rc != SQLITE_DONE) {
		raise_sqlite(self->db, "delete");
		goto fail;
	}

	q = coll_select(self, "DELETE FROM items", cond, "", params);
	if (!q)
		goto fail;

	rc = sqlite3_step(q);
	sqlite3_finalize(q);
	if (rc != SQLITE_DONE) {
		raise_sqlite(self->db, "delete");
		goto fail;
	}

	deleted = sqlite3_changes(self->db);
	st.count -= deleted;
	if (st.dimension && st.next_slot < (int64_t)free)
		st.next_slot = (int64_t)free;

	if (coll_state_save(self, &st) < 0 || db_exec(self->db, "COMMIT") < 0)
		goto fail;

	drop_generation(old);
	coll_flag(self, flag);
	rc = flag->len ? coll_maybe_rebuild(self) : 0;
	pthread_mutex_unlock(&self->lock);

	return rc;

fail:
	sqlite3_exec(self->db, "ROLLBACK", NULL, NULL, NULL);
	if (old) {
		drop_generation(self->index);
		self->index = old;
	}

	pthread_mutex_unlock(&self->lock);

	return -1;
}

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
			     const sp_val *metadata)
{
	struct vector_store *store = self->store;
	enum vector_store_space space;
	sqlite3_stmt *st;
	char *md_text;
	int rc;

	if (name && check_name(name, "new_name") < 0)
		return -1;

	if (metadata) {
		if (check_collection_metadata(metadata, &space) < 0)
			return -1;

		if (spv_has(metadata, VECTOR_STORE_SPACE_KEY) && space != self->space)
			return SP_RAISE_INT(&ValueError,
					    "Changing the distance function of a collection once it is "
					    "created is not supported currently.");
	}

	if (store_check_writable(store) < 0)
		return -1;

	pthread_mutex_lock(&store->lock);
	if (db_exec(store->catalog, "BEGIN IMMEDIATE") < 0)
		goto fail_unlock;

	st = db_prepare(store->catalog, "SELECT name, metadata FROM collections WHERE uuid = ?");
	if (!st)
		goto fail;

	sqlite3_bind_text(st, 1, self->id, -1, SQLITE_TRANSIENT);
	rc = sqlite3_step(st);
	if (rc != SQLITE_ROW) {
		sqlite3_finalize(st);
		if (rc == SQLITE_DONE)
			sp_raise(&NotFoundError, "Collection [%s] does not exist", self->name);
		else
			raise_sqlite(store->catalog, "modify");
		goto fail;
	}

	md_text = col_text(st, 1);
	if (metadata) {
		sp_val *stored = md_text ? sp_json_loads(md_text) : NULL, *md = spv_copy(metadata);

		sp_err_clear();
		if (!spv_has(md, VECTOR_STORE_SPACE_KEY) && spv_has(stored, VECTOR_STORE_SPACE_KEY))
			spv_set(md, VECTOR_STORE_SPACE_KEY, spv_get(stored, VECTOR_STORE_SPACE_KEY));

		md_text = sp_json_dumps_ex(md, SP_JSON_UNICODE, -1);
	}
	if (!name)
		name = col_text(st, 0);

	sqlite3_finalize(st);
	st = db_prepare(store->catalog, "SELECT 1 FROM collections WHERE name = ? AND uuid != ?");
	if (!st)
		goto fail;

	sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_text(st, 2, self->id, -1, SQLITE_TRANSIENT);
	rc = sqlite3_step(st);
	sqlite3_finalize(st);
	if (rc == SQLITE_ROW) {
		sp_raise(&InternalError, "Collection [%s] already exists", name);
		goto fail;
	}

	st = db_prepare(store->catalog, "UPDATE collections SET name = ?, metadata = ? WHERE uuid = ?");
	if (!st)
		goto fail;

	sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
	bind_text_or_null(st, 2, md_text);
	sqlite3_bind_text(st, 3, self->id, -1, SQLITE_TRANSIENT);
	rc = sqlite3_step(st);
	sqlite3_finalize(st);
	if (rc != SQLITE_DONE) {
		raise_sqlite(store->catalog, "modify");
		goto fail;
	}

	if (db_exec(store->catalog, "COMMIT") < 0)
		goto fail;

	coll_handle(store, self->id, name, md_text);
	pthread_mutex_unlock(&store->lock);

	return 0;

fail:
	sqlite3_exec(store->catalog, "ROLLBACK", NULL, NULL, NULL);
fail_unlock:
	pthread_mutex_unlock(&store->lock);

	return -1;
}

/* ---------------------------------------------------------------------- */
/* Export                                                                 */
/* ---------------------------------------------------------------------- */

/**
 * @brief Records the identity of a file tree, to tell whether it changed.
 *
 * @param path  File or directory.
 * @param out   Receives one line per entry: path, inode, size, times.
 * @return 0; -1 with a pending RuntimeError for a symbolic link or a special file.
 */

static int stamp_tree(const char *path, struct sp_buf *out)
{
	struct stat st;
	DIR *d;
	struct dirent *e;
	struct sp_strv *names = sp_strv_new();
	size_t i;

	if (lstat(path, &st) < 0)
		return 0;

	if (S_ISLNK(st.st_mode))
		return SP_RAISE_INT(&RuntimeError, "unexpected symlink: %s", path);

	if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
		return SP_RAISE_INT(&RuntimeError, "unexpected segment entry: %s", path);

	sp_buf_addf(out, "%s %llu %lld %lld.%09ld %lld.%09ld\n", path, (unsigned long long)st.st_ino,
		    (long long)st.st_size, (long long)st.st_mtim.tv_sec, st.st_mtim.tv_nsec,
		    (long long)st.st_ctim.tv_sec, st.st_ctim.tv_nsec);
	if (!S_ISDIR(st.st_mode))
		return 0;

	d = opendir(path);
	while (d && (e = readdir(d)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
			sp_strv_push(names, sp_strdup(e->d_name));

	if (d)
		closedir(d);

	sp_strv_sort(names);
	for (i = 0; i < names->len; i++)
		if (stamp_tree(path_join(path, names->items[i]), out) < 0)
			return -1;

	return 0;
}

/**
 * @brief Copies one file.
 *
 * @param src  Source.
 * @param dst  Destination, created.
 * @return 0; -1 with a pending OSError on failure.
 */

static int copy_file(const char *src, const char *dst)
{
	char buf[1 << 16];
	int in = open(src, O_RDONLY | O_CLOEXEC), outfd;
	ssize_t n;

	if (in < 0) {
		sp_raise_errno(errno, src);

		return -1;
	}

	outfd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
	if (outfd < 0) {
		sp_raise_errno(errno, dst);
		close(in);

		return -1;
	}

	while ((n = read(in, buf, sizeof(buf))) > 0) {
		char *p = buf;

		while (n > 0) {
			ssize_t w = write(outfd, p, (size_t)n);

			if (w < 0) {
				sp_raise_errno(errno, dst);
				close(in);
				close(outfd);

				return -1;
			}

			p += w;
			n -= w;
		}
	}

	if (n < 0)
		sp_raise_errno(errno, src);

	fsync(outfd);
	close(in);
	close(outfd);

	return n < 0 ? -1 : 0;
}

/**
 * @brief Copies a directory tree, leaving the empty SQLite side files out.
 *
 * @param src  Source directory.
 * @param dst  Destination directory, created.
 * @return 0; -1 with a pending error on failure.
 */

static int copy_tree(const char *src, const char *dst)
{
	DIR *d = opendir(src);
	struct dirent *e;
	int rc = 0;

	if (!d) {
		sp_raise_errno(errno, src);

		return -1;
	}

	if (mkdir_p(dst) < 0) {
		closedir(d);

		return -1;
	}

	while (rc == 0 && (e = readdir(d))) {
		char *s, *t;
		struct stat st;

		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") ||
		    sp_endswith(e->d_name, "-wal") || sp_endswith(e->d_name, "-shm"))
			continue;

		s = path_join(src, e->d_name);
		t = path_join(dst, e->d_name);
		if (lstat(s, &st) < 0)
			continue;

		rc = S_ISDIR(st.st_mode) ? copy_tree(s, t) : copy_file(s, t);
	}

	closedir(d);
	sync_dir(dst);

	return rc;
}

/**
 * @brief Runs a quick integrity check on a database.
 *
 * @param path  Database file.
 * @return 0; -1 with a pending RuntimeError when the check fails.
 */

static int check_integrity(const char *path)
{
	sqlite3 *db = db_open(path, DB_IMMUTABLE, true);
	sqlite3_stmt *st;
	bool ok = false;

	if (!db)
		return -1;

	st = db_prepare(db, "PRAGMA quick_check");
	if (st && sqlite3_step(st) == SQLITE_ROW &&
	    sp_streq((const char *)sqlite3_column_text(st, 0), "ok"))
		ok = true;

	sqlite3_finalize(st);
	sqlite3_close(db);
	sp_err_clear();
	if (!ok)
		return SP_RAISE_INT(&RuntimeError, "staged SQLite integrity check failed");

	return 0;
}

/**
 * @brief Fails when a database has a write-ahead log with content.
 *
 * @param db_path  Database file.
 * @return 0; -1 with a pending RuntimeError when a writer is active.
 */

static int check_inactive(const char *db_path)
{
	const char *suffixes[2] = { "-wal", "-journal" };
	int i;

	for (i = 0; i < 2; i++) {
		char *side = sp_cat(db_path, suffixes[i], NULL);
		struct stat st;

		if (stat(side, &st) == 0 && st.st_size)
			return SP_RAISE_INT(&RuntimeError,
					    "%s is active; stop index writers and checkpoint first", side);
	}

	return 0;
}

/**
 * @brief Copies the chosen collections of a source store into a new one.
 *
 * @param src     Source store, read-only.
 * @param index   Its directory.
 * @param out     Destination directory, not existing yet.
 * @param names   Names of the collections to copy.
 * @param counts  Receives {name: number of records}.
 * @return 0; -1 with a pending error on failure.
 */

static int export_into(struct vector_store *src, const char *index, const char *out,
		       const struct sp_strv *names, sp_val *counts)
{
	struct sp_set *wanted = sp_set_from_strv(names);
	sp_val *rows = spv_list(), *row;
	struct sp_buf *before = sp_buf_new(), *after = sp_buf_new();
	struct vector_store *dst;
	sqlite3_stmt *st;
	char *cat = path_join(index, VECTOR_STORE_CATALOG_FILE);
	size_t i;

	st = db_prepare(src->catalog, "SELECT uuid, name, metadata FROM collections ORDER BY seq");
	if (!st)
		return -1;

	while (sqlite3_step(st) == SQLITE_ROW) {
		char *id = col_text(st, 0), *name = col_text(st, 1);

		if (!sp_set_has(wanted, name))
			continue;

		if (!is_uuid(id)) {
			sqlite3_finalize(st);

			return SP_RAISE_INT(&RuntimeError, "invalid collection id: %s", id);
		}

		spv_append(rows, spv_list_of(3, spv_str(id), spv_str(name), spv_str(col_text(st, 2))));
	}
	sqlite3_finalize(st);

	if (check_inactive(cat) < 0 || stamp_tree(cat, before) < 0)
		return -1;

	SPV_LIST_FOREACH(rows, row) {
		char *dir = path_join(index, spv_as_str(spv_at(row, 0)));

		if (check_inactive(path_join(dir, ITEMS_FILE)) < 0 || stamp_tree(dir, before) < 0)
			return -1;
	}

	if (mkdir_p(out) < 0)
		return -1;

	dst = store_open(out, false, DB_WRITE);
	if (!dst)
		return -1;

	for (i = 0; i < spv_len(rows); i++) {
		const char *id, *name;

		row = spv_at(rows, (int64_t)i);
		id = spv_as_str(spv_at(row, 0));
		name = spv_as_str(spv_at(row, 1));
		if (copy_tree(path_join(index, id), path_join(out, id)) < 0)
			goto fail;

		st = db_prepare(dst->catalog,
				"INSERT INTO collections(uuid, name, metadata) VALUES (?, ?, ?)");
		if (!st)
			goto fail;

		sqlite3_bind_text(st, 1, id, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
		bind_text_or_null(st, 3, spv_as_str(spv_at(row, 2)));
		if (sqlite3_step(st) != SQLITE_DONE) {
			raise_sqlite(dst->catalog, "export");
			sqlite3_finalize(st);
			goto fail;
		}
		sqlite3_finalize(st);
	}

	if (db_exec(dst->catalog, "PRAGMA wal_checkpoint(TRUNCATE)") < 0)
		goto fail;

	vector_store_close(dst);
	if (check_integrity(path_join(out, VECTOR_STORE_CATALOG_FILE)) < 0)
		return -1;

	SPV_LIST_FOREACH(rows, row) {
		char *items = path_join(path_join(out, spv_as_str(spv_at(row, 0))), ITEMS_FILE);
		sqlite3 *db;
		int64_t count = 0;

		if (check_integrity(items) < 0)
			return -1;

		db = db_open(items, DB_IMMUTABLE, true);
		if (!db)
			return -1;

		st = db_prepare(db, "SELECT value FROM state WHERE key = 'count'");
		if (st && sqlite3_step(st) == SQLITE_ROW)
			count = sqlite3_column_int64(st, 0);

		sqlite3_finalize(st);
		sqlite3_close(db);
		if (sp_err())
			return -1;

		spv_set(counts, spv_as_str(spv_at(row, 1)), spv_int(count));
	}

	stamp_tree(cat, after);
	SPV_LIST_FOREACH(rows, row)
		stamp_tree(path_join(index, spv_as_str(spv_at(row, 0))), after);

	if (sp_err())
		return -1;

	if (!sp_streq(sp_buf_str(before), sp_buf_str(after)))
		return SP_RAISE_INT(&RuntimeError,
				    "source index changed during export; stop writers and retry");

	return 0;

fail:
	vector_store_close(dst);

	return -1;
}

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

sp_val *vector_store_export(const char *index, const char *out, const struct sp_strv *names)
{
	struct vector_store *src;
	struct stat st;
	sp_val *counts = spv_dict();

	if (!vector_store_exists(index))
		return static_cast<sp_val*>(sp_raise_with(&FileNotFoundError, spv_int(ENOENT), "no vector store in %s",
				     index));

	if (lstat(out, &st) == 0)
		return static_cast<sp_val*>(sp_raise(&RuntimeError, "staging destination already exists: %s", out));

	src = store_open(index, true, DB_IMMUTABLE);
	if (!src)
		return NULL;

	if (export_into(src, index, out, names, counts) < 0) {
		struct sp_err_state *err = sp_err_fetch();

		rmtree(out);
		vector_store_close(src);
		sp_err_restore(err);

		return NULL;
	}

	vector_store_close(src);

	return counts;
}
