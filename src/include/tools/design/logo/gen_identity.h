/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The SPEARKA identity, emitted from one description.
 *
 * The mark: three stages narrowing into one result -- the specification is
 * read, the evidence is weighed, and exactly one action comes out of it. The
 * silhouette is a funnel, wide at the source and single at the result, and
 * the two colours carry that meaning rather than decorating it: warm is the
 * authoritative source, accent is everything derived from it.
 *
 *     spearka-tools gen-identity     # writes the four canonical SVGs into doc/source/img
 *
 * Everything is drawn here rather than typed into the files, because the
 * mark and the wordmark share a stroke weight and a corner radius and those
 * have to move together. The wordmark is monoline geometry, not live text: a
 * logo that renders differently where a font is missing is not a logo.
 */

#ifndef DOC_DESIGN_LOGO_GEN_IDENTITY_H
#define DOC_DESIGN_LOGO_GEN_IDENTITY_H

#include <common/sp.h>

class GenIdentity;

/**
 * @brief Wordmark and monochrome foreground.
 */

#define GEN_IDENTITY_INK "#12263A"

/**
 * @brief Reasoning and the derived result.
 */

#define GEN_IDENTITY_ACCENT "#0E7C9B"

/**
 * @brief The authoritative specification.
 */

#define GEN_IDENTITY_WARM "#D98A2B"

/**
 * @brief Reserved for prose beside the mark, not used in it.
 */

#define GEN_IDENTITY_SUBTITLE "#4A5A6A"

/**
 * @brief The mark, drawn on a 4-unit grid inside the 64 box.
 *
 * Every edge lands on a whole pixel at 16, 32, 48 and 64 px: at 16 px each
 * stage is 4 px tall and the gaps between them exactly 1 px. The three
 * stages keep one height, so the result reads as the last step of a funnel
 * and not as an arrowhead.
 *
 *   specification   x 4..60   y  4..20   warm
 *   reasoning       x 16..48  y 24..40   accent
 *   action          x 20..44  y 44..60   accent, to a single point
 */

#define GEN_IDENTITY_MARK                                                               \
	"  <!-- 1. the specification: the authoritative source -->\n"                   \
	"  <rect x=\"4\" y=\"4\" width=\"56\" height=\"16\" rx=\"4\" fill=\"" GEN_IDENTITY_WARM \
	"\"/>\n"                                                                        \
	"  <!-- 2. the evidence weighed -->\n"                                          \
	"  <rect x=\"16\" y=\"24\" width=\"32\" height=\"16\" rx=\"4\" fill=\""         \
	GEN_IDENTITY_ACCENT "\"/>\n"                                                    \
	"  <!-- 3. the one action -->\n"                                                \
	"  <path fill=\"" GEN_IDENTITY_ACCENT "\" d=\"M20 44 H44 L32 60 Z\"/>"

/**
 * @brief The SPEARKA identity, emitted from one description.
 */

class GenIdentity {
public:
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

	static const char *mark_lined(void);

	/**
	 * @brief One monoline capital of the wordmark, drawn on a 70-unit cap height
	 *        with its baseline at y=80, from its own x origin.
	 *
	 * @param ch       'S', 'P', 'E', 'A', 'R' or 'K'.
	 * @param advance  Receives the letter's advance width.
	 * @return The path data; NULL with a pending KeyError for another letter.
	 * @exception KeyError for a letter that is not drawn.
	 */

	static const char *letter(char ch, double *advance);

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

	static char *wordmark(const char *fill, double x, double y, double scale, double *advance);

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

	static char *svg(double view_w, double view_h, const char *body, const char *label,
			 const char *title);

	/**
	 * @brief Program entry: writes the four canonical SVGs.
	 *
	 * @param argc  Argument count (arguments are ignored).
	 * @param argv  Arguments.
	 * @return 0, or 1 when a file cannot be written.
	 */

	static int main(int argc, char **argv);
};

/**
 * @brief Top of what the mark occupies inside its 64 box.
 */

#define GEN_IDENTITY_MARK_TOP 4

/**
 * @brief Height the mark occupies (y 4..60).
 */

#define GEN_IDENTITY_MARK_H 56

/**
 * @brief Width of the mark's box.
 */

#define GEN_IDENTITY_MARK_W 64

/**
 * @brief Top of the wordmark's cap band.
 */

#define GEN_IDENTITY_CAP_TOP 10

/**
 * @brief Height of the wordmark's cap band.
 */

#define GEN_IDENTITY_CAP_H 70

/**
 * @brief Stroke weight of the wordmark.
 */

#define GEN_IDENTITY_SW 11

/**
 * @brief Letter spacing of the wordmark.
 */

#define GEN_IDENTITY_TRACK 13

/**
 * @brief The short name.
 */

#define GEN_IDENTITY_NAME "SPEARKA"

/**
 * @brief The name with its expansion.
 */

#define GEN_IDENTITY_FULL \
	"SPEARKA \xe2\x80\x94 " GEN_IDENTITY_SUB

/**
 * @brief The expansion alone.
 */

#define GEN_IDENTITY_SUB \
	"Specification-driven Platform for Embedded Agentic Reasoning with Knowledge " \
	"and Adaptation"

#endif
