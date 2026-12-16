/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Derived page geometry for a standard, kept beside the canonical corpus:
 * word boxes read from a local Poppler run, validated and fingerprinted.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <client/standard/standard_layout.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <client/standard/standard_schema.h>

SP_EXC_DEFINE(StandardLayoutError, RuntimeError);

/* Levels of the rows of a Poppler TSV listing. */

#define LEVEL_PAGE 1
#define LEVEL_BLOCK 3
#define LEVEL_LINE 4
#define LEVEL_WORD 5

/** A marker word Poppler emits around page content, never printed text. */

#define MARKER "^###[A-Z]+###$"

/**
 * @brief Rounds a number to three decimals, the exact decimal value deciding.
 *
 * @param x  Number to round.
 * @return The nearest number with three decimals.
 */

static double round3(double x)
{
	char text[512];

	snprintf(text, sizeof(text), "%.3f", x);

	return strtod(text, NULL);
}

/**
 * @brief Parses a coordinate and refuses one that is not finite.
 *
 * @param value  Text of the coordinate.
 * @param out    Receives the number.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the text is not a number.
 * @exception StandardLayoutError "layout coordinate is not finite".
 */

static int parse_finite(const char *value, double *out)
{
	if (!sp_parse_float(sp_strip(value), out))
		return SP_RAISE_INT(&ValueError, "could not convert string to float: %s",
				    sp_repr(value));

	if (!isfinite(*out))
		return SP_RAISE_INT(&StandardLayoutError, "layout coordinate is not finite");

	return 0;
}

/**
 * @brief Builds a rounded box from a row's left, top, width and height.
 *
 * @param columns  Columns of the TSV row; items 6 to 9 are read.
 * @return A list x0, y0, x1, y1; NULL with a pending error on failure.
 * @exception ValueError when a coordinate is not a number.
 * @exception StandardLayoutError when a coordinate is not finite or an
 *            extent is negative.
 */

static sp_val *bbox(const Strv *columns)
{
	double x0, y0, w, h;

	if (parse_finite(columns->items[6], &x0) < 0 || parse_finite(columns->items[7], &y0) < 0 ||
	    parse_finite(columns->items[8], &w) < 0 || parse_finite(columns->items[9], &h) < 0)
		return NULL;

	if (w < 0 || h < 0)
		return static_cast<sp_val*>(sp_raise(&StandardLayoutError, "layout box has a negative extent"));

	return spv_list_of(4, spv_float(round3(x0)), spv_float(round3(y0)),
			   spv_float(round3(x0 + w)), spv_float(round3(y0 + h)));
}

/**
 * @brief Extracts word-level geometry for every page, from a local Poppler run.
 *
 * @param pdf_path    PDF to read; a leading "~" is expanded.
 * @param pdf_sha256  Hash of that PDF, recorded in the artifact.
 * @return The artifact, a dict: schema_version, artifact_version,
 *         layout_extractor_version, source_pdf_sha256, page_count, word_count,
 *         pages, layout_fingerprint. Each page holds its number, its size
 *         box and its blocks of lines of words. NULL with a pending error on
 *         failure.
 * @exception StandardLayoutError when the path is not a regular local file,
 *            the extractor is unavailable or fails, or its output is
 *            malformed or holds no page.
 */

sp_val *standard_layout_extract_layout(const char *pdf_path, const char *pdf_sha256)
{
	char *source = sp_path_expanduser(pdf_path);
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *completed;
	Strv *rows;
	sp_val *pages = spv_list();
	sp_val *page = NULL, *block = NULL, *line = NULL;
	sp_val *artifact, *entry;
	int64_t word_count = 0;
	char *fingerprint;

	if (!sp_fs_is_file(source) || sp_fs_is_link(source))
		return static_cast<sp_val*>(sp_raise(&StandardLayoutError, "PDF path must name a regular local file"));

	opts.stdout_mode = SP_PROC_PIPE;
	opts.stderr_mode = SP_PROC_PIPE;
	opts.text = true;
	opts.timeout = 600;
	opts.raise_timeout = true;
	completed = sp_proc_run(Strv::of("pdftotext", "-tsv", "-enc", "UTF-8", source, "-", NULL),
				&opts);
	if (!completed) {
		if (sp_err_is(&OSError) || sp_err_is(&TimeoutExpired)) {
			char *message = sp_strdup(sp_err_msg());

			sp_err_clear();
			return static_cast<sp_val*>(sp_raise(&StandardLayoutError, "layout extraction unavailable: %s",
					message));
		}

		return NULL;
	}

	if (completed->returncode != 0)
		return static_cast<sp_val*>(sp_raise(&StandardLayoutError, "layout extraction failed"));

	rows = sp_splitlines(completed->out, false);
	for (size_t i = 1; i < rows->len; i++) {
		Strv *columns = sp_split(rows->items[i], "\t");
		int64_t level, number;
		const char *text;

		if (columns->len < 12)
			continue;

		if (!sp_parse_int(sp_strip(columns->items[0]), &level) ||
		    !sp_parse_int(sp_strip(columns->items[1]), &number))
			return static_cast<sp_val*>(sp_raise(&StandardLayoutError,
					"layout row has a malformed level or page"));

		text = columns->items[11];

		if (level == LEVEL_PAGE) {
			double width, height;

			/*
			 * Poppler leaves the previous page's coordinates in a page
			 * row's left/top; only its width and height are meaningful.
			 * Word coordinates are given in a page frame whose origin is
			 * (0, 0).
			 */

			if (parse_finite(columns->items[8], &width) < 0 ||
			    parse_finite(columns->items[9], &height) < 0)
				return NULL;

			if (width <= 0 || height <= 0)
				return static_cast<sp_val*>(sp_raise(&StandardLayoutError,
						"page has no positive extent"));

			page = spv_dict_of("page", spv_int(number),
					   "size", spv_list_of(4, spv_float(0.0), spv_float(0.0),
							       spv_float(round3(width)),
							       spv_float(round3(height))),
					   "blocks", spv_list(), NULL);
			spv_append(pages, page);
			block = NULL;
			line = NULL;
		} else if (!page) {
			return static_cast<sp_val*>(sp_raise(&StandardLayoutError,
					"layout row appeared before any page"));
		} else if (level == LEVEL_BLOCK) {
			sp_val *blocks = spv_get(page, "blocks");
			sp_val *box = bbox(columns);

			if (!box)
				return NULL;

			block = spv_dict_of("block", spv_int((int64_t)spv_len(blocks)), "bbox", box,
					    "lines", spv_list(), NULL);
			spv_append(blocks, block);
			line = NULL;
		} else if (level == LEVEL_LINE && block) {
			sp_val *lines = spv_get(block, "lines");
			sp_val *box = bbox(columns);

			if (!box)
				return NULL;

			line = spv_dict_of("line", spv_int((int64_t)spv_len(lines)), "bbox", box,
					   "words", spv_list(), NULL);
			spv_append(lines, line);
		} else if (level == LEVEL_WORD && line && !Re::match_p(MARKER, 0, text)) {
			sp_val *box = bbox(columns);

			if (!box)
				return NULL;

			spv_append(spv_get(line, "words"),
				   spv_dict_of("text", spv_str(text), "bbox", box, NULL));
		}
	}

	if (spv_len(pages) == 0)
		return static_cast<sp_val*>(sp_raise(&StandardLayoutError, "layout extraction produced no pages"));

	SPV_LIST_FOREACH(pages, entry) {
		sp_val *b, *l;

		SPV_LIST_FOREACH(spv_get(entry, "blocks"), b) {
			SPV_LIST_FOREACH(spv_get(b, "lines"), l)
				word_count += (int64_t)spv_len(spv_get(l, "words"));
		}
	}

	artifact = spv_dict_of(
		"schema_version", spv_int(1),
		"artifact_version", spv_int(STANDARD_LAYOUT_LAYOUT_ARTIFACT_VERSION),
		"layout_extractor_version", spv_str(STANDARD_LAYOUT_LAYOUT_EXTRACTOR_VERSION),
		"source_pdf_sha256", pdf_sha256 ? spv_str(pdf_sha256) : NULL,
		"page_count", spv_int((int64_t)spv_len(pages)),
		"word_count", spv_int(word_count),
		"pages", pages, NULL);
	fingerprint = standard_schema_sha256_json(spv_dict_of(
		"artifact_version", spv_int(STANDARD_LAYOUT_LAYOUT_ARTIFACT_VERSION),
		"layout_extractor_version", spv_str(STANDARD_LAYOUT_LAYOUT_EXTRACTOR_VERSION),
		"pages", pages, NULL));
	if (!fingerprint)
		return NULL;

	spv_set_str(artifact, "layout_fingerprint", fingerprint);

	return artifact;
}

/**
 * @brief Serializes an artifact the way it is stored.
 *
 * @param artifact  Artifact to serialize.
 * @return Its canonical JSON bytes; data is NULL with a pending error on
 *         failure.
 * @exception ValueError when the artifact holds a NaN or an infinity.
 */

struct sp_bytes standard_layout_layout_bytes(const sp_val *artifact)
{
	return standard_schema_canonical_json(artifact);
}
