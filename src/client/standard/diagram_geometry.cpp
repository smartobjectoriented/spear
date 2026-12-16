/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The diagram cells behind a flattened columnar unit, read back out of the
 * store's layout artifact and joined to the unit by page and text.
 */

#include <math.h>
#include <pthread.h>

#include <client/standard/diagram_geometry.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <client/standard/standard_stated_range.h>
#include <client/state/state_paths.h>

/*
 * A cell's name is words; a ruler's is digits. A line of nothing but numbers
 * is the bit ruler above the row, never a field.
 */

#define RULER_LINE "^[\\d\\s]+$"
#define SPACES "\\s+"

/** Revisions whose answers are kept, as most recently used first. */

#define CACHE_SIZE 4

/** The answers kept for the most recently asked revisions. */

struct lru {
	const char *keys[CACHE_SIZE];	/**< "standard_id\n revision", NULL when free */
	void *values[CACHE_SIZE];
	size_t len;
};

static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
static struct lru pages_cache;
static struct lru fingerprint_cache;

/**
 * @brief Looks a key up in a cache and makes it the most recently used.
 *
 * Call with cache_lock held.
 *
 * @param cache  Cache.
 * @param key    Key.
 * @param value  Receives the value when found.
 * @return true when the key is cached.
 */

static bool lru_get(struct lru *cache, const char *key, void **value)
{
	for (size_t i = 0; i < cache->len; i++) {
		if (strcmp(cache->keys[i], key) == 0) {
			const char *k = cache->keys[i];
			void *v = cache->values[i];

			memmove(&cache->keys[1], &cache->keys[0], i * sizeof(cache->keys[0]));
			memmove(&cache->values[1], &cache->values[0], i * sizeof(cache->values[0]));
			cache->keys[0] = k;
			cache->values[0] = v;
			*value = v;

			return true;
		}
	}

	return false;
}

/**
 * @brief Stores a value as the most recently used, evicting the oldest.
 *
 * Call with cache_lock held.
 *
 * @param cache  Cache.
 * @param key    Key.
 * @param value  Value.
 */

static void lru_put(struct lru *cache, const char *key, void *value)
{
	void *existing;

	if (lru_get(cache, key, &existing)) {
		cache->values[0] = value;
		return;
	}

	if (cache->len < CACHE_SIZE)
		cache->len++;

	memmove(&cache->keys[1], &cache->keys[0], (cache->len - 1) * sizeof(cache->keys[0]));
	memmove(&cache->values[1], &cache->values[0], (cache->len - 1) * sizeof(cache->values[0]));
	cache->keys[0] = sp_strdup(key);
	cache->values[0] = value;
}

/**
 * @brief Locates the layout artifact of a revision in the standards store.
 *
 * @param standard_id  Standard.
 * @param revision     Revision of that standard.
 * @return "<standards root>/<standard_id>/<revision>/layout.json".
 */

char *diagram_geometry_layout_path(const char *standard_id, const char *revision)
{
	return sp_path_join(state_paths_standards_root(), standard_id, revision,
			    DIAGRAM_GEOMETRY_LAYOUT_ARTIFACT, NULL);
}

/**
 * @brief Gives the text a page number is keyed by.
 *
 * An integral float names the same page as the integer.
 *
 * @param number  Page number.
 * @return Its key.
 */

static char *page_key(const sp_val *number)
{
	if (spv_is_float(number) && floor(spv_as_float(number, 0.0)) == spv_as_float(number, 0.0))
		return sp_int_str((int64_t)spv_as_float(number, 0.0));

	if (spv_is_int(number) || spv_is_bool(number))
		return sp_int_str(spv_as_int(number, 0));

	return spv_repr(number);
}

/**
 * @brief Reads and parses the layout artifact of a revision.
 *
 * @param standard_id  Standard.
 * @param revision     Revision.
 * @param found        Receives the document; NULL when there is no artifact.
 * @return 0, or -1 with a pending error.
 * @exception JSONDecodeError when the artifact is not valid JSON.
 * @exception OSError when the artifact cannot be read.
 */

static int read_document(const char *standard_id, const char *revision, sp_val **found)
{
	char *path = diagram_geometry_layout_path(standard_id, revision);
	char *text;

	*found = NULL;
	if (!sp_fs_is_file(path))
		return 0;

	text = sp_fs_read_text(path);
	if (!text)
		return -1;

	*found = sp_json_loads(text);
	if (!*found && sp_err())
		return -1;

	return 0;
}

/**
 * @brief Gives every page's blocks, keyed by page number. Read once, never written.
 *
 * @param standard_id  Standard.
 * @param revision     Revision.
 * @return Map of page key to page dict, empty without an artifact; NULL with
 *         a pending error on failure.
 * @exception JSONDecodeError when the artifact is not valid JSON.
 * @exception OSError when the artifact cannot be read.
 */

static Map *pages(const char *standard_id, const char *revision)
{
	char *key = sp_fmt("%s\n%s", standard_id, revision);
	void *cached;
	Map *found;
	sp_val *document, *page;
	size_t index = 0;

	pthread_mutex_lock(&cache_lock);
	if (lru_get(&pages_cache, key, &cached)) {
		pthread_mutex_unlock(&cache_lock);
		return static_cast<Map*>(cached);
	}
	pthread_mutex_unlock(&cache_lock);

	if (read_document(standard_id, revision, &document) < 0)
		return NULL;

	found = Map::create();
	SPV_LIST_FOREACH(spv_get(document, "pages"), page) {
		sp_val *number = spv_has(page, "page") ? spv_get(page, "page")
						       : spv_int((int64_t)index + 1);

		found->set(page_key(number), page);
		index++;
	}

	pthread_mutex_lock(&cache_lock);
	lru_put(&pages_cache, key, found);
	pthread_mutex_unlock(&cache_lock);

	return found;
}

/**
 * @brief Reads the fingerprint of a revision's layout artifact.
 *
 * The answers for the last few revisions asked about are kept, so the
 * artifact is not read again on each call.
 *
 * @param standard_id  Standard.
 * @param revision     Revision of that standard.
 * @return The fingerprint; "" when the revision has no layout artifact or
 *         the artifact records none. NULL with a pending error on failure.
 * @exception JSONDecodeError when the artifact is not valid JSON.
 * @exception OSError when the artifact cannot be read.
 */

const char *diagram_geometry_layout_fingerprint(const char *standard_id, const char *revision)
{
	char *key = sp_fmt("%s\n%s", standard_id, revision);
	void *cached;
	sp_val *document;
	const char *fingerprint;

	pthread_mutex_lock(&cache_lock);
	if (lru_get(&fingerprint_cache, key, &cached)) {
		pthread_mutex_unlock(&cache_lock);
		return static_cast<const char*>(cached);
	}
	pthread_mutex_unlock(&cache_lock);

	if (read_document(standard_id, revision, &document) < 0)
		return NULL;

	fingerprint = document ? spv_str_or(spv_get(document, "layout_fingerprint"), "") : "";

	pthread_mutex_lock(&cache_lock);
	lru_put(&fingerprint_cache, key, (void *)fingerprint);
	pthread_mutex_unlock(&cache_lock);

	return fingerprint;
}

/**
 * @brief Allocates a cell holding the defaults.
 *
 * @return The cell; its required fields are zero until the caller sets them.
 */

Cell *Cell::create()
{
	Cell *self = SP_NEW(Cell);

	self->block = -1;
	self->line = -1;
	self->source_id = "";
	self->range_text = "";

	return self;
}

/**
 * @brief Gives the name a cell is matched by.
 *
 * @return The label in lower case, reduced to its ASCII letters and digits.
 */

char *Cell::key() const
{
	return Re::sub_p("[^a-z0-9]+", 0, "", sp_lower(this->label), 0);
}

/**
 * @brief Gives the horizontal span a cell occupies, which is its identity.
 *
 * @return A list of two numbers: the left and right edges of the box.
 */

sp_val *Cell::column() const
{
	return spv_list_of(2, spv_copy(spv_at(this->bbox, 0)), spv_copy(spv_at(this->bbox, 2)));
}

/**
 * @brief Says where in the layout a cell was read.
 *
 * @return A dict: source_id, page, block, line, bbox, text, range_text.
 */

sp_val *Cell::provenance() const
{
	return spv_dict_of("source_id", this->source_id ? spv_str(this->source_id) : NULL,
			   "page", spv_int(this->page),
			   "block", spv_int(this->block),
			   "line", spv_int(this->line),
			   "bbox", spv_copy(this->bbox),
			   "text", spv_str(this->text),
			   "range_text", spv_str(this->range_text), NULL);
}

/**
 * @brief Collapses white-space runs to one space and trims the ends.
 *
 * @param text  Text; NULL reads as "".
 * @return The normalized text.
 */

static char *normalize(const char *text)
{
	return Re::sub_p(SPACES, 0, " ", sp_strip(text ? text : ""), 0);
}

/**
 * @brief Gives the normalized text of a layout line, its words joined by spaces.
 *
 * @param line  Layout line, a dict.
 * @return The text.
 */

static char *line_text(const sp_val *line)
{
	Strv *parts = Strv::create();
	sp_val *word;

	SPV_LIST_FOREACH(spv_get(line, "words"), word)
		parts->push(spv_str_or(spv_get(word, "text"), ""));

	return normalize(sp_join(" ", parts));
}

/**
 * @brief Gives the box of a layout line: its own, else the union of its words'.
 *
 * @param line   Layout line, a dict.
 * @param words  Its words, a list.
 * @return A list of four numbers; zeros when nothing has a box.
 */

static sp_val *line_box(const sp_val *line, const sp_val *words)
{
	sp_val *word;
	double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	bool any = false;

	if (spv_truthy(spv_get(line, "bbox")))
		return spv_copy(spv_get(line, "bbox"));

	SPV_LIST_FOREACH(words, word) {
		sp_val *b = spv_get(word, "bbox");
		double bx0, by0, bx1, by1;

		if (!spv_truthy(b))
			continue;

		bx0 = spv_as_float(spv_at(b, 0), 0.0);
		by0 = spv_as_float(spv_at(b, 1), 0.0);
		bx1 = spv_as_float(spv_at(b, 2), 0.0);
		by1 = spv_as_float(spv_at(b, 3), 0.0);
		if (!any || bx0 < x0)
			x0 = bx0;
		if (!any || by0 < y0)
			y0 = by0;
		if (!any || bx1 > x1)
			x1 = bx1;
		if (!any || by1 > y1)
			y1 = by1;
		any = true;
	}

	if (!any)
		return spv_list_of(4, spv_float(0.0), spv_float(0.0), spv_float(0.0),
				   spv_float(0.0));

	return spv_list_of(4, spv_float(x0), spv_float(y0), spv_float(x1), spv_float(y1));
}

/**
 * @brief Orders cells top to bottom, then left to right.
 *
 * @param a    First cell.
 * @param b    Second cell.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int cell_cmp(const void *a, const void *b, void *ctx)
{
	const Cell *x = static_cast<const Cell*>(a), *y = static_cast<const Cell*>(b);
	double xy = spv_as_float(spv_at(x->bbox, 1), 0.0);
	double yy = spv_as_float(spv_at(y->bbox, 1), 0.0);
	double xx = spv_as_float(spv_at(x->bbox, 0), 0.0);
	double yx = spv_as_float(spv_at(y->bbox, 0), 0.0);

	if (xy != yy)
		return xy < yy ? -1 : 1;

	if (xx != yx)
		return xx < yx ? -1 : 1;

	return 0;
}

/**
 * @brief Finds the diagram cells whose printed text a flattened unit is made of.
 *
 * A layout line qualifies when its words appear in the unit's own text, so
 * the join is the document's own words, and when exactly one stated range is
 * accepted in it. A line of ruler digits carries no name and is skipped.
 *
 * @param unit         Fetched unit, a dict with "page", "text" and
 *                     "source_id"; anything else yields no cell.
 * @param standard_id  Standard the unit belongs to.
 * @param revision     Revision of that standard.
 * @return The cells, top to bottom then left to right (Cell *); empty
 *         when the unit has no page or text or the revision no layout. NULL
 *         with a pending error on failure.
 * @exception JSONDecodeError when the layout artifact is not valid JSON.
 * @exception OSError when the layout artifact cannot be read.
 */

Vec *diagram_geometry_cells_for_unit(const sp_val *unit, const char *standard_id,
					       const char *revision)
{
	Vec *found = Vec::create();
	Map *all;
	RangeContext *context;
	sp_val *page_number, *page, *block, *line;
	char *flattened;

	if (!spv_is_dict(unit))
		return found;

	page_number = spv_get(unit, "page");
	flattened = normalize(spv_as_str(spv_get(unit, "text")));
	if (!page_number || sp_empty(flattened))
		return found;

	all = pages(standard_id, revision);
	if (!all)
		return NULL;

	page = static_cast<sp_val*>(all->get(page_key(page_number)));
	if (!page)
		return found;

	context = RangeContext::create();
	context->in_bitfield_region = true;

	SPV_LIST_FOREACH(spv_get(page, "blocks"), block) {
		SPV_LIST_FOREACH(spv_get(block, "lines"), line) {
			sp_val *words = spv_get(line, "words");
			char *text = line_text(line);
			Vec *ranges, *accepted;
			const ParsedBitRange *parsed;
			Cell *cell;
			char *label;

			if (sp_empty(text) || Re::match_p(RULER_LINE, 0, text))
				continue;

			if (!sp_contains(flattened, text))
				continue;

			ranges = standard_stated_range_parse_stated_ranges(text, context);
			accepted = Vec::create();
			for (size_t i = 0; ranges && i < ranges->len; i++) {
				const ParsedBitRange *item = static_cast<const ParsedBitRange*>(ranges->items[i]);

				if (item->status == RANGE_STATUS_ACCEPTED)
					accepted->push(ranges->items[i]);
			}

			/*
			 * No range, or more than one, means this line does not name
			 * a single positioned cell and nothing is read from it.
			 */

			if (accepted->len != 1)
				continue;

			parsed = static_cast<const ParsedBitRange*>(accepted->items[0]);
			label = normalize(standard_stated_range_display_label(text, parsed));
			if (sp_empty(label))
				continue;

			cell = Cell::create();
			cell->label = label;
			cell->text = text;
			cell->msb = parsed->high_bit;
			cell->lsb = parsed->low_bit;
			cell->page = spv_as_int(page_number, 0);
			cell->block = spv_as_int(spv_get(block, "block"), -1);
			cell->line = spv_as_int(spv_get(line, "line"), -1);
			cell->bbox = line_box(line, words);
			cell->source_id = spv_has(unit, "source_id")
						  ? spv_as_str(spv_get(unit, "source_id"))
						  : "";
			cell->range_text = parsed->range_text;
			found->push(cell);
		}
	}

	found->sort(cell_cmp, NULL);

	return found;
}

/**
 * @brief Pairs the cells that are separate fields.
 *
 * Cells whose printed columns do not overlap are separate fields.
 *
 * @param cells  Cells of one unit (Cell *).
 * @return Every such pair, the earlier cell first
 *         (struct diagram_geometry_independent_pair *).
 */

Vec *diagram_geometry_independent(const Vec *cells)
{
	Vec *pairs = Vec::create();

	for (size_t i = 0; i < cells->len; i++) {
		const Cell *first = static_cast<const Cell*>(cells->items[i]);
		double low0 = spv_as_float(spv_at(first->bbox, 0), 0.0);
		double low1 = spv_as_float(spv_at(first->bbox, 2), 0.0);

		for (size_t j = i + 1; j < cells->len; j++) {
			const Cell *second = static_cast<const Cell*>(cells->items[j]);
			double high0 = spv_as_float(spv_at(second->bbox, 0), 0.0);
			double high1 = spv_as_float(spv_at(second->bbox, 2), 0.0);

			if (low1 <= high0 || high1 <= low0) {
				struct diagram_geometry_independent_pair *pair =
					SP_NEW(struct diagram_geometry_independent_pair);

				pair->first = first;
				pair->second = second;
				pairs->push(pair);
			}
		}
	}

	return pairs;
}
