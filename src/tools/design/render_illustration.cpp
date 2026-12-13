/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Renders the opening architecture illustration from
 * doc/design/illustration_spec.json, or checks that the tracked SVG is current.
 */

#include <tools/design/render_illustration.h>

#include <math.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_text.h>

#define W RENDER_ILLUSTRATION_W
#define H RENDER_ILLUSTRATION_H
#define GX RENDER_ILLUSTRATION_GX
#define GY RENDER_ILLUSTRATION_GY
#define M RENDER_ILLUSTRATION_M
#define COLS RENDER_ILLUSTRATION_COLS

static const struct render_illustration_colours palette[] = {
	{ "control", "#E8F0F9", "#4875A5", "#16395C" },
	{ "model", "#F0EAF8", "#8063AA", "#4D346D" },
	{ "data", "#E8F4F2", "#45897E", "#1C5B52" },
	{ "norm", "#FFF1DF", "#B57B35", "#70420F" },
	{ "evidence", "#EDF3E4", "#708B45", "#425D25" },
	{ "actor", "#F2F4F6", "#8A97A5", "#3D4A57" },
	{ "route", "#FFFFFF", "#254C70", "#16395C" },
};

/**
 * @brief A whole number as the drawing writes it.
 *
 * @param value  The number.
 * @return Its decimal text.
 */

static char *inum(int64_t value)
{
	return sp_fmt("%lld", (long long)value);
}

/**
 * @brief The colours of a box kind.
 *
 * @param kind  "control", "model", "data", "norm", "evidence", "actor" or "route".
 * @return The colours; NULL with a pending KeyError for another kind.
 * @exception KeyError for a kind the palette lacks.
 */

const struct render_illustration_colours *render_illustration_palette(const char *kind)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(palette); i++) {
		if (sp_streq(palette[i].kind, kind))
			return &palette[i];
	}

	return static_cast<const struct render_illustration_colours*>(sp_raise(&KeyError, "%s", sp_repr(kind)));
}

/**
 * @brief Wraps text at word boundaries, never breaking a word or a hyphen.
 *
 * @param s      Text.
 * @param width  Longest line.
 * @return The lines; one empty line for an empty text.
 */

struct sp_strv *render_illustration_wrap(const char *s, int64_t width)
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

char *render_illustration_txt(const char *x, const char *y, const char *value, int64_t size,
			      const char *fill, const char *weight, const char *anchor)
{
	return sp_fmt("<text x=\"%s\" y=\"%s\" font-family=\"DejaVu Sans, Arial, sans-serif\" "
		      "font-size=\"%lld\" font-weight=\"%s\" fill=\"%s\" "
		      "text-anchor=\"%s\">%s</text>",
		      x, y, (long long)size, weight, fill, anchor, sp_html_escape(value, true));
}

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

struct sp_strv *render_illustration_box(const char *key, int64_t x, int64_t y, const char *title,
					const char *body, const char *kind, bool dashed)
{
	const struct render_illustration_colours *colours = render_illustration_palette(kind);
	struct sp_strv *parts, *lines;
	int64_t yy;
	size_t i;

	if (!colours)
		return NULL;

	parts = sp_strv_new();
	sp_strv_push(parts, sp_fmt("<rect x=\"%lld\" y=\"%lld\" width=\"%d\" height=\"%d\" rx=\"9\" "
				   "fill=\"%s\" stroke=\"%s\" stroke-width=\"1.5\"%s/>",
				   (long long)x, (long long)y, W, H, colours->bg, colours->stroke,
				   dashed ? " stroke-dasharray=\"6 4\"" : ""));
	sp_strv_push(parts, sp_fmt("<rect x=\"%lld\" y=\"%lld\" width=\"4\" height=\"%d\" rx=\"2\" "
				   "fill=\"%s\"/>", (long long)(x + 1), (long long)(y + 8), H - 16,
				   colours->stroke));
	yy = y + 24;
	lines = render_illustration_wrap(title, 26);

	for (i = 0; i < lines->len && i < 2; i++) {
		sp_strv_push(parts, render_illustration_txt(inum(x + 14), inum(yy), lines->items[i],
							    16, colours->ink, "700", "start"));
		yy += 19;
	}

	yy += 2;
	lines = render_illustration_wrap(body, 30);

	for (i = 0; i < lines->len && i < 3; i++) {
		sp_strv_push(parts, render_illustration_txt(inum(x + 14), inum(yy), lines->items[i],
							    13, "#24364A", "400", "start"));
		yy += 17;
	}

	return parts;
}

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

struct sp_strv *render_illustration_group(const char *label, int64_t x, int64_t y, int64_t w,
					  int64_t h, const struct sp_strv *lines)
{
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	sp_strv_push(parts, sp_fmt("<rect x=\"%lld\" y=\"%lld\" width=\"%lld\" height=\"%lld\" "
				   "rx=\"14\" fill=\"none\" stroke=\"#B7C3CF\" stroke-width=\"2\" "
				   "stroke-dasharray=\"10 6\"/>", (long long)x, (long long)y,
				   (long long)w, (long long)h));
	sp_strv_push(parts, render_illustration_txt(inum(x + 16), inum(y + 30), label, 18,
						    "#16395C", "700", "start"));

	for (i = 0; i < lines->len; i++)
		sp_strv_push(parts, render_illustration_txt(inum(x + 16),
							    inum(y + h - 14 - (int64_t)i * 18),
							    lines->items[i], 13, "#536579", "400",
							    "start"));

	return parts;
}

/**
 * @brief Top-left corner of a placed box.
 */

struct point {
	int64_t x;
	int64_t y;
};

/**
 * @brief Records where a box was placed.
 *
 * @param boxes  Key -> struct point *.
 * @param key    The box's key.
 * @param x      Left edge.
 * @param y      Top edge.
 */

static void place(struct sp_map *boxes, const char *key, int64_t x, int64_t y)
{
	struct point *pos = SP_NEW(struct point);

	pos->x = x;
	pos->y = y;
	sp_map_set(boxes, key, pos);
}

/**
 * @brief Centre of a placed box.
 *
 * @param boxes  Key -> struct point *.
 * @param key    The box's key.
 * @param cx     Receives the abscissa.
 * @param cy     Receives the ordinate.
 * @return 0; -1 with a pending KeyError when no box has that key.
 * @exception KeyError for an unknown key.
 */

static int center(const struct sp_map *boxes, const char *key, double *cx, double *cy)
{
	const struct point *pos = static_cast<const struct point*>(sp_map_get(boxes, key));

	if (!pos)
		return SP_RAISE_INT(&KeyError, "%s", sp_repr(key));

	*cx = (double)pos->x + W / 2.0;
	*cy = (double)pos->y + H / 2.0;

	return 0;
}

/**
 * @brief Draws an arrow from the border of one box to the border of another,
 *        with an optional label at its middle.
 *
 * @param parts  Elements drawn so far; the arrow is appended.
 * @param boxes  Key -> struct point *.
 * @param a      Key of the box the arrow leaves.
 * @param b      Key of the box it reaches.
 * @param label  Text beside the arrow; NULL or "" for none.
 * @return 0; -1 with a pending KeyError for an unknown box.
 * @exception KeyError for an unknown key.
 */

static int edge(struct sp_strv *parts, const struct sp_map *boxes, const char *a, const char *b,
		const char *label)
{
	double ax, ay, bx, by, dx, dy, tx, ty, t, x1, y1, x2, y2;

	if (center(boxes, a, &ax, &ay) || center(boxes, b, &bx, &by))
		return -1;

	dx = bx - ax;
	dy = by - ay;
	tx = dx != 0 ? W / 2.0 / fabs(dx) : 1e9;
	ty = dy != 0 ? H / 2.0 / fabs(dy) : 1e9;
	t = ty < tx ? ty : tx;
	x1 = ax + dx * t;
	y1 = ay + dy * t;
	x2 = bx - dx * t;
	y2 = by - dy * t;
	sp_strv_push(parts, sp_fmt("<path d=\"M%.1f %.1f L%.1f %.1f\" fill=\"none\" "
				   "stroke=\"#64788D\" stroke-width=\"2\" "
				   "marker-end=\"url(#arrow)\"/>", x1, y1, x2, y2));

	if (!sp_empty(label))
		sp_strv_push(parts, render_illustration_txt(sp_float_repr((x1 + x2) / 2 + 6),
							    sp_float_repr((y1 + y2) / 2 - 6),
							    label, 12, "#536579", "400", "start"));

	return 0;
}

/**
 * @brief Draws a list of [key, path, title, body, kind] boxes.
 *
 * @param parts   Elements drawn so far; the boxes are appended.
 * @param boxes   Key -> struct point *, completed with the new boxes.
 * @param list    The boxes of the spec.
 * @param x0      Left edge of the first column.
 * @param y0      Top edge of the first row.
 * @param cols    Columns of the layout.
 * @param dashed  1 to dash every frame, 0 for none, -1 to dash the boxes
 *                whose path is null.
 * @return 0; -1 with a pending KeyError for an unknown kind.
 * @exception KeyError for a kind the palette lacks.
 */

static int draw_boxes(struct sp_strv *parts, struct sp_map *boxes, const sp_val *list,
		      int64_t x0, int64_t y0, int64_t cols, int dashed)
{
	int64_t i = 0;
	sp_val *item;

	SPV_LIST_FOREACH(list, item) {
		int64_t col = i % cols, row = i / cols;
		int64_t x = x0 + col * (W + GX), y = y0 + row * (H + GY);
		const char *key = spv_as_str(spv_at(item, 0));
		bool dash = dashed < 0 ? spv_is_none(spv_at(item, 1)) : dashed > 0;
		struct sp_strv *bp;

		bp = render_illustration_box(key, x, y, spv_as_str(spv_at(item, 2)),
					     spv_as_str(spv_at(item, 3)),
					     spv_as_str(spv_at(item, 4)), dash);
		if (!bp)
			return -1;

		sp_strv_extend(parts, bp);
		place(boxes, key, x, y);
		i++;
	}

	return 0;
}

/**
 * @brief Renders the illustration as an SVG document.
 *
 * @param spec  The parsed illustration_spec.json.
 * @return The SVG text, ending with a newline; NULL with a pending error.
 * @exception KeyError for a box kind the palette lacks or an edge naming an
 *            unknown box.
 */

char *render_illustration_render(const sp_val *spec)
{
	struct sp_map *boxes = sp_map_new();
	struct sp_strv *parts = sp_strv_new(), *foot;
	const sp_val *cont = spv_get(spec, "container"), *srv = spv_get(spec, "server");
	int64_t rows, cont_w, cont_h, srv_x, srv_w, srv_rows, srv_h, height, width, ext_y, yy;
	sp_val *pair;
	size_t i;

	/* Layout: container on the left (4 columns of blocks), server on the right. */

	rows = ((int64_t)spv_len(spv_get(cont, "boxes")) + COLS - 1) / COLS;
	cont_w = COLS * W + (COLS - 1) * GX + 2 * M;
	cont_h = rows * H + (rows - 1) * GY + 130;
	srv_x = cont_w + 120;
	srv_w = W + 2 * M;
	srv_rows = (int64_t)spv_len(spv_get(srv, "boxes"));
	srv_h = srv_rows * H + (srv_rows - 1) * GY + 130;
	height = cont_h > srv_h ? cont_h : srv_h;
	height = (height > 900 ? height : 900) + 220;
	width = srv_x + srv_w + M;
	sp_strv_push(parts, sp_fmt("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%lld\" "
				   "height=\"%lld\" viewBox=\"0 0 %lld %lld\" role=\"img\">",
				   (long long)width, (long long)height, (long long)width,
				   (long long)height));
	sp_strv_push(parts, sp_fmt("<title>%s</title>",
				   sp_html_escape(spv_get_str(spec, "title"), true)));
	sp_strv_push(parts, sp_fmt("<desc>%s %s</desc>",
				   sp_html_escape(spv_get_str(spec, "subtitle"), true),
				   sp_html_escape(spv_get_str(spec, "note"), true)));
	sp_strv_push(parts, "<defs><marker id=\"arrow\" viewBox=\"0 0 10 10\" refX=\"9\" refY=\"5\" "
			    "markerWidth=\"6\" markerHeight=\"6\" orient=\"auto-start-reverse\">"
			    "<path d=\"M0 0 L10 5 L0 10 Z\" fill=\"#64788D\"/></marker></defs>");
	sp_strv_push(parts, sp_fmt("<rect width=\"%lld\" height=\"%lld\" rx=\"12\" fill=\"#FFFFFF\"/>",
				   (long long)width, (long long)height));
	sp_strv_push(parts, sp_fmt("<rect x=\"0\" y=\"0\" width=\"%lld\" height=\"6\" rx=\"3\" "
				   "fill=\"#254C70\"/>", (long long)width));
	sp_strv_push(parts, render_illustration_txt(inum(M), "46", spv_get_str(spec, "title"), 26,
						    "#16395C", "700", "start"));
	sp_strv_push(parts, render_illustration_txt(inum(M), "72", spv_get_str(spec, "subtitle"),
						    15, "#536579", "400", "start"));

	/* Container group. */

	sp_strv_extend(parts, render_illustration_group(
		spv_get_str(cont, "label"), M - 14, 100, cont_w + 28, cont_h,
		sp_strv_of("spear -> container shell -> spear-chat inside the container",
			   "General Implementation Path: classification -> coding core -> SpearHost",
			   NULL)));
	if (draw_boxes(parts, boxes, spv_get(cont, "boxes"), M, 150, COLS, -1))
		return NULL;

	/* Server group. */

	sp_strv_extend(parts, render_illustration_group(
		spv_get_str(srv, "label"), srv_x - 14, 100, srv_w + 28, srv_h,
		sp_strv_of("llama-server on :8010; embedding over SSH", NULL)));
	if (draw_boxes(parts, boxes, spv_get(srv, "boxes"), srv_x, 150, 1, 0))
		return NULL;

	/* External actors. */

	ext_y = 150 + srv_rows * (H + GY) + 40;
	if (draw_boxes(parts, boxes, spv_get(spec, "external"), srv_x, ext_y, 1, 1))
		return NULL;

	SPV_LIST_FOREACH(spv_get(cont, "edges"), pair) {
		if (edge(parts, boxes, spv_as_str(spv_at(pair, 0)), spv_as_str(spv_at(pair, 1)),
			 NULL))
			return NULL;
	}

	SPV_LIST_FOREACH(spv_get(spec, "cross_edges"), pair) {
		if (edge(parts, boxes, spv_as_str(spv_at(pair, 0)), spv_as_str(spv_at(pair, 1)),
			 spv_as_str(spv_at(pair, 2))))
			return NULL;
	}

	/* Footnote. */

	yy = height - 120;
	foot = render_illustration_wrap(spv_get_str(spec, "note"), 150);

	for (i = 0; i < foot->len; i++) {
		sp_strv_push(parts, render_illustration_txt(inum(M), inum(yy), foot->items[i], 14,
							    "#536579", "400", "start"));
		yy += 19;
	}

	sp_strv_push(parts, "</svg>");

	return sp_cat(sp_join("\n", parts), "\n", NULL);
}

/**
 * @brief Program entry: writes or checks the illustration's SVG.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--check].
 * @return 0 on success, 1 when the tracked SVG is stale or the spec cannot
 *         be read, 2 on a command-line mistake.
 */

int render_illustration_main(int argc, char **argv)
{
	struct sp_args *ap = sp_args_new(NULL);
	const char *root = sp_path_join(sp_app_root(), "doc", "design", NULL);
	const char *out = sp_path_join(sp_app_root(), "doc", "source", "img", NULL);
	char *text, *svg, *svg_path, *current;
	sp_val *args, *spec;

	sp_args_add(ap, "--check", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_STORE_TRUE }));
	args = sp_args_parse_argv(ap, argc, argv);
	if (!args)
		return sp_args_exit_code();

	text = sp_fs_read_text(sp_path_join(root, "illustration_spec.json", NULL));
	if (!text)
		goto fail;

	spec = sp_json_loads(text);
	if (!spec)
		goto fail;

	svg = render_illustration_render(spec);
	if (!svg)
		goto fail;

	svg_path = sp_path_join(out, sp_replace(spv_get_str(spec, "output"), ".png", ".svg"), NULL);

	if (sp_args_get_bool(args, "check")) {
		current = sp_fs_is_file(svg_path) ? sp_fs_read_text(svg_path) : NULL;

		if (!current)
			sp_err_clear();

		if (!current || !sp_streq(current, svg)) {
			fprintf(stderr, "stale illustration svg: %s\n", svg_path);

			return 1;
		}

		printf("illustration verified: %s\n", sp_path_basename(svg_path));

		return 0;
	}

	if (sp_fs_write_text(svg_path, svg))
		goto fail;

	/*
	 * No SVG-to-PNG converter is used: the SVG is the rendered deliverable
	 * and the committed PNG stays as the approved raster.
	 */

	printf("illustration svg written: %s (PNG unchanged: no SVG-to-PNG converter available)\n",
	       svg_path);

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
