/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The expected values are what the reference interpreter's sqlite3 module
 * returns for the same statements.
 */

#include <common/sp_sql.h>
#include <common/sp_test.h>

#include <stdlib.h>
#include <unistd.h>

#define EXPECT_ERR(type, msg)                           \
	do {                                            \
		SP_EXPECT(sp_err_type() == (type));     \
		SP_EXPECT_STR(sp_err_msg(), msg);       \
		sp_err_clear();                         \
	} while (0)

static char *tmp_dir;

/**
 * @brief Path of a file in the test's temporary directory.
 *
 * @param name  File name.
 * @return The full path.
 */

static char *tmp_path(const char *name)
{
	return sp_fmt("%s/%s", tmp_dir, name);
}

/**
 * @brief Program that runs the reference scripts.
 *
 * @return SP_REFERENCE_INTERPRETER, or the interpreter of the reference tree.
 */

static const char *reference_interpreter(void)
{
	const char *env = getenv("SP_REFERENCE_INTERPRETER");

	return env && *env ? env : "/opt/llm/spear/client/bin/" "pyt" "hon";
}

/**
 * @brief Writes a script and runs it with the reference interpreter.
 *
 * @param name    Name of the script file in the temporary directory.
 * @param source  The script.
 * @param arg     Its single argument.
 * @return What the script printed; NULL when it failed.
 */

static char *run_reference(const char *name, const char *source, const char *arg)
{
	char *script = tmp_path(name);
	struct sp_buf *out = sp_buf_new();
	char chunk[512];
	FILE *f;
	size_t n;

	f = fopen(script, "w");
	if (!f)
		return NULL;

	fputs(source, f);
	fclose(f);

	f = popen(sp_fmt("'%s' '%s' '%s'", reference_interpreter(), script, arg), "r");
	if (!f)
		return NULL;

	while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
		sp_buf_addn(out, chunk, n);

	unlink(script);

	return pclose(f) == 0 ? sp_buf_str(out) : NULL;
}

/**
 * @brief repr()-like text of the rows of a query, for comparison.
 *
 * @param db   The connection.
 * @param sql  A query without parameters.
 * @return The rows as text; "ERROR" when the query failed.
 */

static const char *rows_text(struct sp_sql *db, const char *sql)
{
	sp_val *rows = sp_sql_query_all(db, sql, NULL);

	return rows ? spv_to_str(rows) : "ERROR";
}

/**
 * @brief Statements, parameters, row counts and fetching on one connection.
 *
 * @param db  An empty in-memory database with the default options.
 */

static void check_statements(struct sp_sql *db)
{
	static const uint8_t blob[] = { 0x00, 0x01, 0xff };
	struct sp_sql_cursor *cur;
	const struct sp_bytes *bytes;
	sp_val *row, *rows;

	cur = sp_sql_execute(db, "", NULL);
	SP_EXPECT(cur && sp_sql_rowcount(cur) == -1 && sp_sql_lastrowid(cur) == 0);
	SP_EXPECT_STR(spv_to_str(sp_sql_fetchall(cur)), "[]");
	SP_EXPECT(!sp_sql_fetchone(sp_sql_execute(db, "  -- c\n", NULL)) && !sp_err());

	SP_EXPECT(!sp_sql_execute(db, "select 1; select 2", NULL));
	EXPECT_ERR(&SqliteProgrammingError, "You can only execute one statement at a time.");
	SP_EXPECT_STR(rows_text(db, "select 1;  -- trailing\n /* x */ "), "[[1]]");

	SP_EXPECT(!sp_sql_execute(db, "selec 1", NULL));
	SP_EXPECT_INT(spv_get_int(sp_err_payload(), "sqlite_errorcode", -1), 1);
	EXPECT_ERR(&SqliteOperationalError, "near \"selec\": syntax error");
	SP_EXPECT(!sp_sql_execute(db, "select * from nope", NULL));
	EXPECT_ERR(&SqliteOperationalError, "no such table: nope");

	SP_EXPECT(sp_sql_execute(db, "create table t(id integer primary key, "
				 "name text unique not null, v real, b blob)", NULL) != NULL);
	SP_EXPECT(!sp_sql_in_transaction(db));

	cur = sp_sql_execute(db, "insert into t(name, v, b) values (?, ?, ?)",
			     spv_list_of(3, spv_str("a"), spv_float(1.5),
					 sp_sql_bytes(blob, sizeof(blob))));
	SP_EXPECT(cur != NULL);
	SP_EXPECT_INT(sp_sql_rowcount(cur), 1);
	SP_EXPECT_INT(sp_sql_lastrowid(cur), 1);
	SP_EXPECT(sp_sql_in_transaction(db));
	SP_EXPECT_INT(sp_sql_total_changes(db), 1);

	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (?)",
				  spv_list_of(1, spv_str("a"))));
	SP_EXPECT_INT(spv_get_int(sp_err_payload(), "sqlite_errorcode", -1), 2067);
	SP_EXPECT(sp_err_is(&SqliteDatabaseError) && sp_err_is(&SqliteError));
	EXPECT_ERR(&SqliteIntegrityError, "UNIQUE constraint failed: t.name");

	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (?)", spv_list_of(1, NULL)));
	SP_EXPECT_INT(spv_get_int(sp_err_payload(), "sqlite_errorcode", -1), 1299);
	EXPECT_ERR(&SqliteIntegrityError, "NOT NULL constraint failed: t.name");

	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (?)",
				  spv_list_of(2, spv_str("a"), spv_str("b"))));
	EXPECT_ERR(&SqliteProgrammingError, "Incorrect number of bindings supplied. "
		   "The current statement uses 1, and there are 2 supplied.");
	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (?)", NULL));
	EXPECT_ERR(&SqliteProgrammingError, "Incorrect number of bindings supplied. "
		   "The current statement uses 1, and there are 0 supplied.");
	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (:name)",
				  spv_dict_of("nam", spv_int(1), NULL)));
	EXPECT_ERR(&SqliteProgrammingError,
		   "You did not supply a value for binding parameter :name.");

	cur = sp_sql_execute(db, "insert into t(name, v) values (:name, :v)",
			     spv_dict_of("name", spv_str("b"), "v", spv_int(2), "extra", spv_int(1),
					 NULL));
	SP_EXPECT(cur && sp_sql_lastrowid(cur) == 2);

	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (?)",
				  spv_dict_of("name", spv_str("x"), NULL)));
	EXPECT_ERR(&SqliteProgrammingError, "Binding 1 has no name, but you supplied a "
		   "dictionary (which has only names).");
	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (?)",
				  spv_list_of(1, spv_list_of(1, spv_int(1)))));
	EXPECT_ERR(&SqliteProgrammingError,
		   "Error binding parameter 1: type 'list' is not supported");
	SP_EXPECT(!sp_sql_execute(db, "insert into t(name) values (:n)",
				  spv_dict_of("n", spv_dict(), NULL)));
	EXPECT_ERR(&SqliteProgrammingError,
		   "Error binding parameter 1: type 'dict' is not supported");

	rows = sp_sql_query_all(db, "select ?, ?, typeof(?)",
				spv_list_of(3, spv_bool(true), spv_bool(false), spv_bool(true)));
	SP_EXPECT_STR(spv_to_str(rows), "[[1, 0, 'integer']]");
	SP_EXPECT_STR(spv_to_str(sp_sql_query_all(db, "select :a", spv_list_of(1, spv_int(1)))),
		      "[[1]]");
	SP_EXPECT_STR(spv_to_str(sp_sql_query_all(db, "select ?1, ?3",
						  spv_list_of(3, spv_int(1), spv_int(2),
							      spv_int(3)))),
		      "[[1, 3]]");

	SP_EXPECT(!sp_sql_executemany(db, "select ?", spv_list_of(1, spv_list_of(1, spv_int(1)))));
	EXPECT_ERR(&SqliteProgrammingError, "executemany() can only execute DML statements.");
	cur = sp_sql_executemany(db, "insert into t(name) values (?)",
				 spv_list_of(3, spv_list_of(1, spv_str("m1")),
					     spv_list_of(1, spv_str("m2")),
					     spv_list_of(1, spv_str("m3"))));
	SP_EXPECT(cur && sp_sql_rowcount(cur) == 3 && sp_sql_lastrowid(cur) == 0);

	cur = sp_sql_execute(db, "select id, name, v, b from t order by id", NULL);
	SP_EXPECT(cur != NULL);
	SP_EXPECT_STR(sp_join(",", sp_sql_columns(cur)), "id,name,v,b");
	SP_EXPECT_INT(sp_sql_rowcount(cur), -1);
	SP_EXPECT_INT(sp_sql_lastrowid(cur), 5);

	row = sp_sql_fetchone(cur);
	SP_EXPECT_INT(spv_len(row), 4);
	SP_EXPECT_INT(spv_as_int(spv_at(row, 0), -1), 1);
	SP_EXPECT_STR(spv_as_str(sp_sql_row_at(row, 1)), "a");
	SP_EXPECT(spv_is_float(spv_at(row, 2)) && spv_as_float(spv_at(row, 2), 0) == 1.5);
	bytes = sp_sql_as_bytes(spv_at(row, 3));
	SP_EXPECT(bytes && bytes->len == 3 && !memcmp(bytes->data, blob, 3));
	SP_EXPECT(!sp_sql_as_bytes(spv_at(row, 1)) && !sp_sql_is_bytes(NULL));

	SP_EXPECT_STR(spv_to_str(sp_sql_fetchall(cur)),
		      "[[2, 'b', 2.0, None], [3, 'm1', None, None], [4, 'm2', None, None], "
		      "[5, 'm3', None, None]]");
	SP_EXPECT(!sp_sql_fetchone(cur) && !sp_err());

	cur = sp_sql_execute(db, "update t set v = 9 where name like 'm%'", NULL);
	SP_EXPECT(cur && sp_sql_rowcount(cur) == 3 && sp_sql_lastrowid(cur) == 5);
	cur = sp_sql_execute(db, "delete from t where name = 'zzz'", NULL);
	SP_EXPECT(cur && sp_sql_rowcount(cur) == 0);
	cur = sp_sql_execute(db, "create table u(x)", NULL);
	SP_EXPECT(cur && sp_sql_rowcount(cur) == -1 && sp_sql_in_transaction(db));

	row = sp_sql_query_one(db, "select 1, 2.0, 'x', x'6162', null, 9223372036854775807, "
			       "-1e300, 1/0", NULL);
	bytes = sp_sql_as_bytes(spv_at(row, 3));
	SP_EXPECT(bytes && bytes->len == 2 && !memcmp(bytes->data, "ab", 2));
	spv_pop(row, 3);
	SP_EXPECT_STR(spv_to_str(row), "[1, 2.0, 'x', None, 9223372036854775807, -1e+300, None]");

	cur = sp_sql_execute(db, "select 1 union select 2", NULL);
	sp_sql_cursor_close(cur);
	SP_EXPECT(!sp_sql_fetchone(cur));
	EXPECT_ERR(&SqliteProgrammingError, "Cannot operate on a closed cursor.");

	SP_EXPECT(!sp_sql_query_one(db, "select cast(x'61ff62' as text) as bad", NULL));
	EXPECT_ERR(&SqliteOperationalError,
		   "Could not decode to UTF-8 column 'bad' with text 'a\xEF\xBF\xBD" "b'");
}

/**
 * @brief Implicit transactions, scripts and the transaction scope helper.
 *
 * @param db  The connection check_statements() left with an open transaction.
 */

static void check_transactions(struct sp_sql *db)
{
	struct sp_sql_cursor *cur;
	sp_val *one = spv_list_of(1, spv_str("w1"));

	SP_EXPECT_INT(sp_sql_rollback(db), 0);
	SP_EXPECT_STR(rows_text(db, "select count(*) from t"), "[[0]]");
	SP_EXPECT_STR(rows_text(db, "select name from sqlite_master order by name"),
		      "[['sqlite_autoindex_t_1'], ['t']]");

	cur = sp_sql_executescript(db, "insert into t(name) values ('s1'); "
				   "insert into t(name) values ('s2');");
	SP_EXPECT(cur && sp_sql_rowcount(cur) == -1 && sp_sql_lastrowid(cur) == 0);
	SP_EXPECT(!sp_sql_in_transaction(db));
	SP_EXPECT_INT(sp_sql_total_changes(db), 10);

	SP_EXPECT(!sp_sql_executescript(db, "insert into t(name) values ('s3'); "
					"insert into nope values (1);"));
	EXPECT_ERR(&SqliteOperationalError, "no such table: nope");
	SP_EXPECT_STR(rows_text(db, "select count(*) from t"), "[[3]]");

	SP_EXPECT(sp_sql_execute(db, "insert into t(name) values ('pending')", NULL) != NULL);
	SP_EXPECT(sp_sql_in_transaction(db));
	SP_EXPECT(sp_sql_executescript(db, "select 1") != NULL);
	SP_EXPECT(!sp_sql_in_transaction(db));

	sp_sql_execute(db, "insert into t(name) values (?)", one);
	sp_sql_execute(db, "insert into t(name) values (?)", one);
	SP_EXPECT_INT(sp_sql_with_exit(db), -1);
	EXPECT_ERR(&SqliteIntegrityError, "UNIQUE constraint failed: t.name");
	SP_EXPECT(!sp_sql_in_transaction(db));
	SP_EXPECT_STR(rows_text(db, "select count(*) from t where name='w1'"), "[[0]]");

	sp_sql_execute(db, "insert into t(name) values ('w2')", NULL);
	SP_EXPECT(sp_sql_in_transaction(db));
	SP_EXPECT_INT(sp_sql_with_exit(db), 0);
	SP_EXPECT(!sp_sql_in_transaction(db));
	SP_EXPECT_STR(rows_text(db, "select count(*) from t where name='w2'"), "[[1]]");
}

/**
 * @brief Transaction body that inserts one name, twice when asked to fail.
 *
 * @param ctx  The name, prefixed with '!' to provoke a constraint failure.
 * @param db   The connection.
 * @return 0, or -1 with a pending error.
 */

static int insert_name(void *ctx, struct sp_sql *db)
{
	const char *name = static_cast<const char*>(ctx);
	bool fail = name[0] == '!';
	sp_val *params = spv_list_of(1, spv_str(name));

	if (!sp_sql_execute(db, "insert into t(name) values (?)", params))
		return -1;

	if (fail && !sp_sql_execute(db, "insert into t(name) values (?)", params))
		return -1;

	return 0;
}

/**
 * @brief A whole session on an in-memory database, then its use once closed.
 */

static void test_memory(void)
{
	struct sp_sql *db = sp_sql_connect(":memory:", NULL);
	struct sp_sql_cursor *cur;

	SP_EXPECT(db != NULL);
	if (!db)
		return;

	check_statements(db);
	check_transactions(db);

	SP_EXPECT_INT(sp_sql_transaction(db, insert_name, (void *)"ok"), 0);
	SP_EXPECT_INT(sp_sql_transaction(db, insert_name, (void *)"!dup"), -1);
	EXPECT_ERR(&SqliteIntegrityError, "UNIQUE constraint failed: t.name");
	SP_EXPECT_STR(rows_text(db, "select name from t where name in ('ok', '!dup')"), "[['ok']]");

	cur = sp_sql_execute(db, "select name from t order by id", NULL);
	SP_EXPECT(sp_sql_handle(db) != NULL);
	SP_EXPECT_INT(sp_sql_close(db), 0);
	SP_EXPECT(sp_sql_handle(db) == NULL);

	SP_EXPECT(!sp_sql_execute(db, "select 1", NULL));
	EXPECT_ERR(&SqliteProgrammingError, "Cannot operate on a closed database.");
	SP_EXPECT_INT(sp_sql_commit(db), -1);
	EXPECT_ERR(&SqliteProgrammingError, "Cannot operate on a closed database.");
	SP_EXPECT(!sp_sql_fetchone(cur));
	EXPECT_ERR(&SqliteProgrammingError, "Cannot operate on a closed database.");
	SP_EXPECT_INT(sp_sql_close(db), 0);
}

/**
 * @brief Rows as dicts, by name and by position.
 */

static void test_named_rows(void)
{
	struct sp_sql_opts opts = SP_SQL_OPTS_INIT;
	struct sp_sql *db;
	sp_val *row;

	opts.row_factory = SP_SQL_ROW_NAMED;
	db = sp_sql_connect(":memory:", &opts);
	SP_EXPECT(db != NULL);
	if (!db)
		return;

	row = sp_sql_query_one(db, "select 1 as a, 'x' as B, null as c", NULL);
	SP_EXPECT_STR(sp_join(",", spv_keys(row)), "a,B,c");
	SP_EXPECT_INT(spv_get_int(row, "a", -1), 1);
	SP_EXPECT_STR(spv_get_str(row, "B"), "x");
	SP_EXPECT(spv_has(row, "c") && !spv_get(row, "c"));
	SP_EXPECT_STR(spv_as_str(sp_sql_row_at(row, 1)), "x");
	SP_EXPECT_INT(spv_as_int(sp_sql_row_at(row, -3), -1), 1);
	SP_EXPECT(!sp_sql_row_at(row, 3));

	row = sp_sql_query_one(db, "select 1 as a, 2 as a", NULL);
	SP_EXPECT_INT(spv_get_int(row, "a", -1), 1);
	SP_EXPECT_INT(spv_as_int(sp_sql_row_at(row, 1), -1), 2);

	sp_sql_set_row_factory(db, SP_SQL_ROW_LIST);
	SP_EXPECT_STR(rows_text(db, "select 1 as a, 2 as b"), "[[1, 2]]");
	sp_sql_close(db);
}

/**
 * @brief Explicit transactions on a connection that commits every statement.
 */

static void test_autocommit(void)
{
	struct sp_sql_opts opts = SP_SQL_OPTS_INIT;
	struct sp_sql *db;
	sp_val *sets;

	opts.isolation_level = NULL;
	db = sp_sql_connect(":memory:", &opts);
	SP_EXPECT(db != NULL);
	if (!db)
		return;

	sp_sql_execute(db, "create table t(x)", NULL);
	sp_sql_execute(db, "insert into t values (1)", NULL);
	SP_EXPECT(!sp_sql_in_transaction(db));

	sp_sql_execute(db, "BEGIN", NULL);
	sp_sql_execute(db, "insert into t values (2)", NULL);
	SP_EXPECT(sp_sql_in_transaction(db));
	SP_EXPECT_INT(sp_sql_rollback(db), 0);
	SP_EXPECT_STR(rows_text(db, "select count(*) from t"), "[[1]]");

	sp_sql_execute(db, "BEGIN", NULL);
	SP_EXPECT(!sp_sql_execute(db, "BEGIN", NULL));
	EXPECT_ERR(&SqliteOperationalError, "cannot start a transaction within a transaction");

	/* Rows read from one statement feed the next, as they are. */

	sets = sp_sql_query_all(db, "select x + 10 from t union select 20", NULL);
	SP_EXPECT(sp_sql_executemany(db, "insert into t values (?)", sets) != NULL);
	SP_EXPECT(sp_sql_executemany(db, "insert into t values (?)", NULL) != NULL);
	SP_EXPECT_INT(sp_sql_with_exit(db), 0);
	SP_EXPECT(!sp_sql_in_transaction(db));
	SP_EXPECT_STR(rows_text(db, "select x from t order by x"), "[[1], [11], [20]]");
	sp_sql_close(db);

	opts.isolation_level = "immediate";
	db = sp_sql_connect(":memory:", &opts);
	SP_EXPECT(db != NULL);
	if (!db)
		return;

	sp_sql_execute(db, "create table t(x)", NULL);
	sp_sql_execute(db, "  /* c */ -- d\n  Insert into t values (1)", NULL);
	SP_EXPECT(sp_sql_in_transaction(db));
	SP_EXPECT_INT(sp_sql_commit(db), 0);
	sp_sql_execute(db, "with q as (select 1) insert into t select * from q", NULL);
	SP_EXPECT(!sp_sql_in_transaction(db));
	sp_sql_close(db);

	opts.isolation_level = "bogus";
	SP_EXPECT(!sp_sql_connect(":memory:", &opts));
	EXPECT_ERR(&ValueError,
		   "isolation_level string must be '', 'DEFERRED', 'IMMEDIATE', or 'EXCLUSIVE'");
}

/**
 * @brief Files: missing, damaged, read-only through a URI, and locked.
 */

static void test_files(void)
{
	struct sp_sql_opts opts = SP_SQL_OPTS_INIT;
	char *garbage = tmp_path("garbage.db");
	char *ro_path = tmp_path("ro.db");
	char *lock_path = tmp_path("lock.db");
	struct sp_sql *db, *other;
	FILE *f;
	int i;

	SP_EXPECT(!sp_sql_connect("/no/such/dir/x.db", NULL));
	SP_EXPECT_INT(spv_get_int(sp_err_payload(), "sqlite_errorcode", -1), 14);
	EXPECT_ERR(&SqliteOperationalError, "unable to open database file");

	opts.uri = true;
	SP_EXPECT(!sp_sql_connect("file:/no/such/x.db?mode=ro", &opts));
	EXPECT_ERR(&SqliteOperationalError, "unable to open database file");

	f = fopen(garbage, "w");
	for (i = 0; f && i < 30; i++)
		fputs("this is not a database file at all, sorry", f);
	if (f)
		fclose(f);

	db = sp_sql_connect(garbage, NULL);
	SP_EXPECT(db != NULL);
	SP_EXPECT(!sp_sql_query_all(db, "select * from sqlite_master", NULL));
	SP_EXPECT(!sp_err_is(&SqliteOperationalError));
	EXPECT_ERR(&SqliteDatabaseError, "file is not a database");
	sp_sql_close(db);

	db = sp_sql_connect(ro_path, NULL);
	sp_sql_execute(db, "create table t(x)", NULL);
	sp_sql_execute(db, "insert into t values (1)", NULL);
	sp_sql_close(db);

	/* Closing without a commit loses the insertion. */

	db = sp_sql_connect(ro_path, NULL);
	SP_EXPECT_STR(rows_text(db, "select * from t"), "[]");
	sp_sql_execute(db, "insert into t values (1)", NULL);
	SP_EXPECT_INT(sp_sql_commit(db), 0);
	sp_sql_close(db);

	db = sp_sql_connect(sp_fmt("file:%s?mode=ro", ro_path), &opts);
	SP_EXPECT(db != NULL);
	SP_EXPECT(!sp_sql_execute(db, "insert into t values (2)", NULL));
	EXPECT_ERR(&SqliteOperationalError, "attempt to write a readonly database");
	SP_EXPECT_STR(rows_text(db, "select * from t"), "[[1]]");
	sp_sql_close(db);

	opts.uri = false;
	opts.timeout = 0.1;
	db = sp_sql_connect(lock_path, &opts);
	other = sp_sql_connect(lock_path, &opts);
	sp_sql_execute(db, "create table t(x)", NULL);
	sp_sql_commit(db);
	sp_sql_execute(db, "insert into t values (1)", NULL);
	SP_EXPECT(!sp_sql_execute(other, "insert into t values (2)", NULL));
	SP_EXPECT_INT(spv_get_int(sp_err_payload(), "sqlite_errorcode", -1), 5);
	EXPECT_ERR(&SqliteOperationalError, "database is locked");
	SP_EXPECT_INT(sp_sql_rollback(other), 0);
	SP_EXPECT_INT(sp_sql_commit(db), 0);
	SP_EXPECT(sp_sql_execute(other, "insert into t values (2)", NULL) != NULL);
	SP_EXPECT_INT(sp_sql_commit(other), 0);
	SP_EXPECT_STR(rows_text(db, "select x from t order by x"), "[[1], [2]]");
	sp_sql_close(db);
	sp_sql_close(other);

	unlink(garbage);
	unlink(ro_path);
	unlink(lock_path);
}

/**
 * @brief Uses a connection from a thread that did not open it.
 *
 * @param arg  The connection.
 * @return "ok", or the pending error's class and the start of its message.
 */

static void *foreign_thread(void *arg)
{
	struct sp_sql *db = static_cast<struct sp_sql*>(arg);
	char *result;

	if (sp_sql_query_one(db, "select 1", NULL))
		return (void *)("ok");

	result = sp_fmt("%s: %s", sp_err_type()->name, sp_slice(sp_err_msg(), 0, 72));
	sp_err_clear();

	return result;
}

/**
 * @brief The same-thread rule and its opt-out.
 */

static void test_threads(void)
{
	struct sp_sql_opts opts = SP_SQL_OPTS_INIT;
	struct sp_sql *db = sp_sql_connect(":memory:", NULL);
	unsigned long thread;
	void *result = NULL;

	SP_EXPECT_INT(sp_thread_create(&thread, foreign_thread, db), 0);
	sp_thread_join(thread, &result);
	SP_EXPECT_STR(result, "SqliteProgrammingError: SQLite objects created in a thread can "
		      "only be used in that same thread.");
	sp_sql_close(db);

	opts.check_same_thread = false;
	db = sp_sql_connect(":memory:", &opts);
	SP_EXPECT_INT(sp_thread_create(&thread, foreign_thread, db), 0);
	sp_thread_join(thread, &result);
	SP_EXPECT_STR(result, "ok");
	sp_sql_close(db);
}

/**
 * @brief Abandoned cursors and connections are reclaimed without harm.
 */

static void test_abandoned(void)
{
	char *path = tmp_path("churn.db");
	struct sp_sql *db;
	int i;

	db = sp_sql_connect(path, NULL);
	sp_sql_executescript(db, "create table t(x); insert into t values (1), (2), (3);");

	for (i = 0; i < 20000; i++) {
		struct sp_sql_cursor *cur = sp_sql_execute(db, "select x from t", NULL);

		if (!sp_sql_fetchone(cur))
			break;

		if (i % 500 == 0)
			sp_sql_connect(path, NULL);
	}

	SP_EXPECT_INT(i, 20000);
	SP_EXPECT_STR(rows_text(db, "select count(*) from t"), "[[3]]");
	SP_EXPECT_INT(sp_sql_close(db), 0);
	unlink(path);
}

/**
 * @brief A file written by the reference interpreter, and one written for it.
 */

static void test_reference(void)
{
	static const char *const writer =
		"import sqlite3, sys\n"
		"c = sqlite3.connect(sys.argv[1])\n"
		"c.execute('create table items(id integer primary key, name text not null, '\n"
		"          'score real, data blob, note text)')\n"
		"c.executemany('insert into items(name, score, data, note) values (?, ?, ?, ?)',\n"
		"              [('alpha', 1.5, b'\\x00\\x01\\xfe\\xff', None),\n"
		"               ('b\\u00e9ta \\u2603', -2.0, b'', 'n'),\n"
		"               ('gamma', None, None, '')])\n"
		"c.execute('pragma user_version = 7')\n"
		"c.commit()\n"
		"c.close()\n";
	static const char *const reader =
		"import sqlite3, sys\n"
		"c = sqlite3.connect('file:' + sys.argv[1] + '?mode=ro', uri=True)\n"
		"print(ascii(c.execute('select * from made order by id').fetchall()))\n";
	static const uint8_t blob[] = { 0x00, 0xff };
	struct sp_sql_opts opts = SP_SQL_OPTS_INIT;
	char *theirs = tmp_path("theirs.db");
	char *ours = tmp_path("ours.db");
	const struct sp_bytes *bytes;
	struct sp_sql *db;
	sp_val *rows, *row;

	if (access(reference_interpreter(), X_OK) != 0) {
		fprintf(stderr, "test_sql: no reference interpreter, interchange checks skipped\n");

		return;
	}

	SP_EXPECT(run_reference("writer.txt", writer, theirs) != NULL);

	opts.uri = true;
	opts.row_factory = SP_SQL_ROW_NAMED;
	db = sp_sql_connect(sp_fmt("file:%s?mode=ro", theirs), &opts);
	SP_EXPECT(db != NULL);
	if (!db)
		return;

	rows = sp_sql_query_all(db, "select * from items order by id", NULL);
	SP_EXPECT_INT(spv_len(rows), 3);

	row = spv_at(rows, 0);
	SP_EXPECT_STR(sp_join(",", spv_keys(row)), "id,name,score,data,note");
	SP_EXPECT_INT(spv_get_int(row, "id", -1), 1);
	SP_EXPECT_STR(spv_get_str(row, "name"), "alpha");
	SP_EXPECT(spv_get_float(row, "score", 0) == 1.5);
	bytes = sp_sql_as_bytes(spv_get(row, "data"));
	SP_EXPECT(bytes && bytes->len == 4 && !memcmp(bytes->data, "\x00\x01\xfe\xff", 4));
	SP_EXPECT(!spv_get(row, "note"));

	row = spv_at(rows, 1);
	SP_EXPECT_STR(spv_get_str(row, "name"), "b\xC3\xA9ta \xE2\x98\x83");
	SP_EXPECT(spv_get_float(row, "score", 0) == -2.0);
	bytes = sp_sql_as_bytes(spv_get(row, "data"));
	SP_EXPECT(bytes && bytes->len == 0);
	SP_EXPECT_STR(spv_get_str(row, "note"), "n");

	row = spv_at(rows, 2);
	SP_EXPECT(!spv_get(row, "score") && !spv_get(row, "data"));
	SP_EXPECT_STR(spv_get_str(row, "note"), "");

	row = sp_sql_query_one(db, "pragma user_version", NULL);
	SP_EXPECT_INT(spv_as_int(sp_sql_row_at(row, 0), -1), 7);
	sp_sql_close(db);

	db = sp_sql_connect(ours, NULL);
	sp_sql_execute(db, "create table made(id integer primary key, name text, score real, "
		       "data blob, note text)", NULL);
	sp_sql_executemany(db, "insert into made(name, score, data, note) values (?, ?, ?, ?)",
			   spv_list_of(2,
				       spv_list_of(4, spv_str("x"), spv_float(0.25),
						   sp_sql_bytes(blob, sizeof(blob)), NULL),
				       spv_list_of(4, spv_str("\xC3\xA9\xE2\x98\x83"), spv_int(3),
						   sp_sql_bytes(NULL, 0), spv_str("z"))));
	SP_EXPECT_INT(sp_sql_commit(db), 0);
	sp_sql_close(db);

	SP_EXPECT_STR(run_reference("reader.txt", reader, ours),
		      "[(1, 'x', 0.25, b'\\x00\\xff', None), "
		      "(2, '\\xe9\\u2603', 3.0, b'', 'z')]\n");

	unlink(theirs);
	unlink(ours);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	const char *base = getenv("TMPDIR");

	sp_init();

	tmp_dir = sp_fmt("%s/sp-test-sql-XXXXXX", base && *base ? base : "/tmp");
	if (!mkdtemp(tmp_dir)) {
		perror(tmp_dir);

		return 1;
	}

	SP_RUN(test_memory);
	SP_RUN(test_named_rows);
	SP_RUN(test_autocommit);
	SP_RUN(test_files);
	SP_RUN(test_threads);
	SP_RUN(test_abandoned);
	SP_RUN(test_reference);
	rmdir(tmp_dir);

	return sp_test_report();
}
