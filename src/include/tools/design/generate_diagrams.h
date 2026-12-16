/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Renders the Sphinx architecture diagrams and their editable draw.io pages.
 *
 * The JSON specification (doc/design/diagrams.json) is canonical. No GUI,
 * network or font installation is required. Re-run after editing it; with
 * --check the tracked files are compared instead of written.
 *
 * A specification is a list [name, title, subtitle, nodes, edges, note]; a
 * node is [key, column, row, title, body, kind] and an edge [from, to].
 */

#ifndef DOC_DESIGN_GENERATE_DIAGRAMS_H
#define DOC_DESIGN_GENERATE_DIAGRAMS_H

#include <common/sp.h>

class GenerateDiagrams;

/**
 * @brief Width of a node box.
 */

#define GENERATE_DIAGRAMS_W 254

/**
 * @brief Height of a node box.
 */

#define GENERATE_DIAGRAMS_H 116

/**
 * @brief Horizontal gap between two columns of boxes.
 */

#define GENERATE_DIAGRAMS_GX 44

/**
 * @brief Vertical gap between two rows of boxes.
 */

#define GENERATE_DIAGRAMS_GY 56

/**
 * @brief Margin around the drawing.
 */

#define GENERATE_DIAGRAMS_M 34

/**
 * @brief Colours of one node kind.
 */

struct generate_diagrams_colours {
	const char *kind;
	const char *bg;     /**< Fill. */
	const char *stroke; /**< Border and side bar. */
	const char *ink;    /**< Title text. */
};

/**
 * @brief Renders the Sphinx architecture diagrams and their draw.io pages.
 */

class GenerateDiagrams {
public:
	/**
	 * @brief The colours of a node kind.
	 *
	 * @param kind  "control", "model", "data", "norm" or "evidence".
	 * @return The colours; NULL with a pending KeyError for another kind.
	 * @exception KeyError for a kind the palette lacks.
	 */

	static const struct generate_diagrams_colours *palette(const char *kind);

	/**
	 * @brief The node kinds the legend shows, with their labels.
	 *
	 * @return A list of [kind, label] pairs, in legend order.
	 */

	static const sp_val *legend(void);

	/**
	 * @brief The diagram names, in the order the pages are rendered.
	 *
	 * @return The names.
	 */

	static const Strv *order(void);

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
	 * @brief Places the nodes of a diagram on its grid.
	 *
	 * @param nodes  The nodes of a specification.
	 * @return The layout.
	 */

	static struct generate_diagrams_layout layout(const sp_val *nodes);

	/**
	 * @brief Where the arrow between two boxes leaves the first and reaches the second.
	 *
	 * @param a    Box the edge starts from.
	 * @param b    Box the edge ends at.
	 * @param out  Receives x1, y1, x2, y2.
	 * @return 0; -1 with a pending ValueError for an edge from a box to itself.
	 * @exception ValueError "self edge" when both boxes are at the same place.
	 */

	static int endpoints(const struct generate_diagrams_box *a,
			     const struct generate_diagrams_box *b, double out[4]);

	/**
	 * @brief Refuses a specification whose nodes collide or whose edges cross a box.
	 *
	 * @param spec  One specification.
	 * @return 0; -1 with a pending ValueError.
	 * @exception ValueError "<name>: duplicate node or position", "<name>: unknown
	 *            edge endpoint", "<name>: edge a->b crosses c".
	 */

	static int validate(const sp_val *spec);

	/**
	 * @brief Renders one diagram as an SVG document.
	 *
	 * @param spec  One specification.
	 * @return The SVG text, ending with a newline; NULL with a pending ValueError.
	 * @exception ValueError "<name>/<key>: too much text [...] [...]" when a box
	 *            cannot hold its title and body.
	 */

	static char *render_svg(const sp_val *spec);

	/**
	 * @brief Adds an mxCell element under a draw.io root.
	 *
	 * @param root   Parent element (an xmlNodePtr).
	 * @param id     The cell's id.
	 * @param attrs  Further attributes as a dict of strings, in order; may be NULL.
	 * @return The new element (an xmlNodePtr).
	 */

	static void *cell(void *root, const char *id, const sp_val *attrs);

	/**
	 * @brief Adds the mxGeometry of a cell.
	 *
	 * @param c      The cell (an xmlNodePtr).
	 * @param attrs  The geometry's attributes as a dict of strings, in order;
	 *               as="geometry" is added after them.
	 */

	static void geo(void *c, const sp_val *attrs);

	/**
	 * @brief The draw.io file holding one page per diagram.
	 *
	 * @param specs  The specifications, in page order.
	 * @return The XML text, indented by two spaces and ending with a newline.
	 */

	static char *drawio(const sp_val *specs);

	/**
	 * @brief Program entry: renders or checks every diagram file.
	 *
	 * @param argc  Argument count.
	 * @param argv  Arguments: [--check].
	 * @return 0 on success, 1 on a stale file or an invalid specification, 2 on
	 *         a command-line mistake.
	 */

	static int main(int argc, char **argv);
};

/**
 * @brief Where a layout puts the boxes.
 */

struct generate_diagrams_layout {
	int64_t width;        /**< Width of the drawing. */
	int64_t bottom;       /**< Lowest edge of the last row of boxes. */
	Map *boxes; /**< Node key -> struct generate_diagrams_box *. */
};

/**
 * @brief Top-left corner of a box: x is fractional, y always whole.
 */

struct generate_diagrams_box {
	double x;
	int64_t y;
};

#endif
