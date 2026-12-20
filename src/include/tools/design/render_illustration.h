/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Renders the opening architecture illustration from its tracked spec.
 *
 * doc/design/illustration_spec.json is the canonical, editable source of
 * SPEARKA-Architecture-Illustration-01.svg; the committed PNG of the same name
 * stays the approved raster, as no SVG-to-PNG converter is used. No GUI,
 * network or font installation is required. Re-run after editing the spec:
 *
 *     $ spearka-tools render-illustration
 *     $ spearka-tools render-illustration --check
 */

#ifndef DOC_DESIGN_RENDER_ILLUSTRATION_H
#define DOC_DESIGN_RENDER_ILLUSTRATION_H

#include <common/sp.h>

class RenderIllustration;

/**
 * @brief Width of a box.
 */

#define RENDER_ILLUSTRATION_W 250

/**
 * @brief Height of a box.
 */

#define RENDER_ILLUSTRATION_H 96

/**
 * @brief Horizontal gap between two columns of boxes.
 */

#define RENDER_ILLUSTRATION_GX 40

/**
 * @brief Vertical gap between two rows of boxes.
 */

#define RENDER_ILLUSTRATION_GY 48

/**
 * @brief Margin around the drawing.
 */

#define RENDER_ILLUSTRATION_M 40

/**
 * @brief Columns of boxes in the container group.
 */

#define RENDER_ILLUSTRATION_COLS 4

/**
 * @brief Colours of one box kind.
 */

struct render_illustration_colours {
	const char *kind;
	const char *bg;     /**< Fill. */
	const char *stroke; /**< Border and side bar. */
	const char *ink;    /**< Title text. */
};

/**
 * @brief Renders the opening architecture illustration from its tracked spec.
 */

class RenderIllustration {
public:
	/**
	 * @brief The colours of a box kind.
	 *
	 * @param kind  "control", "model", "data", "norm", "evidence", "actor" or "route".
	 * @return The colours; NULL with a pending KeyError for another kind.
	 * @exception KeyError for a kind the palette lacks.
	 */

	static const struct render_illustration_colours *palette(const char *kind);

	/**
	 * @brief Wraps text at word boundaries, never breaking a word or a hyphen.
	 *
	 * @param s      Text.
	 * @param width  Longest line.
	 * @return The lines; one empty line for an empty text.
	 */

	static Strv *wrap(const char *s, int64_t width);

	/**
	 * @brief One SVG text element, its value escaped.
	 *
	 * @param x       Abscissa, as it is written.
	 * @param y       Ordinate, as it is written.
	 * @param value   Text shown.
	 * @param size    Font size (15 by default).
	 * @param fill    Colour ("#24364A" by default).
	 * @param weight  Font weight ("400" by default).
	 * @param anchor  Text anchor ("start" by default).
	 * @return The element.
	 */

	static char *txt(const char *x, const char *y, const char *value, int64_t size,
			 const char *fill, const char *weight, const char *anchor);

	/**
	 * @brief The elements of one box: its frame, its side bar, two lines of
	 *        title and three of body at most.
	 *
	 * @param key     The box's key (unused in the drawing).
	 * @param x       Left edge.
	 * @param y       Top edge.
	 * @param title   Title.
	 * @param body    Body text.
	 * @param kind    Palette entry.
	 * @param dashed  Draw the frame dashed.
	 * @return The elements; NULL with a pending KeyError for an unknown kind.
	 * @exception KeyError for a kind the palette lacks.
	 */

	static Strv *box(const char *key, int64_t x, int64_t y, const char *title,
			 const char *body, const char *kind, bool dashed);

	/**
	 * @brief The elements of a dashed group frame, its label at the top and its
	 *        lines at the bottom, the first line lowest.
	 *
	 * @param label  Heading of the group.
	 * @param x      Left edge.
	 * @param y      Top edge.
	 * @param w      Width.
	 * @param h      Height.
	 * @param lines  Footer lines.
	 * @return The elements.
	 */

	static Strv *group(const char *label, int64_t x, int64_t y, int64_t w, int64_t h,
			   const Strv *lines);

	/**
	 * @brief Renders the illustration as an SVG document.
	 *
	 * @param spec  The parsed illustration_spec.json.
	 * @return The SVG text, ending with a newline; NULL with a pending error.
	 * @exception KeyError for a box kind the palette lacks or an edge naming an
	 *            unknown box.
	 */

	static char *render(const sp_val *spec);

	/**
	 * @brief Program entry: writes or checks the illustration's SVG.
	 *
	 * @param argc  Argument count.
	 * @param argv  Arguments: [--check].
	 * @return 0 on success, 1 when the tracked SVG is stale or the spec cannot
	 *         be read, 2 on a command-line mistake.
	 */

	static int main(int argc, char **argv);
};

#endif
