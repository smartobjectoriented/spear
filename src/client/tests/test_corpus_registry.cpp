/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the corpus registry's discovery: which corpus a directory is in,
 * which sit below it, what an exclusion covers, the session spec of a
 * directory, the ad hoc spec of the root directory, and the machine's
 * registry read and written beside the image's. The expected values are the
 * reference output for the same registry.
 */

#include <sys/stat.h>
#include <unistd.h>

#include <client/cli/corpus_registry.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief The registry the tests read; its paths need not exist.
 *
 * @return {"a": /w/a, "ab": /w/a/b, "s": /w/s.back, "x": /w/x with exclusions}.
 */

static sp_val *registry(void)
{
	return sp_json_loads("{\"a\": {\"path\": \"/w/a\"}, \"ab\": {\"path\": \"/w/a/b\"}, "
			     "\"s\": {\"path\": \"/w/s.back\"}, \"x\": {\"path\": \"/w/x\", "
			     "\"exclude\": [\"build\", \"./sub/dir\"]}}");
}

/**
 * @brief The deepest corpus containing a directory, and the corpora below one.
 */

static void test_discovery(void)
{
	sp_val *p = registry();
	Map *below;

	SP_EXPECT_STR(corpus_registry_detect_project(p, "/w/a/b/c"), "ab");
	SP_EXPECT_STR(corpus_registry_detect_project(p, "/w/a/z"), "a");
	SP_EXPECT(corpus_registry_detect_project(p, "/q") == NULL);
	SP_EXPECT(!sp_err());

	below = corpus_registry_corpora_below(p, "/w");
	SP_EXPECT_STR(sp_join(",", Map::keys(below)), "a,ab,x");
	SP_EXPECT_STR(below->get("ab"), "/w/a/b");
}

/**
 * @brief Path exclusions and bare names, and the spec /cd lands on.
 */

static void test_exclusions_and_specs(void)
{
	sp_val *p = registry();
	sp_val *x = spv_get(p, "x");
	Map *below = Map::create();

	SP_EXPECT(corpus_registry_excludes_path(x, "/w/x/build/y"));
	SP_EXPECT(corpus_registry_excludes_path(x, "/w/x/sub/dir/k"));
	SP_EXPECT(!corpus_registry_excludes_path(x, "/w/x/sub"));

	below->set("b", (void*)("/w/b"));
	below->set("a", (void*)("/w/a"));
	SP_EXPECT_STR(sp_json_dumps(corpus_registry_umbrella_spec("/w", below)),
		      "{\"name\": \"workspace:w\", \"path\": \"/w\", \"kind\": \"generic\", "
		      "\"corpora\": [\"a\", \"b\"], \"auto_corpora\": [\"a\", \"b\"]}");

	SP_EXPECT_STR(sp_json_dumps(corpus_registry_corpus_at("/w/x/build", p)),
		      "{\"name\": \"adhoc:build\", \"path\": \"/w/x/build\", \"kind\": "
		      "\"generic\"}");
	SP_EXPECT_STR(sp_json_dumps(corpus_registry_corpus_at("/w/a", p)),
		      "{\"name\": \"a\", \"path\": \"/w/a\"}");
	SP_EXPECT_STR(sp_json_dumps(corpus_registry_corpus_at("/w", spv_dict())),
		      "{\"name\": \"adhoc:w\", \"path\": \"/w\", \"kind\": \"generic\"}");
}

/**
 * @brief Launched in the root directory, outside any corpus, the session is "adhoc:cwd".
 */

static void test_startup_at_root(void)
{
	const char *dir = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *registry_file = sp_path_join(dir, "projects.json", NULL);
	const char *here = sp_fs_getcwd();
	sp_val *spec;

	sp_fs_write_text(registry_file, "{}");
	corpus_registry_set_projects_file(registry_file);
	sp_env_set("SPEARKA_STATE_DIR", dir);
	SP_EXPECT(chdir("/") == 0);

	spec = corpus_registry_resolve_project_at_startup();
	SP_EXPECT_STR(spv_get_str(spec, "name"), "adhoc:cwd");
	SP_EXPECT_STR(spv_get_str(spec, "path"), "/");

	SP_EXPECT(chdir(here) == 0);
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Inode of a file, to tell a rewrite in place from a replacement.
 *
 * @param path  The file.
 * @return Its inode number; 0 when it cannot be read.
 */

static ino_t inode_of(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0 ? st.st_ino : 0;
}

/**
 * @brief The image's registry wins on a name, the machine's adds, and saving goes there in place.
 */

static void test_machine_registry(void)
{
	const char *dir = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *image = sp_path_join(dir, "image.json", NULL);
	const char *machine = sp_path_join(dir, "machine.json", NULL);
	const char *tree = sp_path_join(dir, "tree", NULL);
	const char *image_text = "{\"a\": {\"path\": \"/corpora/a\"}}";
	sp_val *p, *saved;
	ino_t ino;
	char *answer;

	sp_fs_makedirs(tree, 0777, true);
	sp_fs_write_text(image, image_text);
	sp_fs_write_text(machine, "{\"a\": {\"path\": \"/host/a\", \"standards\": [\"x\"]}, "
				  "\"m\": {\"path\": \"/host/m\"}, \"r\": \"rel/r\"}");
	corpus_registry_set_projects_file(image);
	sp_env_set("SPEARKA_MACHINE_REGISTRY", machine);
	sp_env_set("SPEARKA_MACHINE_CORPUS_ROOT", "/host");

	p = corpus_registry_load_projects();
	SP_EXPECT_STR(spv_get_str(spv_get(p, "a"), "path"), "/corpora/a");
	SP_EXPECT_STR(spv_get_str(spv_get(p, "m"), "path"), "/host/m");
	SP_EXPECT_STR(spv_get_str(spv_get(p, "r"), "path"), "/host/rel/r");

	ino = inode_of(machine);
	answer = corpus_registry_handle_corpus_command(Strv::of("add", "t", tree, NULL), NULL);
	SP_EXPECT(sp_startswith(answer, "registered 't'"));
	SP_EXPECT(inode_of(machine) == ino);
	SP_EXPECT_STR(sp_fs_read_text(image), image_text);

	saved = sp_json_loads(sp_fs_read_text(machine));
	SP_EXPECT_STR(sp_join(",", spv_keys(saved)), "a,m,r,t");
	SP_EXPECT_STR(spv_get_str(spv_get(saved, "a"), "path"), "/host/a");
	SP_EXPECT_STR(spv_get_str(spv_get(saved, "t"), "path"), tree);

	answer = corpus_registry_handle_corpus_command(Strv::of("rm", "a", NULL), NULL);
	SP_EXPECT(sp_contains(answer, "corpus of the image"));

	sp_env_set("SPEARKA_HOST_TREES", "/host");
	answer = corpus_registry_handle_corpus_command(Strv::of("add", "u", tree, NULL), NULL);
	SP_EXPECT(sp_contains(answer, "not a tree of the host"));

	sp_env_unset("SPEARKA_HOST_TREES");
	sp_env_unset("SPEARKA_MACHINE_REGISTRY");
	sp_env_unset("SPEARKA_MACHINE_CORPUS_ROOT");
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Without a machine's registry the registry itself is rewritten in place.
 */

static void test_registry_in_place(void)
{
	const char *dir = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *file = sp_path_join(dir, "projects.json", NULL);
	ino_t ino;

	sp_fs_write_text(file, "{}");
	corpus_registry_set_projects_file(file);
	ino = inode_of(file);

	SP_EXPECT(corpus_registry_save_projects(sp_json_loads("{\"z\": {\"path\": \"/z\"}}")) == 0);
	SP_EXPECT(inode_of(file) == ino);
	SP_EXPECT(sp_contains(sp_fs_read_text(file), "\"/z\""));

	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_discovery);
	SP_RUN(test_exclusions_and_specs);
	SP_RUN(test_startup_at_root);
	SP_RUN(test_machine_registry);
	SP_RUN(test_registry_in_place);

	return sp_test_report();
}
