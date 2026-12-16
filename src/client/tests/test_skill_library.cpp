/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks skill names, frontmatter reading, rendering and applicability. */

#include <common/sp_test.h>

#include <client/context/skill_library.h>

/**
 * @brief Finds every command except gcc.
 *
 * @param ctx      Unused.
 * @param command  Command name.
 * @return A path, or NULL for gcc.
 */

static const char *which_no_gcc(void *ctx, const char *command)
{
	return sp_streq(command, "gcc") ? NULL : "/usr/bin/x";
}

/**
 * @brief Finds every command.
 *
 * @param ctx      Unused.
 * @param command  Command name.
 * @return A path.
 */

static const char *which_all(void *ctx, const char *command)
{
	return "/usr/bin/x";
}

/**
 * @brief Checks the name normalisation.
 */

static void test_normalize(void)
{
	SP_EXPECT_STR(Skill::library_normalize_name("  Hello World_\xC3\x9Cn\xC3\xAF--Test!! "),
		      "hello-world-n---test");
}

/**
 * @brief Checks reading and rendering a skill file.
 */

static void test_parse_render(void)
{
	Skill *s = Skill::library_parse_skill(
		"x-name", "---\nname: My Skill\ndescription: 'Does it'\nscope: [proj, family:emb]\n"
			  "requires: make, gcc\nversion: 3\nauthor: me\n---\n\n# Title\nsteps\n");
	Skill *plain, *bad;

	SP_EXPECT_STR(s->name, "my-skill");
	SP_EXPECT_STR(s->body, "# Title\nsteps");
	SP_EXPECT_STR(s->description, "Does it");
	SP_EXPECT_STR(sp_join("|", s->scope), "proj|family:emb");
	SP_EXPECT_INT(s->version, 3);
	SP_EXPECT_STR((const char *)s->extra->get("author"), "me");
	SP_EXPECT(s->declared && s->scope_declared);
	SP_EXPECT_STR(s->library_render_skill(),
		      "---\nname: my-skill\ndescription: Does it\nscope: [proj, family:emb]\n"
		      "requires: [make, gcc]\nversion: 3\nauthor: me\n---\n\n# Title\nsteps\n");
	SP_EXPECT_STR(s->digest(), "c9191bf3a879d38552bc665000dbad0c");
	SP_EXPECT_STR(s->summary(), "Does it");

	plain = Skill::library_parse_skill("plain", "  indented: no\n# Head\nbody");
	SP_EXPECT(!plain->declared && !plain->scope_declared);
	SP_EXPECT_STR(plain->digest(), "598997900711fc57ef2eb62e4989083b");
	SP_EXPECT_STR(plain->summary(), "indented: no");

	bad = Skill::library_parse_skill("bad", "---\nname: a\n  nested: b\n---\nbody");
	SP_EXPECT_STR(bad->name, "bad");
	SP_EXPECT(!bad->declared);
	SP_EXPECT_STR(bad->body, "---\nname: a\n  nested: b\n---\nbody");
}

/**
 * @brief Checks where a scoped skill applies.
 */

static void test_applies_to(void)
{
	Skill *s = Skill::library_parse_skill(
		"x", "---\nscope: [proj, family:emb]\nrequires: make, gcc\n---\nbody\n");
	struct skill_library_applies_to_opts opts = { .project = "proj", .which = which_all };
	Strv *families = Strv::of("emb", NULL);

	SP_EXPECT(s->library_applies_to(&opts));
	opts.project = "other";
	opts.families = families;
	SP_EXPECT(s->library_applies_to(&opts));
	opts.families = NULL;
	SP_EXPECT(!s->library_applies_to(&opts));
	opts.project = "proj";
	opts.which = which_no_gcc;
	SP_EXPECT(!s->library_applies_to(&opts));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_normalize);
	SP_RUN(test_parse_render);
	SP_RUN(test_applies_to);

	return sp_test_report();
}
