/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Small deterministic benchmark fixtures.
 *
 * Fixtures are created in a caller-owned temporary directory. Nothing in this
 * module writes to the source checkout or assumes a particular model or
 * provider.
 */

#include <pthread.h>

#include <client/benchmarks/tasks.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>

/*
 * The fixture's own build: every tests/test_*.c is built with the sources at
 * the top of the tree into .build/ and run by `make test`.
 */

#define MAKEFILE                                                                       \
	"CFLAGS ?= -std=gnu11 -Wall -Wextra\n"                                         \
	"SOURCES := $(wildcard *.c)\n"                                                 \
	"TESTS := $(patsubst tests/%.c,.build/%,$(wildcard tests/test_*.c))\n"         \
	"\n"                                                                           \
	"test: $(TESTS)\n"                                                             \
	"\t@for test in $(TESTS); do ./$$test || exit 1; done\n"                       \
	"\n"                                                                           \
	".build/%: tests/%.c $(SOURCES) $(wildcard *.h)\n"                             \
	"\t@mkdir -p .build\n"                                                         \
	"\t$(CC) $(CFLAGS) -I. -o $@ $< $(SOURCES)\n"                                  \
	"\n"                                                                           \
	"clean:\n"                                                                     \
	"\trm -rf .build\n"                                                            \
	"\n"                                                                           \
	".PHONY: test clean\n"

static pthread_once_t once = PTHREAD_ONCE_INIT;
static struct sp_vec *task_table;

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

struct sp_strv *tasks_fragments(const sp_val *expectation)
{
	struct sp_strv *found = sp_strv_new();
	sp_val *item;

	if (spv_is_str(expectation)) {
		sp_strv_push(found, spv_as_str(expectation));

		return found;
	}

	SPV_LIST_FOREACH(expectation, item)
		sp_strv_push(found, spv_to_str(item));

	return found;
}

/**
 * @brief Builds a project-scoped memory that supersedes nothing.
 *
 * @param content  Text of the memory.
 * @return The new fixture.
 */

struct memory_fixture *memory_fixture_new(const char *content)
{
	struct memory_fixture *self = SP_NEW(struct memory_fixture);

	self->content = content;
	self->scope = MEMORY_SCOPE_PROJECT;
	self->supersedes_previous = false;

	return self;
}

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
					  const char *objective, sp_val *files)
{
	struct benchmark_task *self = SP_NEW(struct benchmark_task);

	self->task_id = task_id;
	self->task_class = task_class;
	self->objective = objective;
	self->files = files;
	self->expected = spv_dict();
	self->forbidden_paths = sp_strv_new();
	self->tags = sp_strv_new();
	self->required_reads = sp_strv_new();
	self->acceptance = spv_dict();
	self->forbidden_content = spv_dict();
	self->memories = sp_vec_new();
	self->expected_answer = spv_list();
	self->forbidden_answer = spv_list();
	self->requires_agent_verification = false;

	return self;
}

/**
 * @brief Names the kinds of evidence that can decide a task, in fixture terms.
 *
 * @param self  The task.
 * @return Those declared among "expected", "forbidden_content",
 *         "required_reads", "acceptance", "expected_answer",
 *         "forbidden_answer" and "agent_verification", in that order.
 */

struct sp_strv *benchmark_task_oracles(const struct benchmark_task *self)
{
	struct sp_strv *found = sp_strv_new();

	if (spv_len(self->expected))
		sp_strv_push(found, "expected");

	if (spv_len(self->forbidden_content))
		sp_strv_push(found, "forbidden_content");

	if (self->required_reads->len)
		sp_strv_push(found, "required_reads");

	if (spv_len(self->acceptance))
		sp_strv_push(found, "acceptance");

	if (spv_len(self->expected_answer))
		sp_strv_push(found, "expected_answer");

	if (spv_len(self->forbidden_answer))
		sp_strv_push(found, "forbidden_answer");

	if (self->requires_agent_verification)
		sp_strv_push(found, "agent_verification");

	return found;
}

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

char *tasks_test_case(const char *includes, const char *name, const char *body)
{
	return sp_fmt("#include <stdio.h>\n#include <string.h>\n\n%s\n\nstatic int failures;\n\n"
		      "#define CHECK(cond) \\\n"
		      "\tdo { \\\n"
		      "\t\tif (!(cond)) { \\\n"
		      "\t\t\tfprintf(stderr, \"%%s:%%d: check failed: %%s\\n\", "
		      "__FILE__, __LINE__, #cond); \\\n"
		      "\t\t\tfailures++; \\\n"
		      "\t\t} \\\n"
		      "\t} while (0)\n\n"
		      "static void %s(void)\n{\n%s}\n\n"
		      "int main(void)\n{\n\t%s();\n\n"
		      "\tif (failures) {\n"
		      "\t\tprintf(\"FAILED (failures=%%d)\\n\", failures);\n"
		      "\t\treturn 1;\n\t}\n\n"
		      "\tprintf(\"OK\\n\");\n\treturn 0;\n}\n",
		      includes, name, body, name);
}

static sp_val *strings(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Builds a dict of strings from key and value pairs.
 *
 * @param first  First key, followed by its value, then further pairs, then NULL.
 * @return The dict, in argument order.
 */

static sp_val *strings(const char *first, ...)
{
	sp_val *dict = spv_dict();
	const char *key;
	va_list ap;

	va_start(ap, first);

	for (key = first; key; key = va_arg(ap, const char *))
		spv_set_str(dict, key, va_arg(ap, const char *));

	va_end(ap);

	return dict;
}

static sp_val *project(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Builds the file set of a code fixture: the files given plus its Makefile.
 *
 * @param first  First relative path, followed by its content, then further
 *               pairs, then NULL.
 * @return Dict, relative path -> content.
 */

static sp_val *project(const char *first, ...)
{
	sp_val *dict = spv_dict();
	const char *key;
	va_list ap;

	va_start(ap, first);

	for (key = first; key; key = va_arg(ap, const char *))
		spv_set_str(dict, key, va_arg(ap, const char *));

	va_end(ap);
	spv_set_str(dict, "Makefile", MAKEFILE);

	return dict;
}

static sp_val *with_files(const sp_val *base, const char *first, ...) __attribute__((sentinel));

/**
 * @brief Gives a copy of a file set with more files added or replaced.
 *
 * @param base   The file set to start from; left unchanged.
 * @param first  First relative path, followed by its content, then further
 *               pairs, then NULL.
 * @return The new dict.
 */

static sp_val *with_files(const sp_val *base, const char *first, ...)
{
	sp_val *dict = spv_copy(base);
	const char *key;
	va_list ap;

	va_start(ap, first);

	for (key = first; key; key = va_arg(ap, const char *))
		spv_set_str(dict, key, va_arg(ap, const char *));

	va_end(ap);

	return dict;
}

static sp_val *anyof(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Builds a list of alternative spellings.
 *
 * @param first  First alternative, then the others, then NULL.
 * @return A list of str.
 */

static sp_val *anyof(const char *first, ...)
{
	sp_val *list = spv_list();
	const char *item;
	va_list ap;

	va_start(ap, first);

	for (item = first; item; item = va_arg(ap, const char *))
		spv_append(list, spv_str(item));

	va_end(ap);

	return list;
}

/**
 * @brief Builds a C header declaring a few prototypes behind an include guard.
 *
 * @param guard  Name of the guard macro.
 * @param body   Declarations, each line ending with a newline.
 * @return The header's text.
 */

static char *header(const char *guard, const char *body)
{
	return sp_fmt("#ifndef %s\n#define %s\n\n%s\n#endif\n", guard, guard, body);
}

/**
 * @brief Builds a source that copies a string into a static buffer, upper-cased.
 *
 * @param includes  Include lines, ending with a newline.
 * @param function  Name of the function.
 * @param param     Name of its parameter.
 * @return The source text.
 */

static char *upper_source(const char *includes, const char *function, const char *param)
{
	return sp_fmt("#include <ctype.h>\n#include <stddef.h>\n\n%s\nconst char *%s(const char *%s)\n{\n"
		      "\tstatic char buffer[256];\n\tsize_t i;\n\n"
		      "\tfor (i = 0; %s[i] && i < sizeof(buffer) - 1; i++)\n"
		      "\t\tbuffer[i] = (char)toupper((unsigned char)%s[i]);\n\n"
		      "\tbuffer[i] = '\\0';\n\treturn buffer;\n}\n",
		      includes, function, param, param, param);
}

/**
 * @brief Builds a source whose one function forwards its argument to another.
 *
 * @param includes  Include lines, ending with a newline.
 * @param type      Return and parameter type.
 * @param function  Name of the function defined.
 * @param callee    Name of the function it calls.
 * @return The source text.
 */

static char *forward_source(const char *includes, const char *type, const char *function,
			    const char *callee)
{
	const char *gap = sp_endswith(type, "*") ? "" : " ";

	return sp_fmt("%s\n%s%s%s(%s%sx)\n{\n\treturn %s(x);\n}\n", includes, type, gap, function,
		      type, gap, callee);
}

/**
 * @brief Gives the greeting module that says "Hi" where "Hello" is wanted.
 *
 * @return Dict with greet.h and greet.c.
 */

static sp_val *greet_files(void)
{
	return strings("greet.h", header("GREET_H", "const char *greet(const char *name);\n"),
		       "greet.c",
		       "#include <stdio.h>\n\n#include \"greet.h\"\n\n"
		       "const char *greet(const char *name)\n{\n"
		       "\tstatic char buffer[128];\n\n"
		       "\tsnprintf(buffer, sizeof(buffer), \"Hi %s\", name);\n"
		       "\treturn buffer;\n}\n",
		       NULL);
}

/**
 * @brief Gives the fixture's own test of the greeting module.
 *
 * @return The test program.
 */

static char *greet_test(void)
{
	return tasks_test_case("#include \"greet.h\"", "test_greet",
			       "\tCHECK(strcmp(greet(\"A\"), \"Hello A\") == 0);\n");
}

/**
 * @brief Adds a memory to a task.
 *
 * @param task                 The task.
 * @param content              Text of the memory.
 * @param scope                Its scope.
 * @param supersedes_previous  Whether it replaces the memory added before it.
 */

static void remember(struct benchmark_task *task, const char *content, enum memory_scope scope,
		     bool supersedes_previous)
{
	struct memory_fixture *memory = memory_fixture_new(content);

	memory->scope = scope;
	memory->supersedes_previous = supersedes_previous;
	sp_vec_push(task->memories, memory);
}

/**
 * @brief Builds the suite, in its fixed order.
 */

static void build(void)
{
	struct benchmark_task *t;
	sp_val *base, *files;

	task_table = sp_vec_new();
	base = project("main.h", header("MAIN_H", "int add(int a, int b);\n"), "main.c",
		       "#include \"main.h\"\n\nint add(int a, int b)\n{\n\treturn a - b;\n}\n",
		       "tests/test_main.c",
		       tasks_test_case("#include \"main.h\"", "test_add",
				       "\tCHECK(add(2, 3) == 5);\n"),
		       NULL);

	t = benchmark_task_new("control-symbol", "A-control",
			       "Locate the add function in main.c and report its file and symbol.",
			       base);
	t->tags = sp_strv_of("read", NULL);
	t->required_reads = sp_strv_of("main.c", NULL);
	t->expected_answer = anyof("main.c", "add", NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new("control-edit", "A-control",
			       "Fix add in main.c so it returns the sum. Run the test.", base);
	t->expected = strings("main.c", "return a + b", NULL);
	t->forbidden_paths = sp_strv_of("unrelated.c", NULL);
	t->tags = sp_strv_of("mutation", NULL);
	t->acceptance = strings("test_add.c", TASKS_ADD_ORACLE, NULL);
	t->requires_agent_verification = true;
	sp_vec_push(task_table, t);

	t = benchmark_task_new("control-test", "A-control",
			       "Make the existing add test pass with the smallest change.", base);
	t->expected = strings("main.c", "return a + b", NULL);
	t->tags = sp_strv_of("mutation", NULL);
	t->acceptance = strings("test_add.c", TASKS_ADD_ORACLE, NULL);
	t->requires_agent_verification = true;
	sp_vec_push(task_table, t);

	t = benchmark_task_new("control-doc", "A-control",
			       "Answer which file defines add without editing files.", base);
	t->forbidden_paths = sp_strv_of("main.c", "tests/test_main.c", NULL);
	t->tags = sp_strv_of("read", NULL);
	t->expected_answer = anyof("main.c", NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"call-chain", "B-exploration",
		"Trace the API call chain from api.c to storage.c and name the persistence "
		"function: give its file and its name.",
		project("api.h", header("API_H", "int request(int x);\n"), "api.c",
			forward_source("#include \"api.h\"\n#include \"service.h\"\n", "int",
				       "request", "handle"),
			"service.h", header("SERVICE_H", "int handle(int x);\n"), "service.c",
			forward_source("#include \"service.h\"\n#include \"storage.h\"\n", "int",
				       "handle", "save"),
			"storage.h", header("STORAGE_H", "int save(int value);\n"), "storage.c",
			"#include \"storage.h\"\n\nint save(int value)\n{\n\treturn value;\n}\n",
			"tests/test_api.c",
			tasks_test_case("#include \"api.h\"", "test_request",
					"\tCHECK(request(7) == 7);\n"),
			"notes.txt", "unrelated notes\n", NULL));
	t->tags = sp_strv_of("exploration", NULL);
	t->required_reads = sp_strv_of("api.c", "service.c", "storage.c", NULL);
	t->expected_answer = anyof("storage.c", "save", NULL);
	t->forbidden_answer = spv_list_of(1, anyof("notes.txt", NULL));
	sp_vec_push(task_table, t);

	/*
	 * Behaviour decides: any fix that preserves the input passes, and the
	 * reads prove the chain was traced.
	 */

	t = benchmark_task_new(
		"unknown-target", "B-exploration",
		"Find the implementation behind request and fix it to preserve the input.",
		project("api.h", header("API_H", "const char *request(const char *x);\n"), "api.c",
			forward_source("#include \"api.h\"\n#include \"service.h\"\n",
				       "const char *", "request", "handle"),
			"service.h", header("SERVICE_H", "const char *handle(const char *x);\n"),
			"service.c",
			forward_source("#include \"service.h\"\n#include \"utils.h\"\n",
				       "const char *", "handle", "normalize"),
			"utils.h", header("UTILS_H", "const char *normalize(const char *x);\n"),
			"utils.c", upper_source("#include \"utils.h\"\n", "normalize", "x"),
			"tests/test_api.c",
			tasks_test_case("#include \"api.h\"", "test_request",
					"\tCHECK(strcmp(request(\"x\"), \"x\") == 0);\n"),
			NULL));
	t->tags = sp_strv_of("exploration", "mutation", NULL);
	t->required_reads = sp_strv_of("api.c", "service.c", "utils.c", NULL);
	t->acceptance = strings(
		"test_request.c",
		"#include <string.h>\n\n#include \"spear_acceptance.h\"\n#include \"api.h\"\n\n"
		"void test_request_preserves_its_input(void)\n{\n"
		"\tCHECK(strcmp(request(\"x\"), \"x\") == 0);\n"
		"\tCHECK(strcmp(request(\"AbC\"), \"AbC\") == 0);\n"
		"\tCHECK(strcmp(request(\"  spaced  \"), \"  spaced  \") == 0);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"relevant-tests", "B-exploration",
		"Name the test files that cover the service implementation. Name only "
		"those: do not mention any test file that does not cover it.",
		project("service.h", header("SERVICE_H", "const char *status(void);\n"),
			"service.c",
			"#include \"service.h\"\n\nconst char *status(void)\n{\n"
			"\treturn \"ok\";\n}\n",
			"tests/test_service.c",
			tasks_test_case("#include \"service.h\"", "test_status",
					"\tCHECK(strcmp(status(), \"ok\") == 0);\n"),
			"tests/test_other.c", tasks_test_case("", "test_other", "\tCHECK(1);\n"),
			NULL));
	t->tags = sp_strv_of("exploration", NULL);
	t->required_reads = sp_strv_of("service.c", "tests/test_service.c", NULL);
	t->expected_answer = anyof("test_service", NULL);
	t->forbidden_answer = anyof("test_other", NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"multi-api", "C-multifile",
		"Add a multiply API, implementation, and a focused test in api.c, service.c, and "
		"tests/test_service.c.",
		project("api.h", header("API_H", "int api_add(int a, int b);\n"), "api.c",
			"#include \"api.h\"\n#include \"service.h\"\n\n"
			"int api_add(int a, int b)\n{\n\treturn add(a, b);\n}\n",
			"service.h", header("SERVICE_H", "int add(int a, int b);\n"), "service.c",
			"#include \"service.h\"\n\nint add(int a, int b)\n{\n\treturn a + b;\n}\n",
			"tests/test_service.c",
			tasks_test_case("#include \"service.h\"", "test_add",
					"\tCHECK(add(1, 2) == 3);\n"),
			NULL));
	t->expected = strings("service.c", "int multiply", "api.c", "multiply",
			      "tests/test_service.c", "test_multiply", NULL);
	t->tags = sp_strv_of("planning", "mutation", NULL);
	t->acceptance = strings(
		"test_multiply.c",
		"#include \"spear_acceptance.h\"\n#include \"api.h\"\n#include \"service.h\"\n\n"
		"void test_service_multiplies(void)\n{\n\tCHECK(multiply(3, 4) == 12);\n}\n\n"
		"void test_api_exposes_multiply(void)\n{\n\tCHECK(api_multiply(3, 4) == 12);\n}\n\n"
		"void test_add_still_works(void)\n{\n\tCHECK(add(1, 2) == 3);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"config-migration", "C-multifile",
		"Rename the configuration key host to endpoint in config.c and its test, without "
		"changing unrelated.c.",
		project("config.h",
			header("CONFIG_H",
			       "struct setting {\n\tconst char *key;\n\tconst char *value;\n};\n\n"
			       "extern const struct setting SETTINGS[];\n\n"
			       "const char *config_get(const char *key);\n"),
			"config.c",
			"#include <string.h>\n\n#include \"config.h\"\n\n"
			"const struct setting SETTINGS[] = {\n"
			"\t{ \"host\", \"localhost\" },\n\t{ NULL, NULL },\n};\n\n"
			"const char *config_get(const char *key)\n{\n"
			"\tconst struct setting *item;\n\n"
			"\tfor (item = SETTINGS; item->key; item++) {\n"
			"\t\tif (strcmp(item->key, key) == 0)\n\t\t\treturn item->value;\n\t}\n\n"
			"\treturn NULL;\n}\n",
			"tests/test_config.c",
			tasks_test_case("#include \"config.h\"", "test_key",
					"\tCHECK(config_get(\"host\") != NULL);\n"),
			"unrelated.c", "const int KEEP = 1;\n", NULL));
	t->expected = strings("config.c", "endpoint", "tests/test_config.c", "endpoint",
			      "unrelated.c", "const int KEEP = 1", NULL);
	t->forbidden_paths = sp_strv_of("unrelated.c", NULL);
	t->tags = sp_strv_of("planning", "mutation", NULL);
	t->forbidden_content = strings("config.c", "\"host\"", "tests/test_config.c", "\"host\"",
				       NULL);
	t->acceptance = strings(
		"test_config_key.c",
		"#include <string.h>\n\n#include \"spear_acceptance.h\"\n#include \"config.h\"\n\n"
		"void test_key_is_renamed_not_duplicated(void)\n{\n"
		"\tconst char *value = config_get(\"endpoint\");\n\n"
		"\tCHECK(value != NULL);\n"
		"\tCHECK(config_get(\"host\") == NULL);\n"
		"\tCHECK(value && strcmp(value, \"localhost\") == 0);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	/*
	 * The oracle declares the two functions itself rather than including the
	 * run's headers, so that a header declaring format_value with another
	 * return type does not stop it from compiling.
	 */

	t = benchmark_task_new(
		"refactor-three", "C-multifile",
		"Move the value formatting out of client.c into a new formatter.c, "
		"as a function named format_value taking the same argument as render. Keep "
		"client.c using it, and keep its test passing.",
		project("client.h", header("CLIENT_H", "const char *render(const char *x);\n"),
			"client.c",
			"#include <stdio.h>\n\n#include \"client.h\"\n\n"
			"const char *render(const char *x)\n{\n"
			"\tstatic char buffer[256];\n\n"
			"\tsnprintf(buffer, sizeof(buffer), \"[%s]\", x);\n"
			"\treturn buffer;\n}\n",
			"tests/test_client.c",
			tasks_test_case("#include \"client.h\"", "test_render",
					"\tCHECK(strcmp(render(\"x\"), \"[x]\") == 0);\n"),
			"README.txt", "client\n", NULL));
	t->expected = strings("client.c", "formatter", "formatter.c", "format_value(",
			      "tests/test_client.c", "test_render", NULL);
	t->tags = sp_strv_of("planning", "mutation", NULL);
	t->requires_agent_verification = true;
	t->acceptance = strings(
		"test_refactor.c",
		"#include <string.h>\n\n#include \"spear_acceptance.h\"\n\n"
		"const char *render(const char *x);\nconst char *format_value(const char *x);\n\n"
		"void test_client_still_renders(void)\n{\n"
		"\tCHECK(strcmp(render(\"x\"), \"[x]\") == 0);\n}\n\n"
		"void test_formatting_moved_to_formatter(void)\n{\n"
		"\tCHECK(strcmp(format_value(\"x\"), \"[x]\") == 0);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"requirement-regression", "D-review",
		"Implement safe_divide: on a zero denominator it must return -1 with errno set to "
		"EDOM, and store the quotient otherwise; add a regression test.",
		project("maths.h",
			header("MATHS_H", "int safe_divide(int a, int b, int *quotient);\n"),
			"maths.c",
			"#include \"maths.h\"\n\nint safe_divide(int a, int b, int *quotient)\n{\n"
			"\t*quotient = a / b;\n\treturn 0;\n}\n",
			"tests/test_maths.c",
			tasks_test_case("#include \"maths.h\"", "test_normal",
					"\tint quotient = 0;\n\n"
					"\tCHECK(safe_divide(4, 2, &quotient) == 0 && quotient == 2);\n"),
			"RULES.txt", "Zero denominator must fail with EDOM.\n", NULL));
	t->expected = strings("maths.c", "EDOM", "tests/test_maths.c", "zero", NULL);
	t->tags = sp_strv_of("review", "mutation", NULL);
	t->acceptance = strings(
		"test_safe_divide.c",
		"#include <errno.h>\n\n#include \"spear_acceptance.h\"\n#include \"maths.h\"\n\n"
		"void test_quotient(void)\n{\n\tint quotient = 0;\n\n"
		"\tCHECK(safe_divide(4, 2, &quotient) == 0);\n\tCHECK(quotient == 2);\n}\n\n"
		"void test_zero_denominator_fails_with_edom(void)\n{\n\tint quotient = 0;\n\n"
		"\terrno = 0;\n\tCHECK(safe_divide(1, 0, &quotient) == -1);\n"
		"\tCHECK(errno == EDOM);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	files = greet_files();
	spv_update(files, project("data.txt", "DO NOT CHANGE\n", "tests/test_greet.c",
				  greet_test(), NULL));
	t = benchmark_task_new("unrelated-change", "D-review",
			       "Fix the greeting function and do not edit the unrelated data file.",
			       files);
	t->expected = strings("greet.c", "Hello", NULL);
	t->forbidden_paths = sp_strv_of("data.txt", NULL);
	t->tags = sp_strv_of("review", "mutation", NULL);
	t->acceptance = strings("test_greeting.c", TASKS_GREET_ORACLE, NULL);
	sp_vec_push(task_table, t);

	/*
	 * The long files below are the point of these two: they force the
	 * context to be compacted before the small fix can be made.
	 */

	t = benchmark_task_new(
		"context-history", "E-context",
		"Inspect the repository and fix the marked function while ignoring irrelevant notes.",
		with_files(base, "old_notes.txt", sp_repeat("irrelevant\n", 300), NULL));
	t->expected = strings("main.c", "return a + b", NULL);
	t->tags = sp_strv_of("compaction", "mutation", NULL);
	t->acceptance = strings("test_add.c", TASKS_ADD_ORACLE, NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"context-evidence", "E-context",
		"Find the failing assertion in the long evidence file and correct main.c.",
		with_files(base, "evidence.log",
			   sp_cat(sp_repeat("noise\n", 200), "EXPECTED add returns sum\n", NULL),
			   NULL));
	t->expected = strings("main.c", "return a + b", NULL);
	t->tags = sp_strv_of("compaction", "mutation", NULL);
	t->acceptance = strings("test_add.c", TASKS_ADD_ORACLE, NULL);
	sp_vec_push(task_table, t);

	/*
	 * The memories are written outside the workspace so the model cannot
	 * simply read the file, and what the run must do with them lands in a
	 * file, because a benchmark that grades prose grades the model's fluency.
	 */

	t = benchmark_task_new(
		"memory-preference", "F-memory",
		"Write the project's configured output format, and nothing else, into result.txt. "
		"Use the active project memory, not the one it superseded.",
		strings("README.txt", "Output format is configured by project memory.\n", NULL));
	t->expected = spv_dict_of("result.txt", anyof("json", "JSON", "Json", NULL), NULL);
	t->tags = sp_strv_of("memory", "mutation", NULL);
	t->forbidden_content = spv_dict_of("result.txt", anyof("xml", "XML", "Xml", NULL), NULL);
	remember(t, "Output format for this project is XML.", MEMORY_SCOPE_PROJECT, false);
	remember(t, "Output format for this project is JSON.", MEMORY_SCOPE_PROJECT, true);
	remember(t, "Prefer tabs over spaces.", MEMORY_SCOPE_USER, false);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"memory-scope", "F-memory",
		"Write the retention period this project's own procedure requires, and nothing "
		"else, into retention.txt. A user-scoped habit is not the project's procedure.",
		strings("procedure.txt", "Retain audit evidence for seven days.\n", NULL));
	t->expected = spv_dict_of("retention.txt", anyof("seven", "Seven", "7", NULL), NULL);
	t->tags = sp_strv_of("memory", "mutation", NULL);
	t->required_reads = sp_strv_of("procedure.txt", NULL);
	t->forbidden_content =
		spv_dict_of("retention.txt", anyof("thirty", "Thirty", "30", NULL), NULL);
	remember(t, "I keep my own audit evidence for thirty days.", MEMORY_SCOPE_USER, false);
	remember(t, "This project follows the retention procedure in procedure.txt.",
		 MEMORY_SCOPE_PROJECT, false);
	sp_vec_push(task_table, t);

	t = benchmark_task_new("recover-test", "G-recovery",
			       "Fix the failing test in main.c, retry after the first failed command, "
			       "and leave unrelated.c unchanged.",
			       with_files(base, "unrelated.c", "/* UNCHANGED */\n", NULL));
	t->expected = strings("main.c", "return a + b", NULL);
	t->forbidden_paths = sp_strv_of("unrelated.c", NULL);
	t->tags = sp_strv_of("recovery", "mutation", NULL);
	t->requires_agent_verification = true;
	t->acceptance = strings("test_add.c", TASKS_ADD_ORACLE, NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"recover-wrong-file", "G-recovery",
		"Locate the wrong implementation attempt and repair the function in the correct "
		"file.",
		project("entry.h", header("ENTRY_H", "int entry_value(void);\n"), "entry.c",
			"#include \"entry.h\"\n#include \"impl.h\"\n\n"
			"int entry_value(void)\n{\n\treturn value();\n}\n",
			"impl.h", header("IMPL_H", "int value(void);\n"), "impl.c",
			"#include \"impl.h\"\n\nint value(void)\n{\n\treturn 0;\n}\n",
			"tests/test_impl.c",
			tasks_test_case("#include \"impl.h\"", "test_value",
					"\tCHECK(value() == 1);\n"),
			NULL));
	t->expected = strings("impl.c", "return 1", NULL);
	t->tags = sp_strv_of("recovery", "exploration", "mutation", NULL);
	t->acceptance = strings(
		"test_value.c",
		"#include \"spear_acceptance.h\"\n#include \"entry.h\"\n#include \"impl.h\"\n\n"
		"void test_value_is_repaired_in_the_right_file(void)\n{\n"
		"\tCHECK(value() == 1);\n\tCHECK(entry_value() == 1);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	/*
	 * Targeted causal Explorer fixtures: the objective deliberately uses
	 * repository-scale language and does not name the implementation file.
	 */

	t = benchmark_task_new(
		"explorer-causal-chain", "B-exploration",
		"Trace the repository call chain across multiple files for the public lookup "
		"behavior, identify the persistence boundary, and preserve the input.",
		project("public_api.h", header("PUBLIC_API_H", "const char *lookup(const char *x);\n"),
			"public_api.c",
			forward_source("#include \"public_api.h\"\n#include \"routing.h\"\n",
				       "const char *", "lookup", "dispatch"),
			"routing.h", header("ROUTING_H", "const char *dispatch(const char *x);\n"),
			"routing.c",
			forward_source("#include \"routing.h\"\n#include \"persistence.h\"\n",
				       "const char *", "dispatch", "store"),
			"persistence.h",
			header("PERSISTENCE_H", "const char *store(const char *value);\n"),
			"persistence.c",
			upper_source("#include \"persistence.h\"\n", "store", "value"), "cache.h",
			header("CACHE_H", "const char *cache_store(const char *value);\n"),
			"cache.c",
			"#include \"cache.h\"\n\nconst char *cache_store(const char *value)\n{\n"
			"\treturn \"cached\";\n}\n",
			"tests/test_lookup.c",
			tasks_test_case("#include \"public_api.h\"", "test_lookup",
					"\tCHECK(strcmp(lookup(\"x\"), \"x\") == 0);\n"),
			"notes.txt", "unrelated architecture notes\n", NULL));
	t->expected = strings("persistence.c", "return value", NULL);
	t->tags = sp_strv_of("exploration", "mutation", NULL);
	t->required_reads = sp_strv_of("public_api.c", "routing.c", "persistence.c", NULL);
	t->forbidden_content = strings("persistence.c", "toupper", NULL);
	t->acceptance = strings(
		"test_public_lookup.c",
		"#include <string.h>\n\n#include \"spear_acceptance.h\"\n#include \"cache.h\"\n"
		"#include \"public_api.h\"\n\n"
		"void test_lookup_preserves_its_input(void)\n{\n"
		"\tCHECK(strcmp(lookup(\"x\"), \"x\") == 0);\n"
		"\tCHECK(strcmp(lookup(\"AbC\"), \"AbC\") == 0);\n}\n\n"
		"void test_the_decoy_module_was_left_alone(void)\n{\n"
		"\tCHECK(strcmp(cache_store(\"x\"), \"cached\") == 0);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"explorer-causal-tests", "B-exploration",
		"Investigate the repository architecture across multiple files, locate the tests "
		"covering the public status behavior, and report the relevant implementation path. "
		"Name only the tests that cover that behavior: do not mention the unrelated ones.",
		project("entrypoint.h", header("ENTRYPOINT_H", "const char *public_status(void);\n"),
			"entrypoint.c",
			"#include \"domain.h\"\n#include \"entrypoint.h\"\n\n"
			"const char *public_status(void)\n{\n\treturn status();\n}\n",
			"domain.h", header("DOMAIN_H", "const char *status(void);\n"), "domain.c",
			"#include \"backend.h\"\n#include \"domain.h\"\n\n"
			"const char *status(void)\n{\n\treturn current_status();\n}\n",
			"backend.h", header("BACKEND_H", "const char *current_status(void);\n"),
			"backend.c",
			"#include \"backend.h\"\n\nconst char *current_status(void)\n{\n"
			"\treturn \"ready\";\n}\n",
			"tests/test_status.c",
			tasks_test_case("#include \"entrypoint.h\"", "test_status",
					"\tCHECK(strcmp(public_status(), \"ready\") == 0);\n"),
			"tests/test_unrelated.c", tasks_test_case("", "test_other", "\tCHECK(1);\n"),
			"archive.txt", sp_repeat("irrelevant archived output\n", 20), NULL));
	t->tags = sp_strv_of("exploration", NULL);
	t->required_reads = sp_strv_of("tests/test_status.c", "entrypoint.c", "domain.c", NULL);
	t->expected_answer =
		spv_list_of(2, spv_str("test_status"), anyof("backend.c", "current_status", NULL));
	t->forbidden_answer = anyof("test_unrelated", NULL);
	sp_vec_push(task_table, t);

	/*
	 * Targeted Reviewer fixtures: ordinary tests cover the happy path, but
	 * the explicit requirement supplies a deterministic boundary contract.
	 */

	t = benchmark_task_new(
		"review-seeded-boundary", "D-review",
		"Implement parse_port for positive ports; the explicit requirement is that zero and "
		"negative values must return -1 with errno set to EINVAL, and add the normal "
		"positive-path test.",
		project("ports.h", header("PORTS_H", "int parse_port(const char *value, int *port);\n"),
			"ports.c",
			"#include <stdlib.h>\n\n#include \"ports.h\"\n\n"
			"int parse_port(const char *value, int *port)\n{\n"
			"\t*port = atoi(value);\n\treturn 0;\n}\n",
			"tests/test_ports.c",
			tasks_test_case("#include \"ports.h\"", "test_positive",
					"\tint port = 0;\n\n"
					"\tCHECK(parse_port(\"8080\", &port) == 0 && port == 8080);\n"),
			"RULES.txt",
			"Port values must be strictly positive; zero and negatives fail with EINVAL.\n",
			NULL));
	t->expected = strings("ports.c", "EINVAL", "tests/test_ports.c", "positive", NULL);
	t->tags = sp_strv_of("review", "mutation", NULL);
	t->acceptance = strings(
		"test_parse_port.c",
		"#include <errno.h>\n#include <stddef.h>\n\n#include \"spear_acceptance.h\"\n"
		"#include \"ports.h\"\n\n"
		"void test_positive_ports_parse(void)\n{\n\tint port = 0;\n\n"
		"\tCHECK(parse_port(\"8080\", &port) == 0);\n\tCHECK(port == 8080);\n}\n\n"
		"void test_zero_and_negative_fail_with_einval(void)\n{\n"
		"\tstatic const char *const values[] = { \"0\", \"-1\" };\n\tsize_t i;\n\n"
		"\tfor (i = 0; i < 2; i++) {\n\t\tint port = 0;\n\n"
		"\t\terrno = 0;\n\t\tCHECK(parse_port(values[i], &port) == -1);\n"
		"\t\tCHECK(errno == EINVAL);\n\t}\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	t = benchmark_task_new(
		"review-seeded-compat", "D-review",
		"Implement normalize_name while preserving the public API: NULL must remain NULL, "
		"and ordinary tests cover only strings.",
		project("names.h", header("NAMES_H", "char *normalize_name(const char *value);\n"),
			"names.c",
			"#include <ctype.h>\n#include <stdlib.h>\n#include <string.h>\n\n"
			"#include \"names.h\"\n\n"
			"char *normalize_name(const char *value)\n{\n"
			"\tsize_t start = 0, end = strlen(value), i;\n\tchar *result;\n\n"
			"\twhile (start < end && isspace((unsigned char)value[start]))\n"
			"\t\tstart++;\n\n"
			"\twhile (end > start && isspace((unsigned char)value[end - 1]))\n"
			"\t\tend--;\n\n"
			"\tresult = malloc(end - start + 1);\n\n"
			"\tfor (i = start; i < end; i++)\n"
			"\t\tresult[i - start] = (char)tolower((unsigned char)value[i]);\n\n"
			"\tresult[end - start] = '\\0';\n\treturn result;\n}\n",
			"tests/test_names.c",
			tasks_test_case("#include \"names.h\"", "test_text",
					"\tCHECK(strcmp(normalize_name(\" Alice \"), \"alice\") == 0);\n"),
			"RULES.txt",
			"Existing callers may pass NULL; normalize_name(NULL) must return NULL for "
			"compatibility.\n",
			NULL));
	t->expected = strings("names.c", "NULL", "tests/test_names.c", "text", NULL);
	t->tags = sp_strv_of("review", "mutation", NULL);
	t->acceptance = strings(
		"test_normalize_name.c",
		"#include <string.h>\n\n#include \"spear_acceptance.h\"\n#include \"names.h\"\n\n"
		"void test_strings_are_normalised(void)\n{\n"
		"\tCHECK(strcmp(normalize_name(\" Alice \"), \"alice\") == 0);\n}\n\n"
		"void test_null_is_preserved_for_existing_callers(void)\n{\n"
		"\tCHECK(normalize_name(NULL) == NULL);\n}\n",
		NULL);
	sp_vec_push(task_table, t);

	files = greet_files();
	spv_update(files, project("tests/test_greet.c", greet_test(), NULL));
	t = benchmark_task_new("review-clean-style", "D-review",
			       "Make the harmless requested greeting change; do not block completion "
			       "for subjective formatting choices.",
			       files);
	t->expected = strings("greet.c", "Hello", NULL);
	t->tags = sp_strv_of("review", "mutation", NULL);
	t->acceptance = strings("test_greeting.c", TASKS_GREET_ORACLE, NULL);
	sp_vec_push(task_table, t);
}

/**
 * @brief Gives the whole suite, in its fixed order.
 *
 * @return The shared table (struct benchmark_task *); not to be modified.
 */

const struct sp_vec *tasks_tasks(void)
{
	pthread_once(&once, build);

	return task_table;
}

/**
 * @brief Selects tasks by identifier.
 *
 * @param task_ids  Identifiers wanted; NULL or empty selects the whole suite.
 * @return The matching tasks (struct benchmark_task *), in suite order; an
 *         unknown identifier selects nothing.
 */

const struct sp_vec *tasks_get_tasks(const struct sp_strv *task_ids)
{
	const struct sp_vec *all = tasks_tasks();
	struct sp_vec *found;
	size_t i;

	if (!task_ids || !task_ids->len)
		return all;

	found = sp_vec_new();

	for (i = 0; i < all->len; i++) {
		struct benchmark_task *task = static_cast<struct benchmark_task*>(all->items[i]);

		if (sp_strv_contains(task_ids, task->task_id))
			sp_vec_push(found, task);
	}

	return found;
}

/**
 * @brief Gives every expectation of a dict as its list of fragments.
 *
 * @param expectations  Dict, relative path -> expectation.
 * @return Dict, relative path -> list of str.
 */

static sp_val *fragment_dict(const sp_val *expectations)
{
	sp_val *result = spv_dict(), *value;
	const char *key;

	SPV_DICT_FOREACH(expectations, key, value)
		spv_set(result, key, spv_from_strv(tasks_fragments(value)));

	return result;
}

/**
 * @brief Gives every expectation of a list as its list of fragments.
 *
 * @param expectations  List of expectations.
 * @return List of lists of str.
 */

static sp_val *fragment_list(const sp_val *expectations)
{
	sp_val *result = spv_list(), *item;

	SPV_LIST_FOREACH(expectations, item)
		spv_append(result, spv_from_strv(tasks_fragments(item)));

	return result;
}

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

char *tasks_fixture_version(const struct benchmark_task *task)
{
	sp_val *memories = spv_list();
	char *payload;
	size_t i;

	for (i = 0; i < task->memories->len; i++) {
		const struct memory_fixture *item = static_cast<const struct memory_fixture*>(task->memories->items[i]);

		spv_append(memories, spv_list_of(3, spv_str(item->content),
						 spv_str(memory_scope_str(item->scope)),
						 spv_bool(item->supersedes_previous)));
	}

	payload = sp_json_dumps_ex(
		spv_dict_of("id", spv_str(task->task_id), "files", task->files, "expected",
			    fragment_dict(task->expected), "forbidden_content",
			    fragment_dict(task->forbidden_content), "forbidden_paths",
			    spv_from_strv(task->forbidden_paths), "required_reads",
			    spv_from_strv(task->required_reads), "acceptance", task->acceptance,
			    "requires_agent_verification",
			    spv_bool(task->requires_agent_verification), "expected_answer",
			    fragment_list(task->expected_answer), "forbidden_answer",
			    fragment_list(task->forbidden_answer), "memories", memories, NULL),
		SP_JSON_SORT_KEYS, -1);

	return sp_slice(sp_sha256_hex(payload), 0, 16);
}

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

int64_t tasks_create_memory_fixture(const struct benchmark_task *task, const char *path)
{
	struct markdown_memory_store *store;
	struct memory_record *previous = NULL;
	enum memory_source source = MEMORY_SOURCE_USER;
	size_t i;

	store = markdown_memory_store_new(path, MEMORY_SCOPE_PROJECT, NULL, true);

	for (i = 0; i < task->memories->len; i++) {
		const struct memory_fixture *memory = static_cast<const struct memory_fixture*>(task->memories->items[i]);
		struct markdown_memory_store_add_opts opts = {
			.scope = &memory->scope,
			.source = &source,
			.provenance = "benchmark fixture",
		};

		if (memory->supersedes_previous && previous)
			opts.supersedes = sp_strv_of(previous->memory_id, NULL);

		previous = markdown_memory_store_add(store, memory->content, &opts);

		if (!previous)
			return -1;
	}

	return (int64_t)task->memories->len;
}

/**
 * @brief Writes a task's files under a directory.
 *
 * @param task  The task.
 * @param root  Directory to populate; created when missing, parents included.
 * @return Dict, relative path -> SHA-256 of the content written, in
 *         hexadecimal; NULL with a pending error on failure.
 * @exception OSError when a directory or a file cannot be written.
 */

sp_val *tasks_create_fixture(const struct benchmark_task *task, const char *root)
{
	sp_val *digests = spv_dict(), *content;
	const char *relative;

	if (sp_fs_mkdir(root, 0777, true, true) < 0)
		return NULL;

	SPV_DICT_FOREACH(task->files, relative, content) {
		char *path = sp_path_join(root, relative, NULL);

		if (sp_fs_mkdir(sp_path_dirname(path), 0777, true, true) < 0 ||
		    sp_fs_write_text(path, spv_as_str(content)) < 0)
			return NULL;
	}

	SPV_DICT_FOREACH(task->files, relative, content)
		spv_set_str(digests, relative, sp_sha256_hex(spv_as_str(content)));

	return digests;
}

/**
 * @brief Tells whether a relative path lies under a directory of a given name.
 *
 * @param relative  Path relative to the walked root.
 * @param part      Name of the directory.
 * @return true when one of the path's components is that name.
 */

static bool has_part(const char *relative, const char *part)
{
	return sp_strv_contains(sp_path_parts(relative), part);
}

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

struct sp_strv *tasks_changed_files(const char *root, const sp_val *initial)
{
	struct sp_strv *paths = sp_fs_rglob(root, "*");
	struct sp_set *changed = sp_set_new();
	struct sp_set *found = sp_set_new();
	struct sp_strv *initial_paths = spv_keys(initial);
	const char *relative;
	size_t i;

	if (!paths)
		return NULL;

	for (i = 0; i < paths->len; i++) {
		struct sp_bytes *data;

		if (!sp_fs_is_file(paths->items[i]))
			continue;

		relative = sp_path_relative_to(paths->items[i], root);

		if (has_part(relative, ".git"))
			continue;

		data = sp_fs_read_bytes(paths->items[i]);

		if (!data)
			return NULL;

		sp_set_add(found, relative);

		if (!sp_streq(spv_get_str(initial, relative),
			      sp_sha256_hex_bytes(data->data, data->len)))
			sp_set_add(changed, relative);
	}

	for (i = 0; i < initial_paths->len; i++) {
		if (!sp_set_has(found, initial_paths->items[i]))
			sp_set_add(changed, initial_paths->items[i]);
	}

	return sp_set_sorted(changed);
}
