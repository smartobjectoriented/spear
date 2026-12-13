/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Renders the Sphinx architecture diagrams and their editable draw.io pages
 * from doc/design/diagrams.json, or checks that the tracked ones are current.
 */

#include <tools/design/generate_diagrams.h>

#include <math.h>

#include <libxml/parser.h>
#include <libxml/tree.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_text.h>

#define W GENERATE_DIAGRAMS_W
#define H GENERATE_DIAGRAMS_H
#define GX GENERATE_DIAGRAMS_GX
#define GY GENERATE_DIAGRAMS_GY
#define M GENERATE_DIAGRAMS_M

static const struct generate_diagrams_colours palette[] = {
	{ "control", "#E8F0F9", "#4875A5", "#16395C" },
	{ "model", "#F0EAF8", "#8063AA", "#4D346D" },
	{ "data", "#E8F4F2", "#45897E", "#1C5B52" },
	{ "norm", "#FFF1DF", "#B57B35", "#70420F" },
	{ "evidence", "#EDF3E4", "#708B45", "#425D25" },
};

static const char *const legend[][2] = {
	{ "control", "Control / orchestration" },
	{ "model", "Model / inference" },
	{ "data", "Tools / context" },
	{ "norm", "Authority / boundary" },
	{ "evidence", "Evidence / outcome" },
};

static const char *const order[] = {
	"Harness", "Security", "Sandbox", "Network", "Cgroup", "Layout",
	"Testing", "Architecture_dark", "Workflow", "Evidence",
	"Final_architecture", "Infrastructure", "Requests", "Mixed",
	"Deployment", "Overview", "Exploration", "Supervision", "Source_architecture",
};

/**
 * @brief A number as the drawing writes it: whole numbers bare, fractional
 *        ones in their shortest form with at least one decimal.
 *
 * @param value     The number.
 * @param is_float  Whether the computation that produced it was fractional.
 * @return The text.
 */

static char *num(double value, bool is_float)
{
	return is_float ? sp_float_repr(value) : sp_fmt("%lld", (long long)value);
}

/**
 * @brief The colours of a node kind.
 *
 * @param kind  "control", "model", "data", "norm" or "evidence".
 * @return The colours; NULL with a pending KeyError for another kind.
 * @exception KeyError for a kind the palette lacks.
 */

const struct generate_diagrams_colours *generate_diagrams_palette(const char *kind)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(palette); i++) {
		if (sp_streq(palette[i].kind, kind))
			return &palette[i];
	}

	return static_cast<const struct generate_diagrams_colours*>(sp_raise(&KeyError, "%s", sp_repr(kind)));
}

/**
 * @brief The node kinds the legend shows, with their labels.
 *
 * @return A list of [kind, label] pairs, in legend order.
 */

const sp_val *generate_diagrams_legend(void)
{
	static sp_val *list;
	size_t i;

	if (list)
		return list;

	list = spv_list();

	for (i = 0; i < SP_ARRAY_LEN(legend); i++)
		spv_append(list, spv_list_of(2, spv_str(legend[i][0]), spv_str(legend[i][1])));

	return list;
}

/**
 * @brief The diagram names, in the order the pages are rendered.
 *
 * @return The names.
 */

const struct sp_strv *generate_diagrams_order(void)
{
	static struct sp_strv *names;
	size_t i;

	if (names)
		return names;

	names = sp_strv_new();

	for (i = 0; i < SP_ARRAY_LEN(order); i++)
		sp_strv_push(names, order[i]);

	return names;
}

/**
 * @brief Wraps text at word boundaries, never breaking a word or a hyphen.
 *
 * @param s      Text.
 * @param width  Longest line.
 * @return The lines; one empty line for an empty text.
 */

struct sp_strv *generate_diagrams_wrap(const char *s, int64_t width)
{
	struct sp_text_wrap_opts opts = SP_TEXT_WRAP_DEFAULTS;
	struct sp_strv *lines;

	opts.width = width;
	opts.break_long_words = false;
	opts.break_on_hyphens = false;
	lines = sp_text_wrap(s, &opts);

	if (!lines || !lines->len)
		return sp_strv_of("", NULL);

	return lines;
}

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

char *generate_diagrams_txt(const char *x, const char *y, const char *value, int64_t size,
			    const char *fill, const char *weight, const char *anchor)
{
	return sp_fmt("<text x=\"%s\" y=\"%s\" font-family=\"Arial, DejaVu Sans, sans-serif\" "
		      "font-size=\"%lld\" font-weight=\"%s\" fill=\"%s\" "
		      "text-anchor=\"%s\">%s</text>",
		      x, y, (long long)size, weight, fill, anchor, sp_html_escape(value, true));
}

/**
 * @brief Places the nodes of a diagram on its grid.
 *
 * @param nodes  The nodes of a specification.
 * @return The layout.
 */

struct generate_diagrams_layout generate_diagrams_layout(const sp_val *nodes)
{
	struct generate_diagrams_layout result;
	int64_t cols = INT64_MIN, rows = INT64_MIN, span;
	double offset;
	sp_val *n;

	SPV_LIST_FOREACH(nodes, n) {
		int64_t col = spv_as_int(spv_at(n, 1), 0), row = spv_as_int(spv_at(n, 2), 0);

		if (col + 1 > cols)
			cols = col + 1;
		if (row + 1 > rows)
			rows = row + 1;
	}

	span = cols * W + (cols - 1) * GX;
	result.width = 2 * M + span > 1020 ? 2 * M + span : 1020;
	offset = (double)(result.width - span) / 2;
	result.boxes = sp_map_new();

	SPV_LIST_FOREACH(nodes, n) {
		struct generate_diagrams_box *box = SP_NEW(struct generate_diagrams_box);

		box->x = offset + (double)(spv_as_int(spv_at(n, 1), 0) * (W + GX));
		box->y = 114 + spv_as_int(spv_at(n, 2), 0) * (H + GY);
		sp_map_set(result.boxes, spv_as_str(spv_at(n, 0)), box);
	}

	result.bottom = 114 + rows * H + (rows - 1) * GY;

	return result;
}

/**
 * @brief Where the arrow between two boxes leaves the first and reaches the second.
 *
 * @param a    Box the edge starts from.
 * @param b    Box the edge ends at.
 * @param out  Receives x1, y1, x2, y2.
 * @return 0; -1 with a pending ValueError for an edge from a box to itself.
 * @exception ValueError "self edge" when both boxes are at the same place.
 */

int generate_diagrams_endpoints(const struct generate_diagrams_box *a,
				const struct generate_diagrams_box *b, double out[4])
{
	double ax = a->x + W / 2.0, ay = (double)a->y + H / 2.0;
	double bx = b->x + W / 2.0, by = (double)b->y + H / 2.0;
	double dx = bx - ax, dy = by - ay;
	double tx, ty, t;

	if (dx == 0 && dy == 0)
		return SP_RAISE_INT(&ValueError, "self edge");

	tx = dx != 0 ? W / 2.0 / fabs(dx) : INFINITY;
	ty = dy != 0 ? H / 2.0 / fabs(dy) : INFINITY;
	t = ty < tx ? ty : tx;
	out[0] = ax + dx * t;
	out[1] = ay + dy * t;
	out[2] = bx - dx * t;
	out[3] = by - dy * t;

	return 0;
}

/**
 * @brief Refuses a specification whose nodes collide or whose edges cross a box.
 *
 * @param spec  One specification.
 * @return 0; -1 with a pending ValueError.
 * @exception ValueError "<name>: duplicate node or position", "<name>: unknown
 *            edge endpoint", "<name>: edge a->b crosses c".
 */

int generate_diagrams_validate(const sp_val *spec)
{
	const char *name = spv_as_str(spv_at(spec, 0));
	const sp_val *nodes = spv_at(spec, 3), *edges = spv_at(spec, 4);
	struct sp_set *keys = sp_set_new(), *positions = sp_set_new();
	struct generate_diagrams_layout layout;
	sp_val *n, *edge;

	SPV_LIST_FOREACH(nodes, n) {
		sp_set_add(keys, spv_as_str(spv_at(n, 0)));
		sp_set_add(positions, sp_fmt("%s,%s", spv_to_str(spv_at(n, 1)),
					     spv_to_str(spv_at(n, 2))));
	}

	if (sp_set_len(keys) != spv_len(nodes) || sp_set_len(positions) != spv_len(nodes))
		return SP_RAISE_INT(&ValueError, "%s: duplicate node or position", name);

	layout = generate_diagrams_layout(nodes);

	SPV_LIST_FOREACH(edges, edge) {
		const char *a = spv_as_str(spv_at(edge, 0)), *b = spv_as_str(spv_at(edge, 1));
		struct generate_diagrams_box *box;
		const char *key;
		double p[4];

		if (!sp_map_has(layout.boxes, a) || !sp_map_has(layout.boxes, b))
			return SP_RAISE_INT(&ValueError, "%s: unknown edge endpoint", name);

		if (generate_diagrams_endpoints(static_cast<const struct generate_diagrams_box*>(sp_map_get(layout.boxes, a)),
						static_cast<const struct generate_diagrams_box*>(sp_map_get(layout.boxes, b)), p))
			return -1;

		SP_MAP_FOREACH(layout.boxes, key, box) {
			int step;

			if (sp_streq(key, a) || sp_streq(key, b))
				continue;

			for (step = 1; step < 100; step++) {
				double at_x = p[0] + (p[2] - p[0]) * step / 100;
				double at_y = p[1] + (p[3] - p[1]) * step / 100;

				if (box->x + 2 < at_x && at_x < box->x + W - 2 &&
				    box->y + 2 < at_y && at_y < box->y + H - 2)
					return SP_RAISE_INT(&ValueError, "%s: edge %s->%s crosses %s",
							    name, a, b, key);
			}
		}
	}

	return 0;
}

/**
 * @brief Writes a list of strings as a list literal: ['a', 'b'].
 *
 * @param items  The strings.
 * @return The literal.
 */

static char *strv_repr(const struct sp_strv *items)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	sp_buf_addc(buf, '[');

	for (i = 0; i < items->len; i++) {
		if (i)
			sp_buf_add(buf, ", ");
		sp_buf_add(buf, sp_repr(items->items[i]));
	}

	sp_buf_addc(buf, ']');

	return sp_buf_str(buf);
}

/**
 * @brief Width a legend entry takes: at least 145, more for a long label.
 *
 * @param label     The entry's label.
 * @param is_float  Set when the width is the fractional estimate.
 * @return The width.
 */

static double legend_width(const char *label, bool *is_float)
{
	double estimate = 19 + (double)sp_cplen(label) * 6.7 + 16;

	*is_float = estimate > 145;

	return *is_float ? estimate : 145;
}

/**
 * @brief Renders one diagram as an SVG document.
 *
 * @param spec  One specification.
 * @return The SVG text, ending with a newline; NULL with a pending ValueError.
 * @exception ValueError "<name>/<key>: too much text [...] [...]" when a box
 *            cannot hold its title and body.
 */

char *generate_diagrams_render_svg(const sp_val *spec)
{
	const char *name = spv_as_str(spv_at(spec, 0)), *title = spv_as_str(spv_at(spec, 1));
	const char *sub = spv_as_str(spv_at(spec, 2)), *note = spv_as_str(spv_at(spec, 5));
	const sp_val *nodes = spv_at(spec, 3), *edges = spv_at(spec, 4);
	struct generate_diagrams_layout layout = generate_diagrams_layout(nodes);
	int64_t width = layout.width, bottom = layout.bottom, height;
	struct sp_strv *parts = sp_strv_new(), *foot;
	double lx = M;
	bool lx_float = false;
	sp_val *edge, *n, *entry;
	size_t i;

	foot = generate_diagrams_wrap(note, width > 1100 ? 128 : 106);
	height = bottom + 72 + (int64_t)foot->len * 19;
	sp_strv_push(parts, sp_fmt("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%lld\" "
				   "height=\"%lld\" viewBox=\"0 0 %lld %lld\" role=\"img\">",
				   (long long)width, (long long)height, (long long)width,
				   (long long)height));
	sp_strv_push(parts, sp_fmt("<title>%s</title><desc>%s</desc>", sp_html_escape(title, true),
				   sp_html_escape(sp_cat(sub, " ", note, NULL), true)));
	sp_strv_push(parts, "<defs><marker id=\"arrow\" viewBox=\"0 0 10 10\" refX=\"9\" refY=\"5\" "
			    "markerWidth=\"6\" markerHeight=\"6\" orient=\"auto-start-reverse\">"
			    "<path d=\"M0 0 L10 5 L0 10 Z\" fill=\"#64788D\"/></marker></defs>");
	sp_strv_push(parts, sp_fmt("<rect width=\"%lld\" height=\"%lld\" rx=\"12\" fill=\"#FFFFFF\"/>",
				   (long long)width, (long long)height));
	sp_strv_push(parts, sp_fmt("<rect x=\"0\" y=\"0\" width=\"%lld\" height=\"6\" rx=\"3\" "
				   "fill=\"#254C70\"/>", (long long)width));
	sp_strv_push(parts, generate_diagrams_txt("34", "38", title, 26, "#16395C", "700", "start"));
	sp_strv_push(parts, generate_diagrams_txt("34", "64", sub, 15, "#536579", "400", "start"));

	SPV_LIST_FOREACH(edges, edge) {
		double p[4];

		if (generate_diagrams_endpoints(static_cast<const struct generate_diagrams_box*>(sp_map_get(layout.boxes, spv_as_str(spv_at(edge, 0)))),
						static_cast<const struct generate_diagrams_box*>(sp_map_get(layout.boxes, spv_as_str(spv_at(edge, 1)))),
						p))
			return NULL;

		sp_strv_push(parts, sp_fmt("<path d=\"M%.2f %.2f L%.2f %.2f\" fill=\"none\" "
					   "stroke=\"#64788D\" stroke-width=\"2\" "
					   "marker-end=\"url(#arrow)\"/>", p[0], p[1], p[2], p[3]));
	}

	SPV_LIST_FOREACH(nodes, n) {
		const char *key = spv_as_str(spv_at(n, 0));
		const struct generate_diagrams_box *box = static_cast<const struct generate_diagrams_box*>(sp_map_get(layout.boxes, key));
		const struct generate_diagrams_colours *colours;
		struct sp_strv *titles, *lines;
		double x = box->x;
		int64_t y = box->y, yy;

		colours = generate_diagrams_palette(spv_as_str(spv_at(n, 5)));
		if (!colours)
			return NULL;

		sp_strv_push(parts, sp_fmt("<rect x=\"%s\" y=\"%lld\" width=\"%d\" height=\"%d\" "
					   "rx=\"9\" fill=\"%s\" stroke=\"%s\" stroke-width=\"1.5\"/>",
					   num(x, true), (long long)y, W, H, colours->bg,
					   colours->stroke));
		sp_strv_push(parts, sp_fmt("<rect x=\"%s\" y=\"%lld\" width=\"4\" height=\"%d\" "
					   "rx=\"2\" fill=\"%s\"/>", num(x + 1, true),
					   (long long)(y + 9), H - 18, colours->stroke));
		titles = generate_diagrams_wrap(spv_as_str(spv_at(n, 3)), 27);
		lines = generate_diagrams_wrap(spv_as_str(spv_at(n, 4)), 31);

		if (titles->len > 2 || lines->len > 4 ||
		    (int64_t)(titles->len * 20 + lines->len * 18) > H - 10)
			return static_cast<char*>(sp_raise(&ValueError, "%s/%s: too much text %s %s", name, key,
					strv_repr(titles), strv_repr(lines)));

		yy = y + 22;

		for (i = 0; i < titles->len; i++) {
			sp_strv_push(parts, generate_diagrams_txt(num(x + 13, true),
								  num((double)yy, false),
								  titles->items[i], 16, colours->ink,
								  "700", "start"));
			yy += 20;
		}

		yy += 3;

		for (i = 0; i < lines->len; i++) {
			sp_strv_push(parts, generate_diagrams_txt(num(x + 13, true),
								  num((double)yy, false),
								  lines->items[i], 14, "#24364A", "400",
								  "start"));
			yy += 18;
		}
	}

	SPV_LIST_FOREACH(generate_diagrams_legend(), entry) {
		const struct generate_diagrams_colours *colours;
		const char *label = spv_as_str(spv_at(entry, 1));
		bool w_float;
		double w;

		colours = generate_diagrams_palette(spv_as_str(spv_at(entry, 0)));
		sp_strv_push(parts, sp_fmt("<rect x=\"%s\" y=\"%lld\" width=\"13\" height=\"13\" "
					   "rx=\"3\" fill=\"%s\" stroke=\"%s\"/>", num(lx, lx_float),
					   (long long)(bottom + 22), colours->bg, colours->stroke));
		sp_strv_push(parts, generate_diagrams_txt(num(lx + 19, lx_float),
							  num((double)(bottom + 33), false), label,
							  12, "#536579", "400", "start"));
		w = legend_width(label, &w_float);
		lx += w;
		lx_float = lx_float || w_float;
	}

	sp_strv_push(parts, sp_fmt("<line x1=\"%d\" x2=\"%lld\" y1=\"%lld\" y2=\"%lld\" "
				   "stroke=\"#D7E0E8\"/>", M, (long long)(width - M),
				   (long long)(bottom + 47), (long long)(bottom + 47)));

	for (i = 0; i < foot->len; i++)
		sp_strv_push(parts, generate_diagrams_txt("34", num((double)(bottom + 66 + (int64_t)i * 19),
								    false),
							  foot->items[i], 14, "#536579", "400",
							  "start"));

	sp_strv_push(parts, "</svg>");

	return sp_cat(sp_join("\n", parts), "\n", NULL);
}

/**
 * @brief Sets the attributes of an element from a dict of strings, in order.
 *
 * @param node   The element.
 * @param attrs  The attributes; NULL for none.
 */

static void set_attrs(xmlNodePtr node, const sp_val *attrs)
{
	const char *key;
	sp_val *value;

	if (!attrs)
		return;

	SPV_DICT_FOREACH(attrs, key, value)
		xmlNewProp(node, BAD_CAST key, BAD_CAST spv_as_str(value));
}

/**
 * @brief Adds a child element with attributes.
 *
 * @param parent  The parent element.
 * @param tag     The child's tag.
 * @param attrs   Its attributes, a dict of strings; NULL for none.
 * @return The child.
 */

static xmlNodePtr sub_element(xmlNodePtr parent, const char *tag, const sp_val *attrs)
{
	xmlNodePtr node = xmlNewChild(parent, NULL, BAD_CAST tag, NULL);

	set_attrs(node, attrs);

	return node;
}

/**
 * @brief Adds an mxCell element under a draw.io root.
 *
 * @param root   Parent element (an xmlNodePtr).
 * @param id     The cell's id.
 * @param attrs  Further attributes as a dict of strings, in order; may be NULL.
 * @return The new element (an xmlNodePtr).
 */

void *generate_diagrams_cell(void *root, const char *id, const sp_val *attrs)
{
	xmlNodePtr c = sub_element(static_cast<xmlNodePtr>(root), "mxCell", spv_dict_of("id", spv_str(id), NULL));

	set_attrs(c, attrs);

	return c;
}

/**
 * @brief Adds the mxGeometry of a cell.
 *
 * @param c      The cell (an xmlNodePtr).
 * @param attrs  The geometry's attributes as a dict of strings, in order;
 *               as="geometry" is added after them.
 */

void generate_diagrams_geo(void *c, const sp_val *attrs)
{
	xmlNodePtr g = sub_element(static_cast<xmlNodePtr>(c), "mxGeometry", attrs);

	xmlNewProp(g, BAD_CAST "as", BAD_CAST "geometry");
}

/**
 * @brief Escapes an attribute value for the draw.io file.
 *
 * Besides the markup characters, carriage returns, newlines and tabs become
 * character references so that they survive a reparse.
 *
 * @param buf    Output.
 * @param value  Raw value.
 */

static void escape_attr(struct sp_buf *buf, const char *value)
{
	const char *p;

	for (p = value; *p; p++) {
		switch (*p) {
		case '&':
			sp_buf_add(buf, "&amp;");
			break;
		case '<':
			sp_buf_add(buf, "&lt;");
			break;
		case '>':
			sp_buf_add(buf, "&gt;");
			break;
		case '"':
			sp_buf_add(buf, "&quot;");
			break;
		case '\r':
			sp_buf_add(buf, "&#13;");
			break;
		case '\n':
			sp_buf_add(buf, "&#10;");
			break;
		case '\t':
			sp_buf_add(buf, "&#09;");
			break;
		default:
			sp_buf_addc(buf, *p);
		}
	}
}

/**
 * @brief Writes an element and its children, one per line, indented by two
 *        spaces per level; an element without children closes itself as " />".
 *
 * @param buf    Output.
 * @param node   The element.
 * @param level  Its depth below the document element.
 */

static void serialize(struct sp_buf *buf, xmlNodePtr node, int level)
{
	xmlAttrPtr attr;
	xmlNodePtr child;
	bool has_children = false;

	sp_buf_addf(buf, "<%s", (const char *)node->name);

	for (attr = node->properties; attr; attr = attr->next) {
		xmlChar *value = xmlNodeListGetRawString(node->doc, attr->children, 1);

		sp_buf_addf(buf, " %s=\"", (const char *)attr->name);
		escape_attr(buf, value ? (const char *)value : "");
		sp_buf_addc(buf, '"');
		xmlFree(value);
	}

	for (child = node->children; child; child = child->next) {
		if (child->type != XML_ELEMENT_NODE)
			continue;

		if (!has_children)
			sp_buf_addc(buf, '>');

		has_children = true;
		sp_buf_addf(buf, "\n%s", sp_repeat("  ", (size_t)level + 1));
		serialize(buf, child, level + 1);
	}

	if (has_children)
		sp_buf_addf(buf, "\n%s</%s>", sp_repeat("  ", (size_t)level),
			    (const char *)node->name);
	else
		sp_buf_add(buf, " />");
}

/**
 * @brief Adds a str attribute to a dict of attributes.
 *
 * @param attrs  The dict.
 * @param key    Attribute name.
 * @param value  Its text.
 */

static void put(sp_val *attrs, const char *key, const char *value)
{
	spv_set(attrs, key, spv_str(value));
}

/**
 * @brief The draw.io file holding one page per diagram.
 *
 * @param specs  The specifications, in page order.
 * @return The XML text, indented by two spaces and ending with a newline.
 */

char *generate_diagrams_drawio(const sp_val *specs)
{
	xmlNodePtr mx = xmlNewNode(NULL, BAD_CAST "mxfile");
	struct sp_buf *buf = sp_buf_new();
	sp_val *spec;

	xmlNewProp(mx, BAD_CAST "host", BAD_CAST "spear-doc");
	xmlNewProp(mx, BAD_CAST "type", BAD_CAST "device");

	SPV_LIST_FOREACH(specs, spec) {
		const char *name = spv_as_str(spv_at(spec, 0)), *title = spv_as_str(spv_at(spec, 1));
		const char *sub = spv_as_str(spv_at(spec, 2)), *note = spv_as_str(spv_at(spec, 5));
		const sp_val *nodes = spv_at(spec, 3), *edges = spv_at(spec, 4);
		struct generate_diagrams_layout layout = generate_diagrams_layout(nodes);
		int64_t width = layout.width, bottom = layout.bottom;
		struct { const char *key, *value; int64_t y, h, size; } texts[3] = {
			{ "title", title, 12, 34, 26 },
			{ "subtitle", sub, 50, 35, 15 },
			{ "note", note, bottom + 40, 58, 14 },
		};
		xmlNodePtr d, g, root, c;
		double lx = M;
		bool lx_float = false;
		sp_val *attrs, *n, *entry, *edge;
		size_t i;

		d = sub_element(mx, "diagram", spv_dict_of("name", spv_str(name),
							   "id", spv_str(sp_lower(name)), NULL));
		attrs = spv_dict();
		put(attrs, "background", "#ffffff");
		put(attrs, "grid", "0");
		put(attrs, "page", "1");
		put(attrs, "pageWidth", num((double)width, false));
		put(attrs, "pageHeight", num((double)(bottom + 110), false));
		put(attrs, "pageScale", "1");
		g = sub_element(d, "mxGraphModel", attrs);
		root = sub_element(g, "root", NULL);
		generate_diagrams_cell(root, "0", NULL);
		generate_diagrams_cell(root, "1", spv_dict_of("parent", spv_str("0"), NULL));

		for (i = 0; i < SP_ARRAY_LEN(texts); i++) {
			attrs = spv_dict();
			put(attrs, "value", sp_html_escape(texts[i].value, true));
			put(attrs, "vertex", "1");
			put(attrs, "parent", "1");
			put(attrs, "style",
			    sp_fmt("text;html=1;whiteSpace=wrap;align=left;verticalAlign=middle;"
				   "fontSize=%lld;fontColor=#16395C;%s", (long long)texts[i].size,
				   sp_streq(texts[i].key, "title") ? "fontStyle=1;" : ""));
			c = static_cast<xmlNodePtr>(generate_diagrams_cell(root, texts[i].key, attrs));
			attrs = spv_dict();
			put(attrs, "x", num(M, false));
			put(attrs, "y", num((double)texts[i].y, false));
			put(attrs, "width", num((double)(width - 2 * M), false));
			put(attrs, "height", num((double)texts[i].h, false));
			generate_diagrams_geo(c, attrs);
		}

		SPV_LIST_FOREACH(nodes, n) {
			const char *key = spv_as_str(spv_at(n, 0));
			const struct generate_diagrams_colours *colours;
			const struct generate_diagrams_box *box;

			colours = generate_diagrams_palette(spv_as_str(spv_at(n, 5)));
			attrs = spv_dict();
			put(attrs, "value", sp_cat("<b>", sp_html_escape(spv_as_str(spv_at(n, 3)), true),
						   "</b><br>",
						   sp_html_escape(spv_as_str(spv_at(n, 4)), true), NULL));
			put(attrs, "vertex", "1");
			put(attrs, "parent", "1");
			put(attrs, "style",
			    sp_fmt("rounded=1;html=1;whiteSpace=wrap;align=left;verticalAlign=middle;"
				   "spacing=10;fontSize=15;fillColor=%s;strokeColor=%s;fontColor=%s;",
				   colours->bg, colours->stroke, colours->ink));
			c = static_cast<xmlNodePtr>(generate_diagrams_cell(root, key, attrs));
			box = static_cast<const struct generate_diagrams_box*>(sp_map_get(layout.boxes, key));
			attrs = spv_dict();
			put(attrs, "x", num(box->x, true));
			put(attrs, "y", num((double)box->y, false));
			put(attrs, "width", num(W, false));
			put(attrs, "height", num(H, false));
			generate_diagrams_geo(c, attrs);
		}

		i = 0;

		SPV_LIST_FOREACH(generate_diagrams_legend(), entry) {
			const char *label = spv_as_str(spv_at(entry, 1));
			const struct generate_diagrams_colours *colours;
			bool w_float;
			double w;

			colours = generate_diagrams_palette(spv_as_str(spv_at(entry, 0)));
			attrs = spv_dict();
			put(attrs, "value", "");
			put(attrs, "vertex", "1");
			put(attrs, "parent", "1");
			put(attrs, "style", sp_fmt("rounded=1;fillColor=%s;strokeColor=%s;",
						   colours->bg, colours->stroke));
			c = static_cast<xmlNodePtr>(generate_diagrams_cell(root, sp_fmt("legend%zu", i), attrs));
			attrs = spv_dict();
			put(attrs, "x", num(lx, lx_float));
			put(attrs, "y", num((double)(bottom + 22), false));
			put(attrs, "width", "13");
			put(attrs, "height", "13");
			generate_diagrams_geo(c, attrs);
			w = legend_width(label, &w_float);
			attrs = spv_dict();
			put(attrs, "value", sp_html_escape(label, true));
			put(attrs, "vertex", "1");
			put(attrs, "parent", "1");
			put(attrs, "style", "text;html=1;align=left;verticalAlign=middle;fontSize=12;"
					    "fontColor=#536579;");
			c = static_cast<xmlNodePtr>(generate_diagrams_cell(root, sp_fmt("legendtext%zu", i), attrs));
			attrs = spv_dict();
			put(attrs, "x", num(lx + 19, lx_float));
			put(attrs, "y", num((double)(bottom + 17), false));
			put(attrs, "width", num(w - 19, w_float));
			put(attrs, "height", "23");
			generate_diagrams_geo(c, attrs);
			lx += w;
			lx_float = lx_float || w_float;
			i++;
		}

		i = 0;

		SPV_LIST_FOREACH(edges, edge) {
			attrs = spv_dict();
			put(attrs, "edge", "1");
			put(attrs, "parent", "1");
			put(attrs, "source", spv_as_str(spv_at(edge, 0)));
			put(attrs, "target", spv_as_str(spv_at(edge, 1)));
			put(attrs, "style", "endArrow=block;endFill=1;strokeColor=#64788D;"
					    "strokeWidth=2;html=1;");
			c = static_cast<xmlNodePtr>(generate_diagrams_cell(root, sp_fmt("edge%zu", i), attrs));
			generate_diagrams_geo(c, spv_dict_of("relative", spv_str("1"), NULL));
			i++;
		}
	}

	serialize(buf, mx, 0);
	xmlFreeNode(mx);
	sp_buf_addc(buf, '\n');

	return sp_buf_str(buf);
}

/**
 * @brief Refuses a text that is not well-formed XML.
 *
 * @param content  The text.
 * @return 0; -1 with a pending ParseError.
 * @exception ParseError with the parser's message.
 */

static int parse_check(const char *content)
{
	xmlDocPtr doc = xmlReadMemory(content, (int)strlen(content), NULL, NULL,
				      XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING |
				      XML_PARSE_HUGE);
	const xmlError *error;

	if (doc) {
		xmlFreeDoc(doc);

		return 0;
	}

	error = xmlGetLastError();

	return SP_RAISE_INT(&ValueError, "ParseError: %s",
			    error && error->message ? sp_rstrip(error->message) : "not well-formed");
}

/**
 * @brief Program entry: renders or checks every diagram file.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--check].
 * @return 0 on success, 1 on a stale file or an invalid specification, 2 on
 *         a command-line mistake.
 */

int generate_diagrams_main(int argc, char **argv)
{
	struct sp_args *ap = sp_args_new(NULL);
	const char *root = sp_path_join(sp_app_root(), "doc", "design", NULL);
	const char *out = sp_path_join(sp_app_root(), "doc", "source", "img", NULL);
	const struct sp_strv *names = generate_diagrams_order();
	sp_val *args, *specs, *by_name, *spec, *ordered;
	struct sp_strv *paths = sp_strv_new(), *contents = sp_strv_new();
	struct sp_set *wanted = sp_set_from_strv(names), *have = sp_set_new();
	const char *text;
	bool check;
	size_t i;

	sp_args_add(ap, "--check", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_STORE_TRUE }));
	args = sp_args_parse_argv(ap, argc, argv);
	if (!args)
		return sp_args_exit_code();

	check = sp_args_get_bool(args, "check");
	text = sp_fs_read_text(sp_path_join(root, "diagrams.json", NULL));
	if (!text)
		goto fail;

	specs = sp_json_loads(text);
	if (!specs)
		goto fail;

	by_name = spv_dict();

	SPV_LIST_FOREACH(specs, spec) {
		spv_set(by_name, spv_as_str(spv_at(spec, 0)), spec);
		sp_set_add(have, spv_as_str(spv_at(spec, 0)));
	}

	if (!sp_set_eq(have, wanted) || spv_len(by_name) != spv_len(specs)) {
		sp_raise(&AssertionError, "%s", "");
		goto fail;
	}

	ordered = spv_list();

	for (i = 0; i < names->len; i++)
		spv_append(ordered, spv_get(by_name, names->items[i]));

	SPV_LIST_FOREACH(ordered, spec) {
		if (generate_diagrams_validate(spec))
			goto fail;
	}

	SPV_LIST_FOREACH(ordered, spec) {
		char *svg = generate_diagrams_render_svg(spec);

		if (!svg)
			goto fail;

		sp_strv_push(paths, sp_path_join(out, sp_cat("SPEAR-", spv_as_str(spv_at(spec, 0)),
							     ".svg", NULL), NULL));
		sp_strv_push(contents, svg);
	}

	sp_strv_push(paths, sp_path_join(out, "spear.drawio", NULL));
	sp_strv_push(contents, generate_diagrams_drawio(ordered));

	/*
	 * The hand-laid-out overview is the approved vector source; the grid
	 * package map and detailed flow diagrams remain editable in draw.io.
	 */

	text = sp_fs_read_text(sp_path_join(root, "architecture_overview.svg", NULL));
	if (!text)
		goto fail;

	sp_strv_push(paths, sp_path_join(out, "SPEAR-Architecture-01.svg", NULL));
	sp_strv_push(contents, text);

	for (i = 0; i < paths->len; i++) {
		if (parse_check(contents->items[i]))
			goto fail;

		if (check) {
			char *current = sp_fs_is_file(paths->items[i]) ?
					sp_fs_read_text(paths->items[i]) : NULL;

			if (!current)
				sp_err_clear();

			if (!current || !sp_streq(current, contents->items[i])) {
				fprintf(stderr, "stale diagram: %s\n", paths->items[i]);

				return 1;
			}
		} else if (sp_fs_write_text(paths->items[i], contents->items[i])) {
			goto fail;
		}
	}

	printf("%zu diagram pages and %zu XML artifacts %s\n", spv_len(ordered), paths->len,
	       check ? "verified" : "generated");

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
