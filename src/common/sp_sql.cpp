/* SPDX-License-Identifier: Apache-2.0 */
/*
 * SQLite databases: connections, statements with parameters given as values,
 * rows returned as values, and implicit transactions before data-modifying
 * statements.
 *
 * The sqlite handles live in a block obtained from malloc(), which the
 * collector neither scans nor moves: a connection and its cursors can then be
 * finalised in any order and from any thread.
 */

#include <common/sp_sql.h>

#include <pthread.h>
#include <sqlite3.h>
#include <stdlib.h>
#include <strings.h>

SP_EXC_DEFINE(SqliteError, Exception);
SP_EXC_DEFINE(SqliteInterfaceError, SqliteError);
SP_EXC_DEFINE(SqliteDatabaseError, SqliteError);
SP_EXC_DEFINE(SqliteDataError, SqliteDatabaseError);
SP_EXC_DEFINE(SqliteOperationalError, SqliteDatabaseError);
SP_EXC_DEFINE(SqliteIntegrityError, SqliteDatabaseError);
SP_EXC_DEFINE(SqliteInternalError, SqliteDatabaseError);
SP_EXC_DEFINE(SqliteProgrammingError, SqliteDatabaseError);
SP_EXC_DEFINE(SqliteNotSupportedError, SqliteDatabaseError);

/* Keeps an object reachable up to this point, so its finalizer cannot run earlier. */

#define SQL_KEEP_ALIVE(ptr) __asm__ __volatile__(" " : : "X"(ptr) : "memory")

struct sql_shared;

/**
 * @brief One prepared statement a cursor is reading from.
 */

struct sql_stmt {
	sqlite3_stmt *st; /**< NULL once the connection was closed under the cursor. */
	struct sql_shared *shared;
	struct sql_stmt *prev;
	struct sql_stmt *next;
};

/**
 * @brief The sqlite handle of a connection and the statements open on it.
 */

struct sql_shared {
	pthread_mutex_t lock;
	sqlite3 *db;            /**< NULL once closed. */
	struct sql_stmt *stmts; /**< Statements of the cursors positioned on a row. */
	bool orphan;            /**< The connection object was collected. */
};

/**
 * @brief A database connection.
 */

struct sp_sql {
	struct sql_shared *shared;
	const char *begin;      /**< Statement that opens the implicit transaction, or NULL. */
	bool check_same_thread;
	unsigned long thread;   /**< Thread that opened the connection. */
	enum sp_sql_row_kind row_kind;
};

/**
 * @brief The result of one execution.
 */

struct sp_sql_cursor {
	struct sp_sql *db;
	struct sql_stmt *stmt;   /**< Statement positioned on the next row, or NULL. */
	struct sp_strv *columns; /**< Result column names, or NULL. */
	int64_t rowcount;
	int64_t lastrowid;
	bool is_dml;
	bool closed;
	enum sp_sql_row_kind row_kind;
};

/**
 * @brief Frees the shared block of a connection nobody refers to any more.
 *
 * @param shared  The block, unlocked.
 */

static void shared_free(struct sql_shared *shared)
{
	pthread_mutex_destroy(&shared->lock);
	free(shared);
}

/**
 * @brief Records a prepared statement in its connection.
 *
 * @param shared  The connection's block.
 * @param st      The prepared statement.
 * @return The node that now owns the statement.
 */

static struct sql_stmt *stmt_track(struct sql_shared *shared, sqlite3_stmt *st)
{
	struct sql_stmt *node = static_cast<sql_stmt*>(calloc(1, sizeof(*node)));

	if (!node)
		sp_panic("out of memory (%zu bytes)", sizeof(*node));

	node->st = st;
	node->shared = shared;

	pthread_mutex_lock(&shared->lock);
	node->next = shared->stmts;
	if (shared->stmts)
		shared->stmts->prev = node;
	shared->stmts = node;
	pthread_mutex_unlock(&shared->lock);

	return node;
}

/**
 * @brief Finalises a statement and forgets it.
 *
 * @param node  The node returned by stmt_track(); freed by this call.
 */

static void stmt_release(struct sql_stmt *node)
{
	struct sql_shared *shared = node->shared;
	bool last;

	pthread_mutex_lock(&shared->lock);

	if (node->st)
		sqlite3_finalize(node->st);

	if (node->prev)
		node->prev->next = node->next;
	else
		shared->stmts = node->next;

	if (node->next)
		node->next->prev = node->prev;

	last = shared->orphan && !shared->stmts;
	pthread_mutex_unlock(&shared->lock);

	free(node);

	if (last)
		shared_free(shared);
}

/**
 * @brief Finalises every open statement and closes the sqlite handle.
 *
 * @param shared  The connection's block.
 */

static void shared_close(struct sql_shared *shared)
{
	struct sql_stmt *node;

	pthread_mutex_lock(&shared->lock);

	for (node = shared->stmts; node; node = node->next) {
		if (node->st)
			sqlite3_finalize(node->st);

		node->st = NULL;
	}

	if (shared->db)
		sqlite3_close_v2(shared->db);

	shared->db = NULL;
	pthread_mutex_unlock(&shared->lock);
}

/**
 * @brief Closes the database of a connection the collector reclaims.
 *
 * @param obj  The connection.
 * @param ctx  Its shared block.
 */

static void connection_finalize(void *obj, void *ctx)
{
	struct sql_shared *shared = static_cast<sql_shared*>(ctx);
	bool last;

	shared_close(shared);

	pthread_mutex_lock(&shared->lock);
	shared->orphan = true;
	last = !shared->stmts;
	pthread_mutex_unlock(&shared->lock);

	if (last)
		shared_free(shared);
}

/**
 * @brief Releases the statement of a cursor the collector reclaims.
 *
 * @param obj  The cursor.
 * @param ctx  Unused.
 */

static void cursor_finalize(void *obj, void *ctx)
{
	struct sp_sql_cursor *cur = static_cast<sp_sql_cursor*>(obj);

	if (cur->stmt)
		stmt_release(cur->stmt);
}

/**
 * @brief Raises the exception that corresponds to the handle's last error.
 *
 * The class follows the primary result code; the message is SQLite's and the
 * payload carries the extended code as "sqlite_errorcode".
 *
 * @param handle  The sqlite handle the failing call was made on; may be NULL.
 * @return Always NULL.
 */

static void *raise_db(sqlite3 *handle)
{
	int code = sqlite3_errcode(handle) & 0xff;
	int extended = sqlite3_extended_errcode(handle);
	const struct sp_exc_type *type;

	switch (code) {
	case SQLITE_INTERNAL:
	case SQLITE_NOTFOUND:
		type = &SqliteInternalError;
		break;
	case SQLITE_NOMEM:
		return sp_raise(&MemoryError, "%s", "");
	case SQLITE_ERROR:
	case SQLITE_PERM:
	case SQLITE_ABORT:
	case SQLITE_BUSY:
	case SQLITE_LOCKED:
	case SQLITE_READONLY:
	case SQLITE_INTERRUPT:
	case SQLITE_IOERR:
	case SQLITE_FULL:
	case SQLITE_CANTOPEN:
	case SQLITE_PROTOCOL:
	case SQLITE_EMPTY:
	case SQLITE_SCHEMA:
		type = &SqliteOperationalError;
		break;
	case SQLITE_TOOBIG:
		type = &SqliteDataError;
		break;
	case SQLITE_CONSTRAINT:
	case SQLITE_MISMATCH:
		type = &SqliteIntegrityError;
		break;
	case SQLITE_MISUSE:
	case SQLITE_RANGE:
		type = &SqliteInterfaceError;
		break;
	default:
		type = &SqliteDatabaseError;
		break;
	}

	return sp_raise_with(type, spv_dict_of("sqlite_errorcode", spv_int(extended), NULL), "%s",
			     sqlite3_errmsg(handle));
}

/**
 * @brief Verifies that the connection is used from its thread and still open.
 *
 * @param db  The connection.
 * @return The sqlite handle; NULL with a pending error.
 * @exception SqliteProgrammingError for a foreign thread or a closed database.
 */

static sqlite3 *check_connection(struct sp_sql *db)
{
	unsigned long self = (unsigned long)pthread_self();

	if (db->check_same_thread && self != db->thread)
		return static_cast<sqlite3*>(sp_raise(&SqliteProgrammingError,
				"SQLite objects created in a thread can only be used in that same "
				"thread. The object was created in thread id %lu and this is "
				"thread id %lu.", db->thread, self));

	if (!db->shared->db)
		return static_cast<sqlite3*>(sp_raise(&SqliteProgrammingError, "Cannot operate on a closed database."));

	return db->shared->db;
}

/**
 * @brief Skips the white space and the comments that start a piece of SQL.
 *
 * @param sql  The text.
 * @return The first significant character, or NULL when there is none.
 */

static const char *lstrip_sql(const char *sql)
{
	const char *pos;

	for (pos = sql; *pos; pos++) {
		switch (*pos) {
		case ' ':
		case '\t':
		case '\f':
		case '\n':
		case '\r':
			break;
		case '-':
			if (pos[1] != '-')
				return pos;

			pos += 2;
			while (*pos && *pos != '\n')
				pos++;

			if (!*pos)
				return NULL;

			break;
		case '/':
			if (pos[1] != '*')
				return pos;

			pos += 2;
			while (*pos && (pos[0] != '*' || pos[1] != '/'))
				pos++;

			if (!*pos)
				return NULL;

			pos++;
			break;
		default:
			return pos;
		}
	}

	return NULL;
}

/**
 * @brief Tells whether a statement modifies data, by its first keyword.
 *
 * @param sql  The statement.
 * @return true for INSERT, UPDATE, DELETE and REPLACE.
 */

static bool sql_is_dml(const char *sql)
{
	const char *p = lstrip_sql(sql);

	if (!p)
		return false;

	return !strncasecmp(p, "insert", 6) || !strncasecmp(p, "update", 6) ||
	       !strncasecmp(p, "delete", 6) || !strncasecmp(p, "replace", 7);
}

/**
 * @brief Runs a statement that takes no parameter and returns no row.
 *
 * @param handle  The sqlite handle.
 * @param sql     BEGIN, COMMIT or ROLLBACK.
 * @return 0, or -1 with a pending error.
 */

static int exec_simple(sqlite3 *handle, const char *sql)
{
	sqlite3_stmt *st;
	int rc;

	rc = sqlite3_prepare_v2(handle, sql, -1, &st, NULL);
	if (rc == SQLITE_OK) {
		(void)sqlite3_step(st);
		rc = sqlite3_finalize(st);
	}

	if (rc != SQLITE_OK) {
		raise_db(handle);

		return -1;
	}

	return 0;
}

/**
 * @brief Name of a value's type, as the binding errors print it.
 *
 * @param v  The value.
 * @return The type name.
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return v->tag ? v->tag : "object";
	}
}

/**
 * @brief Binds one value to a placeholder.
 *
 * @param st   The statement.
 * @param pos  Placeholder number, from 1.
 * @param v    None, bool, int, float, str or bytes.
 * @return 0, or -1 with a pending error.
 * @exception SqliteProgrammingError for a value of another kind.
 */

static int bind_value(sqlite3_stmt *st, int pos, const sp_val *v)
{
	const struct sp_bytes *bytes;
	int rc = -1;

	switch (spv_kind(v)) {
	case SPV_NONE:
		rc = sqlite3_bind_null(st, pos);
		break;
	case SPV_BOOL:
		rc = sqlite3_bind_int64(st, pos, v->u.b ? 1 : 0);
		break;
	case SPV_INT:
		rc = sqlite3_bind_int64(st, pos, v->u.i);
		break;
	case SPV_FLOAT:
		rc = sqlite3_bind_double(st, pos, v->u.f);
		break;
	case SPV_STR:
		rc = sqlite3_bind_text(st, pos, v->u.s, -1, SQLITE_TRANSIENT);
		break;
	case SPV_PTR:
		bytes = sp_sql_as_bytes(v);
		if (!bytes)
			break;

		if (bytes->len)
			rc = sqlite3_bind_blob64(st, pos, bytes->data, bytes->len,
						 SQLITE_TRANSIENT);
		else
			rc = sqlite3_bind_zeroblob(st, pos, 0);

		break;
	default:
		break;
	}

	if (rc != SQLITE_OK)
		return SP_RAISE_INT(&SqliteProgrammingError,
				    "Error binding parameter %d: type '%s' is not supported", pos,
				    type_name(v));

	return 0;
}

/**
 * @brief Binds the parameters of one execution.
 *
 * @param st      The statement.
 * @param params  A list (positional), a dict (named) or NULL (none).
 * @return 0, or -1 with a pending error.
 * @exception SqliteProgrammingError when the parameters do not match the
 *            statement's placeholders.
 */

static int bind_parameters(sqlite3_stmt *st, const sp_val *params)
{
	int needed = sqlite3_bind_parameter_count(st);
	int i;

	if (spv_is_dict(params)) {
		for (i = 1; i <= needed; i++) {
			const char *name = sqlite3_bind_parameter_name(st, i);

			if (!name)
				return SP_RAISE_INT(&SqliteProgrammingError,
						    "Binding %d has no name, but you supplied a "
						    "dictionary (which has only names).", i);

			/* The name starts with its ':', '@', '$' or '?' marker. */

			name++;

			if (!spv_has(params, name))
				return SP_RAISE_INT(&SqliteProgrammingError,
						    "You did not supply a value for binding "
						    "parameter :%s.", name);

			if (bind_value(st, i, spv_get(params, name)) < 0)
				return -1;
		}

		return 0;
	}

	if (params && !spv_is_list(params))
		return SP_RAISE_INT(&SqliteProgrammingError, "parameters are of unsupported type");

	if ((int64_t)spv_len(params) != needed)
		return SP_RAISE_INT(&SqliteProgrammingError,
				    "Incorrect number of bindings supplied. The current statement "
				    "uses %d, and there are %zu supplied.", needed,
				    spv_len(params));

	for (i = 1; i <= needed; i++) {
		if (bind_value(st, i, spv_at(params, i - 1)) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Allocates a cursor on a connection.
 *
 * @param db  The connection.
 * @return The cursor, with no statement and a row count of -1.
 */

static struct sp_sql_cursor *cursor_new(struct sp_sql *db)
{
	struct sp_sql_cursor *cur = SP_NEW(struct sp_sql_cursor);

	cur->db = db;
	cur->rowcount = -1;
	cur->row_kind = db->row_kind;
	sp_set_finalizer(cur, cursor_finalize, NULL);

	return cur;
}

/**
 * @brief Finalises the statement of a cursor, if it has one.
 *
 * @param cur  The cursor.
 */

static void cursor_release(struct sp_sql_cursor *cur)
{
	if (cur->stmt)
		stmt_release(cur->stmt);

	cur->stmt = NULL;
}

/**
 * @brief Records the result column names of a statement that was stepped.
 *
 * @param cur  The cursor.
 * @param st   Its statement.
 */

static void cursor_describe(struct sp_sql_cursor *cur, sqlite3_stmt *st)
{
	int count = sqlite3_column_count(st);
	int i;

	if (cur->columns || count <= 0)
		return;

	cur->columns = sp_strv_new();

	for (i = 0; i < count; i++)
		sp_strv_push(cur->columns, sp_strdup(sqlite3_column_name(st, i)));
}

/**
 * @brief Prepares and runs a statement once per parameter set.
 *
 * When the statement returns rows and runs once, it is left positioned on
 * its first row for the fetch functions.
 *
 * @param db        The connection.
 * @param sql       One statement.
 * @param params    The parameters of a single run, or the list of parameter
 *                  sets when multiple is set.
 * @param multiple  Run once per item of params and refuse statements that only read.
 * @return The cursor; NULL with a pending error.
 */

static struct sp_sql_cursor *run_query(struct sp_sql *db, const char *sql, const sp_val *params,
				       bool multiple)
{
	sqlite3 *handle = check_connection(db);
	struct sp_sql_cursor *cur;
	sqlite3_stmt *st = NULL;
	const char *tail = NULL;
	size_t runs, i;
	int rc = SQLITE_DONE;

	if (!handle)
		return NULL;

	if (multiple && params && !spv_is_list(params))
		return static_cast<sp_sql_cursor*>(sp_raise(&SqliteProgrammingError, "parameters are of unsupported type"));

	sql = sql ? sql : "";

	if (sqlite3_prepare_v2(handle, sql, -1, &st, &tail) != SQLITE_OK)
		return static_cast<sp_sql_cursor*>(raise_db(handle));

	if (tail && lstrip_sql(tail)) {
		sqlite3_finalize(st);

		return static_cast<sp_sql_cursor*>(sp_raise(&SqliteProgrammingError,
				"You can only execute one statement at a time."));
	}

	cur = cursor_new(db);

	/* An empty statement or a lone comment: nothing ran, nothing to fetch. */

	if (!st)
		return cur;

	cur->stmt = stmt_track(db->shared, st);
	cur->is_dml = sql_is_dml(sql);

	if (multiple && sqlite3_stmt_readonly(st)) {
		sp_raise(&SqliteProgrammingError, "executemany() can only execute DML statements.");
		goto error;
	}

	cur->rowcount = cur->is_dml ? 0 : -1;

	if (db->begin && cur->is_dml && sqlite3_get_autocommit(handle)) {
		if (exec_simple(handle, db->begin) < 0)
			goto error;
	}

	runs = multiple ? spv_len(params) : 1;

	for (i = 0; i < runs; i++) {
		if (bind_parameters(st, multiple ? spv_at(params, (int64_t)i) : params) < 0)
			goto error;

		rc = sqlite3_step(st);
		if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
			raise_db(handle);
			goto error;
		}

		cursor_describe(cur, st);

		if (rc == SQLITE_DONE || multiple) {
			if (cur->is_dml && rc == SQLITE_DONE)
				cur->rowcount += sqlite3_changes(handle);

			sqlite3_reset(st);
		}
	}

	if (!multiple)
		cur->lastrowid = sqlite3_last_insert_rowid(handle);

	if (rc != SQLITE_ROW || multiple)
		cursor_release(cur);

	return cur;

error:
	cursor_release(cur);
	cur->rowcount = -1;
	SQL_KEEP_ALIVE(db);

	return NULL;
}

/**
 * @brief Converts the row a statement is positioned on.
 *
 * @param cur  The cursor.
 * @param st   Its statement, positioned on a row.
 * @return A list or a dict according to the cursor's row factory; NULL with a
 *         pending error.
 * @exception SqliteOperationalError when a TEXT value is not valid UTF-8.
 */

static sp_val *build_row(struct sp_sql_cursor *cur, sqlite3_stmt *st)
{
	bool named = cur->row_kind == SP_SQL_ROW_NAMED;
	sp_val *row = named ? spv_dict() : spv_list();
	int count = sqlite3_data_count(st);
	int i;

	for (i = 0; i < count; i++) {
		const char *name = sqlite3_column_name(st, i);
		const char *text;
		sp_val *item = NULL;
		size_t len;

		switch (sqlite3_column_type(st, i)) {
		case SQLITE_NULL:
			break;
		case SQLITE_INTEGER:
			item = spv_int(sqlite3_column_int64(st, i));
			break;
		case SQLITE_FLOAT:
			item = spv_float(sqlite3_column_double(st, i));
			break;
		case SQLITE_TEXT:
			text = (const char *)sqlite3_column_text(st, i);
			len = (size_t)sqlite3_column_bytes(st, i);
			text = text ? text : "";

			if (!sp_utf8_valid(text, len))
				return static_cast<sp_val*>(sp_raise(&SqliteOperationalError,
						"Could not decode to UTF-8 column '%s' with "
						"text '%s'", name, sp_utf8_replace(text, len)));

			item = spv_str(sp_strndup(text, len));
			break;
		default:
			item = sp_sql_bytes(sqlite3_column_blob(st, i),
					    (size_t)sqlite3_column_bytes(st, i));
			break;
		}

		if (!named) {
			spv_append(row, item);
			continue;
		}

		/* A repeated name must not replace the first column that bears it. */

		if (spv_has(row, name))
			name = sp_fmt("%s#%d", name, i);

		spv_set(row, sp_strdup(name), item);
	}

	return row;
}

/**
 * @brief Wraps a copy of a byte string in a value, to bind it as a BLOB.
 *
 * @param data  The bytes; may be NULL when len is 0.
 * @param len   Number of bytes.
 * @return A SPV_PTR value tagged SP_SQL_BYTES_TAG that holds a struct sp_bytes.
 */

sp_val *sp_sql_bytes(const void *data, size_t len)
{
	struct sp_bytes *bytes = SP_NEW(struct sp_bytes);
	uint8_t *copy = static_cast<uint8_t*>(sp_alloc_atomic(len + 1));

	if (len)
		memcpy(copy, data, len);

	copy[len] = 0;
	bytes->data = copy;
	bytes->len = len;

	return spv_ptr(bytes, SP_SQL_BYTES_TAG);
}

/**
 * @brief Tells whether a value is a byte string made by sp_sql_bytes().
 *
 * @param v  Any value, NULL included.
 * @return true for a BLOB value.
 */

bool sp_sql_is_bytes(const sp_val *v)
{
	return spv_kind(v) == SPV_PTR && sp_streq(v->tag, SP_SQL_BYTES_TAG);
}

/**
 * @brief The bytes of a BLOB value.
 *
 * @param v  Any value, NULL included.
 * @return The byte string, or NULL when v is not a BLOB value.
 */

const struct sp_bytes *sp_sql_as_bytes(const sp_val *v)
{
	return sp_sql_is_bytes(v) ? static_cast<const struct sp_bytes *>(spv_as_ptr(v)) : NULL;
}

/**
 * @brief Opens a database, creating the file when it does not exist.
 *
 * @param path  File name, ":memory:", or a file: URI when opts->uri is set.
 * @param opts  Options; NULL for SP_SQL_OPTS_INIT.
 * @return The connection; NULL with a pending error.
 * @exception SqliteOperationalError when the file cannot be opened.
 * @exception ValueError when the isolation level is not one of the four allowed.
 */

struct sp_sql *sp_sql_connect(const char *path, const struct sp_sql_opts *opts)
{
	static const struct sp_sql_opts defaults = SP_SQL_OPTS_INIT;
	static const char *const levels[] = { "", "DEFERRED", "IMMEDIATE", "EXCLUSIVE" };
	struct sql_shared *shared;
	struct sp_sql *db;
	sqlite3 *handle = NULL;
	const char *begin = NULL;
	size_t i;
	int rc;

	opts = opts ? opts : &defaults;

	if (opts->isolation_level) {
		for (i = 0; i < SP_ARRAY_LEN(levels); i++) {
			if (!strcasecmp(opts->isolation_level, levels[i]))
				begin = sp_cat("BEGIN ", levels[i], NULL);
		}

		if (!begin)
			return static_cast<sp_sql*>(sp_raise(&ValueError, "isolation_level string must be '', "
					"'DEFERRED', 'IMMEDIATE', or 'EXCLUSIVE'"));
	}

	rc = sqlite3_open_v2(path, &handle,
			     SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
			     (opts->uri ? SQLITE_OPEN_URI : 0), NULL);

	if (!handle && rc == SQLITE_NOMEM)
		return static_cast<sp_sql*>(sp_raise(&MemoryError, "%s", ""));

	if (rc != SQLITE_OK) {
		raise_db(handle);
		sqlite3_close(handle);

		return NULL;
	}

	sqlite3_busy_timeout(handle, (int)(opts->timeout * 1000));

	shared = static_cast<sql_shared*>(calloc(1, sizeof(*shared)));
	if (!shared)
		sp_panic("out of memory (%zu bytes)", sizeof(*shared));

	pthread_mutex_init(&shared->lock, NULL);
	shared->db = handle;

	db = SP_NEW(struct sp_sql);
	db->shared = shared;
	db->begin = begin;
	db->check_same_thread = opts->check_same_thread;
	db->thread = (unsigned long)pthread_self();
	db->row_kind = opts->row_factory;
	sp_set_finalizer(db, connection_finalize, shared);

	return db;
}

/**
 * @brief Closes the connection and every cursor still open on it.
 *
 * A transaction that was not committed is rolled back. Closing twice is
 * allowed.
 *
 * @param db  The connection.
 * @return 0, or -1 with a pending error.
 * @exception SqliteProgrammingError when called from a foreign thread.
 */

int sp_sql_close(struct sp_sql *db)
{
	if (db->shared->db && !check_connection(db))
		return -1;

	shared_close(db->shared);

	return 0;
}

/**
 * @brief The underlying sqlite3 handle, for what this module does not wrap.
 *
 * @param db  The connection.
 * @return The handle, or NULL once the connection is closed.
 */

struct sqlite3 *sp_sql_handle(struct sp_sql *db)
{
	return db->shared->db;
}

/**
 * @brief Selects the shape of the rows returned by cursors created from now on.
 *
 * @param db    The connection.
 * @param kind  Lists or dicts.
 */

void sp_sql_set_row_factory(struct sp_sql *db, enum sp_sql_row_kind kind)
{
	db->row_kind = kind;
}

/**
 * @brief Runs one statement.
 *
 * params is a list for `?` placeholders, a dict for `:name` placeholders, or
 * NULL when the statement has none. Each parameter is None (NULL), a bool or
 * an int, a float, a str, or a value made by sp_sql_bytes().
 *
 * @param db      The connection.
 * @param sql     One SQL statement.
 * @param params  The parameters, or NULL.
 * @return A cursor positioned before the first row; NULL with a pending error.
 * @exception SqliteProgrammingError for a closed database, several statements,
 *            or parameters that do not match the placeholders.
 * @exception SqliteOperationalError, SqliteIntegrityError, SqliteDatabaseError
 *            as reported by SQLite, with its message.
 */

struct sp_sql_cursor *sp_sql_execute(struct sp_sql *db, const char *sql, const sp_val *params)
{
	return run_query(db, sql, params, false);
}

/**
 * @brief Runs one data-modifying statement once per parameter set.
 *
 * @param db          The connection.
 * @param sql         One INSERT, UPDATE, DELETE or REPLACE statement.
 * @param param_sets  A list of lists or of dicts; list rows returned by a
 *                    query can be passed as they are. NULL runs nothing.
 * @return A cursor whose row count is the total of the runs; NULL with a
 *         pending error.
 * @exception SqliteProgrammingError when the statement only reads, and as
 *            sp_sql_execute().
 */

struct sp_sql_cursor *sp_sql_executemany(struct sp_sql *db, const char *sql,
					 const sp_val *param_sets)
{
	return run_query(db, sql, param_sets, true);
}

/**
 * @brief Runs several statements separated by semicolons, without parameters.
 *
 * A transaction left open by earlier statements is committed first. The
 * statements before a failing one stay executed.
 *
 * @param db      The connection.
 * @param script  The statements.
 * @return A cursor without rows; NULL with a pending error.
 * @exception SqliteError and its subclasses, as sp_sql_execute().
 */

struct sp_sql_cursor *sp_sql_executescript(struct sp_sql *db, const char *script)
{
	sqlite3 *handle = check_connection(db);
	const char *tail;
	sqlite3_stmt *st;
	int rc;

	if (!handle)
		return NULL;

	script = script ? script : "";

	if (!sqlite3_get_autocommit(handle)) {
		if (sqlite3_exec(handle, "COMMIT", NULL, NULL, NULL) != SQLITE_OK)
			return static_cast<sp_sql_cursor*>(raise_db(handle));
	}

	for (;;) {
		rc = sqlite3_prepare_v2(handle, script, -1, &st, &tail);
		if (rc == SQLITE_OK && st) {
			do {
				rc = sqlite3_step(st);
			} while (rc == SQLITE_ROW);

			rc = sqlite3_finalize(st);
		}

		if (rc != SQLITE_OK)
			return static_cast<sp_sql_cursor*>(raise_db(handle));

		if (!*tail)
			break;

		script = tail;
	}

	SQL_KEEP_ALIVE(db);

	return cursor_new(db);
}

/**
 * @brief Runs a statement and returns its first row, leaving no cursor open.
 *
 * @param db      The connection.
 * @param sql     One SQL statement.
 * @param params  The parameters, or NULL.
 * @return The row; NULL when there is none or, with a pending error, on failure.
 * @exception SqliteError and its subclasses, as sp_sql_execute().
 */

sp_val *sp_sql_query_one(struct sp_sql *db, const char *sql, const sp_val *params)
{
	struct sp_sql_cursor *cur = sp_sql_execute(db, sql, params);
	sp_val *row;

	if (!cur)
		return NULL;

	row = sp_sql_fetchone(cur);
	cursor_release(cur);
	SQL_KEEP_ALIVE(cur);

	return row;
}

/**
 * @brief Runs a statement and returns all its rows.
 *
 * @param db      The connection.
 * @param sql     One SQL statement.
 * @param params  The parameters, or NULL.
 * @return A list of rows; NULL with a pending error.
 * @exception SqliteError and its subclasses, as sp_sql_execute().
 */

sp_val *sp_sql_query_all(struct sp_sql *db, const char *sql, const sp_val *params)
{
	struct sp_sql_cursor *cur = sp_sql_execute(db, sql, params);

	if (!cur)
		return NULL;

	return sp_sql_fetchall(cur);
}

/**
 * @brief Next row of the result.
 *
 * Iterating a cursor is calling this until it returns NULL, then testing
 * sp_err(). A TEXT value is cut at its first NUL character.
 *
 * @param cur  The cursor.
 * @return The row in the shape of the cursor's row factory; NULL at the end
 *         or, with a pending error, on failure.
 * @exception SqliteProgrammingError for a closed cursor or database.
 * @exception SqliteOperationalError when a TEXT value is not UTF-8, or as
 *            reported by SQLite.
 */

sp_val *sp_sql_fetchone(struct sp_sql_cursor *cur)
{
	sqlite3 *handle = check_connection(cur->db);
	sqlite3_stmt *st;
	sp_val *row;
	int rc;

	if (!handle)
		return NULL;

	if (cur->closed)
		return static_cast<sp_val*>(sp_raise(&SqliteProgrammingError, "Cannot operate on a closed cursor."));

	if (!cur->stmt || !cur->stmt->st)
		return NULL;

	st = cur->stmt->st;
	row = build_row(cur, st);
	if (!row)
		return NULL;

	/* The statement always sits one row ahead, so the end is seen at once. */

	rc = sqlite3_step(st);
	if (rc == SQLITE_DONE) {
		if (cur->is_dml)
			cur->rowcount = sqlite3_changes(handle);

		cursor_release(cur);
	} else if (rc != SQLITE_ROW) {
		raise_db(handle);
		cursor_release(cur);
		row = NULL;
	}

	SQL_KEEP_ALIVE(cur);

	return row;
}

/**
 * @brief The rows that remain, possibly none.
 *
 * @param cur  The cursor.
 * @return A list of rows; NULL with a pending error.
 * @exception SqliteError and its subclasses, as sp_sql_fetchone().
 */

sp_val *sp_sql_fetchall(struct sp_sql_cursor *cur)
{
	sp_val *rows = spv_list();
	sp_val *row;

	while ((row = sp_sql_fetchone(cur)))
		spv_append(rows, row);

	if (sp_err())
		return NULL;

	return rows;
}

/**
 * @brief Rows changed by the cursor's statement.
 *
 * @param cur  The cursor.
 * @return The count for INSERT, UPDATE, DELETE and REPLACE (summed over the
 *         runs of sp_sql_executemany()); -1 for any other statement.
 */

int64_t sp_sql_rowcount(const struct sp_sql_cursor *cur)
{
	return cur->rowcount;
}

/**
 * @brief Row id of the connection's last insertion when the cursor ran.
 *
 * @param cur  The cursor.
 * @return The row id; 0 when nothing was inserted yet and for cursors made by
 *         sp_sql_executemany() and sp_sql_executescript().
 */

int64_t sp_sql_lastrowid(const struct sp_sql_cursor *cur)
{
	return cur->lastrowid;
}

/**
 * @brief Names of the result columns.
 *
 * @param cur  The cursor.
 * @return The names in order; NULL when the statement returns no column.
 */

const struct sp_strv *sp_sql_columns(const struct sp_sql_cursor *cur)
{
	return cur->columns;
}

/**
 * @brief Abandons the rest of the result and releases the statement.
 *
 * @param cur  The cursor; fetching from it afterwards is an error.
 */

void sp_sql_cursor_close(struct sp_sql_cursor *cur)
{
	cursor_release(cur);
	cur->closed = true;
}

/**
 * @brief Value of a row by position, whatever the row's shape.
 *
 * @param row    A row returned by a fetch function.
 * @param index  Column index, negative from the end.
 * @return The value; NULL (None) when out of range.
 */

sp_val *sp_sql_row_at(const sp_val *row, int64_t index)
{
	const struct sp_map *map;

	if (!spv_is_dict(row))
		return spv_at(row, index);

	map = row->u.dict;

	if (index < 0)
		index += (int64_t)map->len;

	if (index < 0 || index >= (int64_t)map->len)
		return NULL;

	return static_cast<sp_val*>(map->entries[index].value);
}

/**
 * @brief Commits the open transaction, if any.
 *
 * @param db  The connection.
 * @return 0, or -1 with a pending error.
 * @exception SqliteProgrammingError for a closed database.
 * @exception SqliteOperationalError when SQLite refuses the commit.
 */

int sp_sql_commit(struct sp_sql *db)
{
	sqlite3 *handle = check_connection(db);
	int rc = 0;

	if (!handle)
		return -1;

	if (!sqlite3_get_autocommit(handle))
		rc = exec_simple(handle, "COMMIT");

	SQL_KEEP_ALIVE(db);

	return rc;
}

/**
 * @brief Rolls the open transaction back, if any.
 *
 * @param db  The connection.
 * @return 0, or -1 with a pending error.
 * @exception SqliteProgrammingError for a closed database.
 */

int sp_sql_rollback(struct sp_sql *db)
{
	sqlite3 *handle = check_connection(db);
	int rc = 0;

	if (!handle)
		return -1;

	if (!sqlite3_get_autocommit(handle))
		rc = exec_simple(handle, "ROLLBACK");

	SQL_KEEP_ALIVE(db);

	return rc;
}

/**
 * @brief Tells whether a transaction is open.
 *
 * @param db  The connection.
 * @return true between a BEGIN, implicit or not, and its commit or rollback.
 */

bool sp_sql_in_transaction(struct sp_sql *db)
{
	return db->shared->db && !sqlite3_get_autocommit(db->shared->db);
}

/**
 * @brief Rows inserted, updated or deleted since the connection was opened.
 *
 * @param db  The connection.
 * @return The count; -1 with a pending error for a closed database.
 * @exception SqliteProgrammingError for a closed database.
 */

int64_t sp_sql_total_changes(struct sp_sql *db)
{
	sqlite3 *handle = check_connection(db);

	if (!handle)
		return -1;

	return sqlite3_total_changes64(handle);
}

/**
 * @brief Ends a block that used the connection as a transaction scope.
 *
 * Call it after the statements of the block, whether they failed or not:
 * with no pending error the transaction is committed (and rolled back if the
 * commit fails); with a pending error it is rolled back and the error stays
 * pending. The connection stays open.
 *
 * @param db  The connection.
 * @return 0 when committed; -1 with a pending error otherwise.
 * @exception SqliteError and its subclasses, from the commit or the rollback.
 */

int sp_sql_with_exit(struct sp_sql *db)
{
	struct sp_err_state *saved;

	if (!sp_err()) {
		if (sp_sql_commit(db) == 0)
			return 0;

		/* Unlock the database; the commit's error is the one to report. */

		saved = sp_err_fetch();
		if (sp_sql_rollback(db) == 0)
			sp_err_restore(saved);

		return -1;
	}

	saved = sp_err_fetch();
	if (sp_sql_rollback(db) == 0)
		sp_err_restore(saved);

	return -1;
}

/**
 * @brief Runs fn and commits, or rolls back when fn fails.
 *
 * @param db   The connection.
 * @param fn   The statements of the transaction.
 * @param ctx  Passed to fn.
 * @return 0 when committed; -1 with the pending error of fn or of the commit.
 */

int sp_sql_transaction(struct sp_sql *db, sp_sql_txn_fn fn, void *ctx)
{
	if (fn(ctx, db) < 0 && !sp_err())
		sp_raise(&RuntimeError, "transaction body failed without an error");

	return sp_sql_with_exit(db);
}
