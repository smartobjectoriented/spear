/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the diagram and illustration renderers. The expected texts and
 * digests are the reference output for the same inputs. Run from
 * doc/design, where the illustration spec lives.
 */

#include <common/sp_test.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>

#include <tools/design/generate_diagrams.h>
#include <tools/design/render_illustration.h>

/**
 * @brief A two-box specification with one edge.
 *
 * @return The specification.
 */

static sp_val *small_spec(void)
{
	return sp_json_loads("[\"T\", \"Title & co\", \"Sub\", "
			     "[[\"a\", 0, 0, \"Alpha\", \"Body text here\", \"control\"], "
			     "[\"b\", 1, 0, \"Beta\", \"x\", \"model\"]], [[\"a\", \"b\"]], "
			     "\"A note.\"]");
}

/**
 * @brief Wrapping never breaks a word or a hyphen; an empty text is one line.
 */

static void test_wrap(void)
{
	Strv *lines;

	lines = GenerateDiagrams::wrap("Model tool schema + arguments with-hyphenated-long-word", 12);
	SP_EXPECT_INT(lines->len, 4);
	SP_EXPECT_STR(Strv::at(lines, 1), "schema +");
	SP_EXPECT_STR(Strv::at(lines, 3), "with-hyphenated-long-word");
	lines = RenderIllustration::wrap("", 10);
	SP_EXPECT_INT(lines->len, 1);
	SP_EXPECT_STR(Strv::at(lines, 0), "");
}

/**
 * @brief The text element escapes its value, quotes included.
 */

static void test_txt(void)
{
	SP_EXPECT_STR(GenerateDiagrams::txt("34", "38.5", "a<b & 'c\"", 26, "#16395C", "700",
					    "start"),
		      "<text x=\"34\" y=\"38.5\" font-family=\"Arial, DejaVu Sans, sans-serif\" "
		      "font-size=\"26\" font-weight=\"700\" fill=\"#16395C\" text-anchor=\"start\">"
		      "a&lt;b &amp; &#x27;c&quot;</text>");
}

/**
 * @brief Layout centres the grid in at least 1020 units; edges leave box borders.
 */

static void test_layout(void)
{
	sp_val *nodes = sp_json_loads("[[\"a\", 0, 0], [\"b\", 2, 1]]");
	struct generate_diagrams_layout layout = GenerateDiagrams::layout(nodes);
	struct generate_diagrams_box *a = static_cast<struct generate_diagrams_box*>(layout.boxes->get("a"));
	struct generate_diagrams_box *b = static_cast<struct generate_diagrams_box*>(layout.boxes->get("b"));
	struct generate_diagrams_box p = { 41.0, 114 }, q = { 339.0, 286 };
	double e[4];

	SP_EXPECT_INT(layout.width, 1020);
	SP_EXPECT_INT(layout.bottom, 402);
	SP_EXPECT(a->x == 85.0 && a->y == 114);
	SP_EXPECT(b->x == 681.0 && b->y == 286);
	SP_EXPECT_INT(GenerateDiagrams::endpoints(&p, &q, e), 0);
	SP_EXPECT_STR(sp_float_repr(e[0]), "268.48837209302326");
	SP_EXPECT_STR(sp_float_repr(e[2]), "365.51162790697674");
	SP_EXPECT(e[1] == 230.0 && e[3] == 286.0);
	SP_EXPECT_INT(GenerateDiagrams::endpoints(&p, &p, e), -1);
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
}

/**
 * @brief Validation refuses collisions and crossings with the reference messages.
 */

static void test_validate(void)
{
	SP_EXPECT_INT(GenerateDiagrams::validate(small_spec()), 0);
	SP_EXPECT_INT(GenerateDiagrams::validate(sp_json_loads(
		"[\"X\", \"t\", \"s\", [[\"a\", 0, 0, \"A\", \"b\", \"data\"], "
		"[\"a\", 1, 0, \"B\", \"c\", \"data\"]], [], \"n\"]")), -1);
	SP_EXPECT_STR(sp_err_msg(), "X: duplicate node or position");
	sp_err_clear();
	SP_EXPECT_INT(GenerateDiagrams::validate(sp_json_loads(
		"[\"X\", \"t\", \"s\", [[\"a\", 0, 0, \"A\", \"b\", \"data\"], "
		"[\"b\", 2, 0, \"B\", \"c\", \"data\"], [\"c\", 1, 0, \"C\", \"c\", \"data\"]], "
		"[[\"a\", \"b\"]], \"n\"]")), -1);
	SP_EXPECT_STR(sp_err_msg(), "X: edge a->b crosses c");
	sp_err_clear();
	SP_EXPECT(!GenerateDiagrams::render_svg(sp_json_loads(
		"[\"Y\", \"t\", \"s\", [[\"k\", 0, 0, "
		"\"A very long title that wraps over three lines surely yes\", \"b\", \"data\"]], "
		"[], \"n\"]")));
	SP_EXPECT_STR(sp_err_msg(), "Y/k: too much text ['A very long title that', "
				    "'wraps over three lines', 'surely yes'] ['b']");
	sp_err_clear();
}

/**
 * @brief The SVG and draw.io texts of a small spec match the reference digests.
 */

static void test_render(void)
{
	SP_EXPECT_STR(sp_md5_hex(GenerateDiagrams::render_svg(small_spec())),
		      "9ec6c23f125f5419259444bce0a211d0");
	SP_EXPECT_STR(sp_md5_hex(GenerateDiagrams::drawio(spv_list_of(1, small_spec()))),
		      "e2f560d235d579e70f3974f8957b22c6");
}

/**
 * @brief Illustration boxes, groups and the whole tracked illustration.
 */

static void test_illustration(void)
{
	Strv *parts;
	char *text;

	parts = RenderIllustration::box("k", 40, 150, "Title", "Body", "actor", true);
	SP_EXPECT_INT(parts->len, 4);
	SP_EXPECT_STR(Strv::at(parts, 0),
		      "<rect x=\"40\" y=\"150\" width=\"250\" height=\"96\" rx=\"9\" fill=\"#F2F4F6\" "
		      "stroke=\"#8A97A5\" stroke-width=\"1.5\" stroke-dasharray=\"6 4\"/>");
	SP_EXPECT_STR(Strv::at(parts, 3),
		      "<text x=\"54\" y=\"195\" font-family=\"DejaVu Sans, Arial, sans-serif\" "
		      "font-size=\"13\" font-weight=\"400\" fill=\"#24364A\" text-anchor=\"start\">"
		      "Body</text>");
	parts = RenderIllustration::group("L", 26, 100, 100, 200, Strv::of("one", "two", NULL));
	SP_EXPECT(sp_contains(Strv::at(parts, 3), "y=\"268\""));
	SP_EXPECT(!RenderIllustration::box("k", 0, 0, "t", "b", "nope", false));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
	text = sp_fs_read_text("../../../doc/design/illustration_spec.json");
	SP_EXPECT(text != NULL);
	if (text)
		SP_EXPECT_STR(RenderIllustration::render(sp_json_loads(text)),
			      sp_fs_read_text("../../../doc/source/img/SPEARKA-Architecture-Illustration-01.svg"));
	sp_err_clear();
}

/**
 * @brief Runs the tests.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_wrap);
	SP_RUN(test_txt);
	SP_RUN(test_layout);
	SP_RUN(test_validate);
	SP_RUN(test_render);
	SP_RUN(test_illustration);

	return sp_test_report();
}
