/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * SQLite databases: connections, statements with parameters given as values,
 * rows returned as values, and the transaction rules of the DB-API module the
 * harness was written against.
 *
 * A connection opened with an isolation level opens a transaction by itself
 * before the first INSERT, UPDATE, DELETE or REPLACE and keeps it until
 * Sql::commit() or Sql::rollback(); with a NULL isolation level every
 * statement is committed as it runs unless the caller executes BEGIN.
 *
 * A cursor that is positioned on a row holds a read lock on the database:
 * read it to the end, close it with SqlCursor::close(), or use
 * Sql::query_one() / Sql::query_all(). An abandoned cursor is released
 * when the collector finds it, which may be late.
 */

#ifndef SP_SQL_H
#define SP_SQL_H

#include <common/sp_core.h>
#include <common/sp_str.h>
#include <common/sp_val.h>

class Sql;
class SqlCursor;

/**
 * @brief Body of a transaction run by Sql::transaction().
 *
 * @param ctx  The caller's context.
 * @param db   The connection the transaction runs on.
 * @return 0 to commit; -1 with a pending error to roll back.
 */

typedef int (*sp_sql_txn_fn)(void *ctx, Sql *db);

SP_EXC_DECLARE(SqliteError);
SP_EXC_DECLARE(SqliteInterfaceError);
SP_EXC_DECLARE(SqliteDatabaseError);
SP_EXC_DECLARE(SqliteDataError);
SP_EXC_DECLARE(SqliteOperationalError);
SP_EXC_DECLARE(SqliteIntegrityError);
SP_EXC_DECLARE(SqliteInternalError);
SP_EXC_DECLARE(SqliteProgrammingError);
SP_EXC_DECLARE(SqliteNotSupportedError);

/** Tag of the SPV_PTR values that hold a BLOB. */

#define SP_SQL_BYTES_TAG "bytes"

struct sqlite3;

/**
 * @brief Shape of the rows a cursor returns.
 */

enum sp_sql_row_kind {
	SP_SQL_ROW_LIST,  /**< A list of the column values, in order (the default). */
	SP_SQL_ROW_NAMED, /**< A dict keyed by column name, in column order; a repeated
			   *   name keeps its first value, later ones are "name#index". */
};

/**
 * @brief Options of Sql::connect(). Initialise with SP_SQL_OPTS_INIT.
 */

struct sp_sql_opts {
	double timeout;              /**< Seconds a locked database is waited for. */
	const char *isolation_level; /**< "", "DEFERRED", "IMMEDIATE" or "EXCLUSIVE";
				      *   NULL leaves transactions to the caller. */
	bool check_same_thread;      /**< Refuse use from another thread than the opener. */
	bool uri;                    /**< The path is a file: URI (e.g. "file:x.db?mode=ro"). */
	enum sp_sql_row_kind row_factory; /**< Row shape of the cursors created later. */
};

#define SP_SQL_OPTS_INIT { .timeout = 5.0, .isolation_level = "", .check_same_thread = true }

/**
 * @brief A database connection.
 */

class Sql {
public:
	struct sql_shared *shared;
	const char *begin;      /**< Statement that opens the implicit transaction, or NULL. */
	bool check_same_thread;
	unsigned long thread;   /**< Thread that opened the connection. */
	enum sp_sql_row_kind row_kind;

	/**
	 * @brief Wraps a copy of a byte string in a value, to bind it as a BLOB.
	 *
	 * @param data  The bytes; may be NULL when len is 0.
	 * @param len   Number of bytes.
	 * @return A SPV_PTR value tagged SP_SQL_BYTES_TAG that holds a struct sp_bytes.
	 */

	static sp_val *bytes(const void *data, size_t len);

	/**
	 * @brief Tells whether a value is a byte string made by Sql::bytes().
	 *
	 * @param v  Any value, NULL included.
	 * @return true for a BLOB value.
	 */

	static bool is_bytes(const sp_val *v);

	/**
	 * @brief The bytes of a BLOB value.
	 *
	 * @param v  Any value, NULL included.
	 * @return The byte string, or NULL when v is not a BLOB value.
	 */

	static const struct sp_bytes *as_bytes(const sp_val *v);

	/**
	 * @brief Opens a database, creating the file when it does not exist.
	 *
	 * @param path  File name, ":memory:", or a file: URI when opts->uri is set.
	 * @param opts  Options; NULL for SP_SQL_OPTS_INIT.
	 * @return The connection; NULL with a pending error.
	 * @exception SqliteOperationalError when the file cannot be opened.
	 * @exception ValueError when the isolation level is not one of the four allowed.
	 */

	static Sql *connect(const char *path, const struct sp_sql_opts *opts);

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

	static int close(Sql *db);

	/**
	 * @brief The underlying sqlite3 handle, for what this module does not wrap.
	 *
	 * @return The handle, or NULL once the connection is closed.
	 */

	struct sqlite3 *handle();

	/**
	 * @brief Selects the shape of the rows returned by cursors created from now on.
	 *
	 * @param kind  Lists or dicts.
	 */

	void set_row_factory(enum sp_sql_row_kind kind);

	/**
	 * @brief Runs one statement.
	 *
	 * params is a list for `?` placeholders, a dict for `:name` placeholders, or
	 * NULL when the statement has none. Each parameter is None (NULL), a bool or
	 * an int, a float, a str, or a value made by Sql::bytes().
	 *
	 * @param sql     One SQL statement.
	 * @param params  The parameters, or NULL.
	 * @return A cursor positioned before the first row; NULL with a pending error.
	 * @exception SqliteProgrammingError for a closed database, several statements,
	 *            or parameters that do not match the placeholders.
	 * @exception SqliteOperationalError, SqliteIntegrityError, SqliteDatabaseError
	 *            as reported by SQLite, with its message.
	 */

	SqlCursor *execute(const char *sql, const sp_val *params);

	/**
	 * @brief Runs one data-modifying statement once per parameter set.
	 *
	 * @param sql         One INSERT, UPDATE, DELETE or REPLACE statement.
	 * @param param_sets  A list of lists or of dicts; list rows returned by a
	 *                    query can be passed as they are. NULL runs nothing.
	 * @return A cursor whose row count is the total of the runs; NULL with a
	 *         pending error.
	 * @exception SqliteProgrammingError when the statement only reads, and as
	 *            Sql::execute().
	 */

	SqlCursor *executemany(const char *sql, const sp_val *param_sets);

	/**
	 * @brief Runs several statements separated by semicolons, without parameters.
	 *
	 * A transaction left open by earlier statements is committed first. The
	 * statements before a failing one stay executed.
	 *
	 * @param script  The statements.
	 * @return A cursor without rows; NULL with a pending error.
	 * @exception SqliteError and its subclasses, as Sql::execute().
	 */

	SqlCursor *executescript(const char *script);

	/**
	 * @brief Runs a statement and returns its first row, leaving no cursor open.
	 *
	 * @param sql     One SQL statement.
	 * @param params  The parameters, or NULL.
	 * @return The row; NULL when there is none or, with a pending error, on failure.
	 * @exception SqliteError and its subclasses, as Sql::execute().
	 */

	sp_val *query_one(const char *sql, const sp_val *params);

	/**
	 * @brief Runs a statement and returns all its rows.
	 *
	 * @param sql     One SQL statement.
	 * @param params  The parameters, or NULL.
	 * @return A list of rows; NULL with a pending error.
	 * @exception SqliteError and its subclasses, as Sql::execute().
	 */

	sp_val *query_all(const char *sql, const sp_val *params);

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

	static sp_val *fetchone(SqlCursor *cur);

	/**
	 * @brief The rows that remain, possibly none.
	 *
	 * @param cur  The cursor.
	 * @return A list of rows; NULL with a pending error.
	 * @exception SqliteError and its subclasses, as Sql::fetchone().
	 */

	static sp_val *fetchall(SqlCursor *cur);

	/**
	 * @brief Rows changed by the cursor's statement.
	 *
	 * @param cur  The cursor.
	 * @return The count for INSERT, UPDATE, DELETE and REPLACE (summed over the
	 *         runs of Sql::executemany()); -1 for any other statement.
	 */

	static int64_t rowcount(const SqlCursor *cur);

	/**
	 * @brief Row id of the connection's last insertion when the cursor ran.
	 *
	 * @param cur  The cursor.
	 * @return The row id; 0 when nothing was inserted yet and for cursors made by
	 *         Sql::executemany() and Sql::executescript().
	 */

	static int64_t lastrowid(const SqlCursor *cur);

	/**
	 * @brief Names of the result columns.
	 *
	 * @param cur  The cursor.
	 * @return The names in order; NULL when the statement returns no column.
	 */

	static const Strv *columns(const SqlCursor *cur);

	/**
	 * @brief Value of a row by position, whatever the row's shape.
	 *
	 * @param row    A row returned by a fetch function.
	 * @param index  Column index, negative from the end.
	 * @return The value; NULL (None) when out of range.
	 */

	static sp_val *row_at(const sp_val *row, int64_t index);

	/**
	 * @brief Commits the open transaction, if any.
	 *
	 * @return 0, or -1 with a pending error.
	 * @exception SqliteProgrammingError for a closed database.
	 * @exception SqliteOperationalError when SQLite refuses the commit.
	 */

	int commit();

	/**
	 * @brief Rolls the open transaction back, if any.
	 *
	 * @return 0, or -1 with a pending error.
	 * @exception SqliteProgrammingError for a closed database.
	 */

	int rollback();

	/**
	 * @brief Tells whether a transaction is open.
	 *
	 * @param db  The connection.
	 * @return true between a BEGIN, implicit or not, and its commit or rollback.
	 */

	static bool in_transaction(Sql *db);

	/**
	 * @brief Rows inserted, updated or deleted since the connection was opened.
	 *
	 * @return The count; -1 with a pending error for a closed database.
	 * @exception SqliteProgrammingError for a closed database.
	 */

	int64_t total_changes();

	/**
	 * @brief Ends a block that used the connection as a transaction scope.
	 *
	 * Call it after the statements of the block, whether they failed or not:
	 * with no pending error the transaction is committed (and rolled back if the
	 * commit fails); with a pending error it is rolled back and the error stays
	 * pending. The connection stays open.
	 *
	 * @return 0 when committed; -1 with a pending error otherwise.
	 * @exception SqliteError and its subclasses, from the commit or the rollback.
	 */

	int with_exit();

	/**
	 * @brief Runs fn and commits, or rolls back when fn fails.
	 *
	 * @param fn   The statements of the transaction.
	 * @param ctx  Passed to fn.
	 * @return 0 when committed; -1 with the pending error of fn or of the commit.
	 */

	int transaction(sp_sql_txn_fn fn, void *ctx);
};

/**
 * @brief The result of one execution.
 */

class SqlCursor {
public:
	Sql *db;
	struct sql_stmt *stmt;   /**< Statement positioned on the next row, or NULL. */
	Strv *columns; /**< Result column names, or NULL. */
	int64_t rowcount;
	int64_t lastrowid;
	bool is_dml;
	bool closed;
	enum sp_sql_row_kind row_kind;

	/**
	 * @brief Abandons the rest of the result and releases the statement.
	 *
	 */

	void close();
};

#endif
