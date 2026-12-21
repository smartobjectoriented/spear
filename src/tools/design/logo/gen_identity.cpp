/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Draws the SPEARKA mark, its wordmark and the two lockups, and writes the four
 * canonical SVGs into doc/source/img.
 */

#include <tools/design/logo/gen_identity.h>

#include <math.h>

#include <common/sp_fs.h>

/**
 * @brief The letters of the wordmark: advance and path, each path drawn from
 *        its own x origin.
 */

static const struct {
	char ch;
	double advance;
	const char *d;
} letters[] = {
	{ 'S', 48, "M40 23 A17.5 17.5 0 1 0 22.5 45 A17.5 17.5 0 1 1 5 67" },
	{ 'P', 44, "M5.5 80 V10 H26 A17.5 17.5 0 0 1 26 45 H5.5" },
	{ 'E', 42, "M40 10 H5.5 V80 H40 M5.5 45 H34" },
	{ 'A', 48, "M5.5 80 L24 10 L42.5 80 M13 56 H35" },
	{ 'R', 46, "M5.5 80 V10 H25 A16 16 0 0 1 25 42 H5.5 M24 42 L41 80" },
	{ 'K', 46, "M5.5 10 V80 M39 10 L5.5 50 M18.5 35 L41 80" },
};

/**
 * @brief The mark with the line of text cut out of the specification.
 *
 * From 64 px up the specification carries its line: the sidebar shows the
 * mark at 64 px, the landing lockup at about 90. The line is cut out rather
 * than painted white -- a white notch is only invisible until the background
 * stops being white -- and it is the only difference: below 64 px it falls
 * off the pixel grid and smears, so the favicon and the horizontal lockup go
 * without it.
 *
 * @return The SVG fragment.
 */

const char *GenIdentity::mark_lined(void)
{
	static char *lined;

	if (!lined)
		lined = sp_replace(GEN_IDENTITY_MARK,
				   "<rect x=\"4\" y=\"4\" width=\"56\" height=\"16\" rx=\"4\" fill=\""
				   GEN_IDENTITY_WARM "\"/>",
				   "<path fill=\"" GEN_IDENTITY_WARM "\" fill-rule=\"evenodd\"\n"
				   "        d=\"M8 4 H56 A4 4 0 0 1 60 8 V16 A4 4 0 0 1 56 20 H8 "
				   "A4 4 0 0 1 4 16\n"
				   "           V8 A4 4 0 0 1 8 4 Z M14 10 H34 A2 2 0 0 1 34 14 H14 "
				   "A2 2 0 0 1 14 10 Z\"/>");

	return lined;
}

/**
 * @brief One monoline capital of the wordmark, drawn on a 70-unit cap height
 *        with its baseline at y=80, from its own x origin.
 *
 * @param ch       'S', 'P', 'E', 'A', 'R' or 'K'.
 * @param advance  Receives the letter's advance width.
 * @return The path data; NULL with a pending KeyError for another letter.
 * @exception KeyError for a letter that is not drawn.
 */

const char *GenIdentity::letter(char ch, double *advance)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(letters); i++) {
		if (letters[i].ch == ch) {
			*advance = letters[i].advance;

			return letters[i].d;
		}
	}

	return static_cast<const char*>(sp_raise(&KeyError, "'%c'", ch));
}

/**
 * @brief SPEARKA, as paths.
 *
 * @param fill     Stroke colour.
 * @param x        Horizontal offset of the group.
 * @param y        Vertical offset of the group.
 * @param scale    Scale of the group.
 * @param advance  Receives the scaled width of the word.
 * @return The SVG fragment.
 */

char *GenIdentity::wordmark(const char *fill, double x, double y, double scale,
			    double *advance)
{
	Strv *parts = Strv::create();
	const char *word = "SPEARKA", *p;
	double cursor = 0.0;

	for (p = word; *p; p++) {
		double adv = 0.0;
		const char *d = GenIdentity::letter(*p, &adv);

		parts->push(sp_fmt("<path d=\"%s\" transform=\"translate(%g 0)\"/>", d,
					   cursor));
		cursor += adv + GEN_IDENTITY_TRACK;
	}

	cursor -= GEN_IDENTITY_TRACK;
	*advance = cursor * scale;

	return sp_fmt("  <g transform=\"translate(%g %g) scale(%g)\"\n"
		      "     fill=\"none\" stroke=\"%s\" stroke-width=\"%d\"\n"
		      "     stroke-linecap=\"round\" stroke-linejoin=\"round\">\n"
		      "      %s\n  </g>",
		      x, y, scale, fill, GEN_IDENTITY_SW, sp_join("\n      ", parts));
}

/**
 * @brief A complete SVG document.
 *
 * @param view_w  Width of the view box and of the image.
 * @param view_h  Height of the view box and of the image.
 * @param body    The drawing.
 * @param label   Its aria-label.
 * @param title   Its title element.
 * @return The document, ending with a newline.
 */

char *GenIdentity::svg(double view_w, double view_h, const char *body, const char *label,
		       const char *title)
{
	return sp_fmt("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %g %g\"\n"
		      "     width=\"%g\" height=\"%g\" role=\"img\" aria-label=\"%s\">\n"
		      "  <title>%s</title>\n%s\n</svg>\n",
		      view_w, view_h, view_w, view_h, label, title, body);
}

/**
 * @brief Writes one SVG into doc/source/img and remembers its name.
 *
 * @param out      The image directory.
 * @param written  Names written so far; the name is appended.
 * @param name     File name.
 * @param text     Content.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when the file cannot be written.
 */

static int write_svg(const char *out, Strv *written, const char *name, const char *text)
{
	if (sp_fs_write_text(sp_path_join(out, name, NULL), text))
		return -1;

	written->push(name);

	return 0;
}

/**
 * @brief Writes a lockup: the mark and the wordmark optically centred on one line.
 *
 * Computed rather than typed: the mark's box and the cap height are the two
 * numbers that move when the geometry is touched, and a hand-placed
 * translate goes wrong silently the first time either does.
 *
 * @param out         The image directory.
 * @param written     Names written so far.
 * @param name        File name.
 * @param mark_body   The mark to use.
 * @param mark_scale  Scale of the mark.
 * @param word_scale  Scale of the wordmark.
 * @param height      Height of the image.
 * @param gap         Space between the mark and the wordmark.
 * @param pad         Space on the left and on the right.
 * @return 0, or -1 with a pending OSError.
 * @exception OSError when the file cannot be written.
 */

static int lockup(const char *out, Strv *written, const char *name,
		  const char *mark_body, double mark_scale, double word_scale, double height,
		  double gap, double pad)
{
	double mark_h = GEN_IDENTITY_MARK_H * mark_scale;
	double mark_y = (height - mark_h) / 2 - GEN_IDENTITY_MARK_TOP * mark_scale;
	double cap_h = GEN_IDENTITY_CAP_H * word_scale;
	double word_y = (height - cap_h) / 2 - GEN_IDENTITY_CAP_TOP * word_scale;
	double word_x = pad + GEN_IDENTITY_MARK_W * mark_scale + gap;
	Strv *lines = sp_splitlines(mark_body, false);
	Buf *mark = Buf::create();
	double w;
	char *word;
	size_t i;

	word = GenIdentity::wordmark(GEN_IDENTITY_INK, word_x, word_y, word_scale, &w);
	mark->addf("  <g transform=\"translate(%g %g) scale(%g)\">\n", pad, mark_y,
		    mark_scale);

	for (i = 0; i < lines->len; i++) {
		if (i)
			mark->addc('\n');
		mark->addf("  %s", lines->items[i]);
	}

	mark->add("\n  </g>");

	/* The width rounds half to even, as the reference arithmetic does. */

	return write_svg(out, written, name,
		     GenIdentity::svg(nearbyint(word_x + w + pad), height,
				      sp_cat(mark->str(), "\n", word, NULL),
				      sp_contains(name, "horizontal") ? GEN_IDENTITY_NAME :
									GEN_IDENTITY_FULL,
				      GEN_IDENTITY_FULL));
}

/**
 * @brief Program entry: writes the four canonical SVGs.
 *
 * @param argc  Argument count (arguments are ignored).
 * @param argv  Arguments.
 * @return 0, or 1 when a file cannot be written.
 */

int GenIdentity::main(int argc, char **argv)
{
	const char *out = sp_path_join(sp_app_root(), "doc", "source", "img", NULL);
	Strv *written = Strv::create();
	size_t i;

	if (sp_app_help(argc, argv,
			"\n"
			"Writes the SPEARKA identity SVGs into doc/source/img."))
		return 0;

	/* The mark alone: the sidebar (html_logo), and anywhere it stands at 64 px. */

	if (write_svg(out, written, "spearka-mark.svg",
		  GenIdentity::svg(64, 64, GenIdentity::mark_lined(), GEN_IDENTITY_NAME " mark",
				   GEN_IDENTITY_FULL)))
		goto fail;

	/* The favicon, at 16 px, where the line would only muddy the bar. */

	if (write_svg(out, written, "spearka-favicon.svg",
		  GenIdentity::svg(64, 64, GEN_IDENTITY_MARK, GEN_IDENTITY_NAME " mark",
				   GEN_IDENTITY_FULL)))
		goto fail;

	/* Mark + SPEARKA, for use outside the manual (README, slides, banners). */

	if (lockup(out, written, "spearka-logo-horizontal.svg", GEN_IDENTITY_MARK, 0.92, 0.50, 64,
		   16, 6))
		goto fail;

	/*
	 * The landing lockup takes the detailed mark, and no expansion line: the
	 * page prints the full name as its own title just below, and that line
	 * was the last thing here that needed a font to be installed.
	 */

	if (lockup(out, written, "spearka-logo.svg", GenIdentity::mark_lined(), 1.45, 0.72, 104, 26,
		   8))
		goto fail;

	for (i = 0; i < written->len; i++) {
		int64_t size = sp_fs_getsize(sp_path_join(out, written->items[i], NULL));

		if (size < 0)
			goto fail;

		printf("  wrote source/img/%s  (%lld bytes)\n", written->items[i],
		       (long long)size);
	}

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
