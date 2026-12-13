/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Small deterministic benchmark fixtures.
 *
 * Each code fixture is a small C project: sources and headers at the top of
 * the tree, its own tests under tests/, and a Makefile whose `test` target
 * builds and runs them (into .build/, which the scorer ignores). The oracle
 * tests that judge a run are C files held by the task, never by the fixture.
 *
 * Fixtures are created in a caller-owned temporary directory. Nothing in this
 * module writes to the source checkout or assumes a particular model or
 * provider.
 */

#ifndef BENCHMARKS_TASKS_H
#define BENCHMARKS_TASKS_H

#include <common/sp.h>
#include <client/state/memory_store.h>

/**
 * @brief One memory supplied to the run, outside the workspace it can edit.
 */

struct memory_fixture {
	const char *content;
	enum memory_scope scope;  /**< Default MEMORY_SCOPE_PROJECT. */
	bool supersedes_previous; /**< Replaces the memory listed just before it. */
};

/**
 * @brief Builds a project-scoped memory that supersedes nothing.
 *
 * @param content  Text of the memory.
 * @return The new fixture.
 */

struct memory_fixture *memory_fixture_new(const char *content);

/**
 * @brief One benchmark task: its objective, its fixture and its oracles.
 *
 * An expectation, wherever one appears below, is either a str or a list of
 * alternative spellings: see tasks_fragments(). Immutable once in the table.
 */

struct benchmark_task {
	const char *task_id;
	const char *task_class;
	const char *objective;          /**< What the model is asked, verbatim. */
	sp_val *files;                  /**< Dict, relative path -> content: the fixture. */
	sp_val *expected;               /**< Dict, relative path -> expectation the file
					 *   must contain. Default empty. */
	struct sp_strv *forbidden_paths; /**< Files the run must leave unchanged. */
	struct sp_strv *tags;
	struct sp_strv *required_reads; /**< Files the trace must show as read. */
	sp_val *acceptance;             /**< Dict, test file name -> source: the oracle
					 *   tests. Held here and never written into the
					 *   fixture; the fixture's own tests stay in
					 *   `files`, where the model can change them and
					 *   where they therefore decide nothing. */
	sp_val *forbidden_content;      /**< Dict, relative path -> expectation the file
					 *   must not contain. */
	struct sp_vec *memories;        /**< struct memory_fixture *. */
	sp_val *expected_answer;        /**< List of expectations the final answer must
					 *   contain, matched without regard to case: for
					 *   a task that only reports, reading the right
					 *   files is not answering correctly. */
	sp_val *forbidden_answer;       /**< List of expectations it must not contain. */
	bool requires_agent_verification; /**< Set where the objective says to run or
					 *   test what it changed: the run must then show
					 *   a verification of its own that covers the
					 *   change. Default false. */
};

/**
 * @brief Builds a task with no oracle, no tag and no memory.
 *
 * @param task_id     Identifier, unique in the suite.
 * @param task_class  Class the task is reported under.
 * @param objective   What the model is asked.
 * @param files       Dict, relative path -> content. Kept, not duplicated.
 * @return The new task, every other field at its empty default.
 */

struct benchmark_task *benchmark_task_new(const char *task_id, const char *task_class,
					  const char *objective, sp_val *files);

/**
 * @brief Names the kinds of evidence that can decide a task, in fixture terms.
 *
 * @param self  The task.
 * @return Those declared among "expected", "forbidden_content",
 *         "required_reads", "acceptance", "expected_answer",
 *         "forbidden_answer" and "agent_verification", in that order.
 */

struct sp_strv *benchmark_task_oracles(const struct benchmark_task *self);

/**
 * @brief Gives the alternative spellings one content expectation accepts.
 *
 * A single string is one fragment; a list is a set of alternatives, any one
 * of which satisfies an expected entry and all of which must be absent for a
 * forbidden one. An answer written into a file may honestly be spelled in
 * several ways, while a code fragment may not be spelled freely at all.
 *
 * @param expectation  A str, or a list whose items are converted to str.
 * @return The fragments, in order.
 */

struct sp_strv *tasks_fragments(const sp_val *expectation);

/**
 * @brief Writes one fixture test program, in a form the harness can actually run.
 *
 * Every code fixture is a small C project with a Makefile whose `test` target
 * builds each tests/test_*.c with the sources at the top of the tree and runs
 * it, so that the obvious allowlisted command, `make test`, verifies the
 * fixture. The program defines a CHECK() macro that reports a failed check
 * on stderr and counts it, runs its one test function, prints "OK" or
 * "FAILED (failures=N)" and exits non-zero on any failure.
 *
 * @param includes  Include lines the test needs; may be "".
 * @param name      Name of the test function.
 * @param body      Its statements, already indented by one tab.
 * @return The source text of the file.
 */

char *tasks_test_case(const char *includes, const char *name, const char *body);

/**
 * @brief Oracle test of the tasks that repair `add`.
 *
 * The oracle tests are never written into a fixture: the model cannot read
 * them, run them, or make them pass by editing them. Each states the
 * requirement, which is why several check more than the fixture's own test.
 * An oracle is a C file of `void test*(void)` functions using the CHECK()
 * macro of ACCEPTANCE_CHILD_HEADER; benchmarks/acceptance_child compiles it
 * with the workspace sources and runs each function.
 */

#define TASKS_ADD_ORACLE                                \
	"#include \"spear_acceptance.h\"\n"              \
	"#include \"main.h\"\n"                          \
	"\n"                                            \
	"void test_add_returns_the_sum(void)\n"         \
	"{\n"                                           \
	"\tCHECK(add(2, 3) == 5);\n"                    \
	"\tCHECK(add(-1, 1) == 0);\n"                   \
	"}\n"

/**
 * @brief Oracle test of the tasks that repair `greet`.
 */

#define TASKS_GREET_ORACLE                                      \
	"#include <string.h>\n"                                 \
	"\n"                                                    \
	"#include \"spear_acceptance.h\"\n"                      \
	"#include \"greet.h\"\n"                                 \
	"\n"                                                    \
	"void test_greeting(void)\n"                            \
	"{\n"                                                   \
	"\tCHECK(strcmp(greet(\"A\"), \"Hello A\") == 0);\n"    \
	"\tCHECK(strcmp(greet(\"Bo\"), \"Hello Bo\") == 0);\n"  \
	"}\n"

/**
 * @brief Gives the whole suite, in its fixed order.
 *
 * @return The shared table (struct benchmark_task *); not to be modified.
 */

const struct sp_vec *tasks_tasks(void);

/**
 * @brief Selects tasks by identifier.
 *
 * @param task_ids  Identifiers wanted; NULL or empty selects the whole suite.
 * @return The matching tasks (struct benchmark_task *), in suite order; an
 *         unknown identifier selects nothing.
 */

const struct sp_vec *tasks_get_tasks(const struct sp_strv *task_ids);

/**
 * @brief Identifies everything that decides a task's outcome.
 *
 * The oracles are part of it, not just the files: two runs scored against
 * different expectations are not comparable.
 *
 * @param task  The task.
 * @return Sixteen hexadecimal digits: the start of the SHA-256 of the task's
 *         files, oracles and memories serialised as JSON with sorted keys.
 */

char *tasks_fixture_version(const struct benchmark_task *task);

/**
 * @brief Writes a task's memories to a store outside the workspace.
 *
 * Inside it, the model would simply read the file and the task would measure
 * nothing but a text search. The runner points the child at this path
 * instead, so the memories arrive the way real ones do: selected, scoped, and
 * with the superseded one already filtered out.
 *
 * @param task  The task; its memories are added in order, as user memories.
 * @param path  File of the memory store to create.
 * @return The number of memories written; -1 with a pending error on failure.
 * @exception MemoryStoreError when the store refuses a memory.
 * @exception OSError when the file cannot be written.
 */

int64_t tasks_create_memory_fixture(const struct benchmark_task *task, const char *path);

/**
 * @brief Writes a task's files under a directory.
 *
 * @param task  The task.
 * @param root  Directory to populate; created when missing, parents included.
 * @return Dict, relative path -> SHA-256 of the content written, in
 *         hexadecimal; NULL with a pending error on failure.
 * @exception OSError when a directory or a file cannot be written.
 */

sp_val *tasks_create_fixture(const struct benchmark_task *task, const char *root);

/**
 * @brief Lists the files that depart from an initial state.
 *
 * A file is listed when it is new, differs from its initial digest, or no
 * longer exists. Version-control data is not walked. The scorer computes the
 * changed files on its own and does not go through this.
 *
 * @param root     Directory to walk.
 * @param initial  Dict, relative path -> SHA-256 in hexadecimal, as
 *                 tasks_create_fixture() returns.
 * @return The relative paths, sorted and without duplicates; NULL with a
 *         pending error on failure.
 * @exception OSError when a file cannot be read.
 */

struct sp_strv *tasks_changed_files(const char *root, const sp_val *initial);

#endif
