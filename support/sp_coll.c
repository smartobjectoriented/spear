/* SPDX-License-Identifier: Apache-2.0 */
/* The vector, the insertion-ordered hash map and the string set. */

#include "sp_coll.h"

struct sp_vec *sp_vec_new(void)
{
	return SP_NEW(struct sp_vec);
}

void sp_vec_push(struct sp_vec *v, void *item)
{
	if (v->len == v->cap) {
		v->cap = v->cap ? v->cap * 2 : 8;
		v->items = sp_realloc(v->items, v->cap * sizeof(*v->items));
	}

	v->items[v->len++] = item;
}

void sp_vec_extend(struct sp_vec *v, const struct sp_vec *other)
{
	size_t i, n = other ? other->len : 0;

	for (i = 0; i < n; i++)
		sp_vec_push(v, other->items[i]);
}

void sp_vec_insert(struct sp_vec *v, int64_t index, void *item)
{
	int64_t end = index;

	sp_slice_bounds(v->len, &index, &end);
	sp_vec_push(v, NULL);
	memmove(v->items + index + 1, v->items + index, (v->len - 1 - (size_t)index) * sizeof(*v->items));
	v->items[index] = item;
}

void *sp_vec_pop(struct sp_vec *v, int64_t index)
{
	void *item;

	if (index < 0)
		index += (int64_t)v->len;

	if (index < 0 || index >= (int64_t)v->len)
		return sp_raise(&IndexError, "pop index out of range");

	item = v->items[index];
	memmove(v->items + index, v->items + index + 1, (v->len - 1 - (size_t)index) * sizeof(*v->items));
	v->len--;

	return item;
}

void *sp_vec_at(const struct sp_vec *v, int64_t index)
{
	if (!v)
		return NULL;

	if (index < 0)
		index += (int64_t)v->len;

	if (index < 0 || index >= (int64_t)v->len)
		return NULL;

	return v->items[index];
}

void sp_vec_clear(struct sp_vec *v)
{
	v->len = 0;
}

struct sp_vec *sp_vec_slice(const struct sp_vec *v, int64_t start, int64_t end)
{
	struct sp_vec *out = sp_vec_new();
	int64_t i;

	if (!v)
		return out;

	sp_slice_bounds(v->len, &start, &end);

	for (i = start; i < end; i++)
		sp_vec_push(out, v->items[i]);

	return out;
}

struct sp_vec *sp_vec_copy(const struct sp_vec *v)
{
	return sp_vec_slice(v, 0, SP_END);
}

void sp_vec_reverse(struct sp_vec *v)
{
	size_t i;

	for (i = 0; i < v->len / 2; i++) {
		void *tmp = v->items[i];

		v->items[i] = v->items[v->len - 1 - i];
		v->items[v->len - 1 - i] = tmp;
	}
}

ssize_t sp_vec_index(const struct sp_vec *v, const void *item)
{
	size_t i;

	for (i = 0; v && i < v->len; i++)
		if (v->items[i] == item)
			return (ssize_t)i;

	return -1;
}

/**
 * @brief Sorts pointers in place with a stable merge sort.
 *
 * @param items    Pointers to sort.
 * @param scratch  Work area of at least len slots.
 * @param len      Number of pointers.
 * @param cmp      Ordering of two items.
 * @param ctx      Passed to cmp.
 */

static void merge_sort(void **items, void **scratch, size_t len, sp_cmp_fn cmp, void *ctx)
{
	size_t mid = len / 2, i = 0, j = mid, k = 0;

	if (len < 2)
		return;

	merge_sort(items, scratch, mid, cmp, ctx);
	merge_sort(items + mid, scratch, len - mid, cmp, ctx);

	/* Taking the left item on ties is what keeps the sort stable. */

	while (i < mid && j < len)
		scratch[k++] = cmp(items[j], items[i], ctx) < 0 ? items[j++] : items[i++];

	while (i < mid)
		scratch[k++] = items[i++];

	while (j < len)
		scratch[k++] = items[j++];

	memcpy(items, scratch, len * sizeof(*items));
}

void sp_vec_sort(struct sp_vec *v, sp_cmp_fn cmp, void *ctx)
{
	if (v->len < 2)
		return;

	merge_sort(v->items, SP_NEW_N(void *, v->len), v->len, cmp, ctx);
}

/**
 * @brief Hashes a key with FNV-1a.
 *
 * @param key  Key, not NULL.
 * @return The hash.
 */

static uint64_t hash_key(const char *key)
{
	uint64_t h = 1469598103934665603ULL;

	for (; *key; key++)
		h = (h ^ (unsigned char)*key) * 1099511628211ULL;

	return h;
}

/**
 * @brief Rebuilds the hash table of a map from its entries.
 *
 * @param m          Map to index.
 * @param index_cap  Number of slots: a power of two above the number of entries.
 */

static void rebuild_index(struct sp_map *m, size_t index_cap)
{
	size_t i, slot;

	m->index_cap = index_cap;
	m->index = sp_alloc_atomic(index_cap * sizeof(*m->index));

	for (i = 0; i < index_cap; i++)
		m->index[i] = -1;

	for (i = 0; i < m->len; i++) {
		slot = m->entries[i].hash & (index_cap - 1);

		while (m->index[slot] >= 0)
			slot = (slot + 1) & (index_cap - 1);

		m->index[slot] = (int32_t)i;
	}
}

/**
 * @brief Finds the entry of a key.
 *
 * @param m     Map to search; may be NULL.
 * @param key   Key to look up.
 * @param hash  Its hash.
 * @return Position of the entry in m->entries; -1 when the key is absent.
 */

static ssize_t find_entry(const struct sp_map *m, const char *key, uint64_t hash)
{
	size_t slot;

	if (!m || !m->index_cap)
		return -1;

	slot = hash & (m->index_cap - 1);

	while (m->index[slot] >= 0) {
		const struct sp_map_entry *e = &m->entries[m->index[slot]];

		if (e->hash == hash && strcmp(e->key, key) == 0)
			return m->index[slot];

		slot = (slot + 1) & (m->index_cap - 1);
	}

	return -1;
}

struct sp_map *sp_map_new(void)
{
	return SP_NEW(struct sp_map);
}

void sp_map_set(struct sp_map *m, const char *key, void *value)
{
	uint64_t hash;
	ssize_t at;
	size_t slot;

	if (!key)
		sp_panic("sp_map_set: NULL key");

	hash = hash_key(key);
	at = find_entry(m, key, hash);

	if (at >= 0) {
		m->entries[at].value = value;
		return;
	}

	if (m->len == m->cap) {
		m->cap = m->cap ? m->cap * 2 : 8;
		m->entries = sp_realloc(m->entries, m->cap * sizeof(*m->entries));
	}

	m->entries[m->len].key = sp_strdup(key);
	m->entries[m->len].value = value;
	m->entries[m->len].hash = hash;
	m->len++;

	if (m->len * 2 > m->index_cap) {
		rebuild_index(m, m->index_cap ? m->index_cap * 2 : 16);
		return;
	}

	slot = hash & (m->index_cap - 1);

	while (m->index[slot] >= 0)
		slot = (slot + 1) & (m->index_cap - 1);

	m->index[slot] = (int32_t)(m->len - 1);
}

void *sp_map_get(const struct sp_map *m, const char *key)
{
	ssize_t at = key ? find_entry(m, key, hash_key(key)) : -1;

	return at < 0 ? NULL : m->entries[at].value;
}

bool sp_map_has(const struct sp_map *m, const char *key)
{
	return key && find_entry(m, key, hash_key(key)) >= 0;
}

void *sp_map_pop(struct sp_map *m, const char *key)
{
	ssize_t at = key ? find_entry(m, key, hash_key(key)) : -1;
	void *value;

	if (at < 0)
		return NULL;

	value = m->entries[at].value;
	memmove(m->entries + at, m->entries + at + 1, (m->len - 1 - (size_t)at) * sizeof(*m->entries));
	m->len--;
	memset(&m->entries[m->len], 0, sizeof(*m->entries));
	rebuild_index(m, m->index_cap);

	return value;
}

bool sp_map_del(struct sp_map *m, const char *key)
{
	if (!sp_map_has(m, key))
		return false;

	sp_map_pop(m, key);

	return true;
}

void *sp_map_setdefault(struct sp_map *m, const char *key, void *dflt)
{
	if (!sp_map_has(m, key))
		sp_map_set(m, key, dflt);

	return sp_map_get(m, key);
}

size_t sp_map_len(const struct sp_map *m)
{
	return m ? m->len : 0;
}

void sp_map_clear(struct sp_map *m)
{
	memset(m, 0, sizeof(*m));
}

void sp_map_update(struct sp_map *m, const struct sp_map *other)
{
	size_t i, n = other ? other->len : 0;

	for (i = 0; i < n; i++)
		sp_map_set(m, other->entries[i].key, other->entries[i].value);
}

struct sp_map *sp_map_copy(const struct sp_map *m)
{
	struct sp_map *out = sp_map_new();

	sp_map_update(out, m);

	return out;
}

struct sp_strv *sp_map_keys(const struct sp_map *m)
{
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; m && i < m->len; i++)
		sp_strv_push(out, m->entries[i].key);

	return out;
}

struct sp_vec *sp_map_values(const struct sp_map *m)
{
	struct sp_vec *out = sp_vec_new();
	size_t i;

	for (i = 0; m && i < m->len; i++)
		sp_vec_push(out, m->entries[i].value);

	return out;
}

struct sp_set *sp_set_new(void)
{
	return SP_NEW(struct sp_set);
}

struct sp_set *sp_set_of(const char *first, ...)
{
	struct sp_set *s = sp_set_new();
	const char *item;
	va_list ap;

	va_start(ap, first);

	for (item = first; item; item = va_arg(ap, const char *))
		sp_set_add(s, item);

	va_end(ap);

	return s;
}

struct sp_set *sp_set_from_strv(const struct sp_strv *v)
{
	struct sp_set *s = sp_set_new();
	size_t i;

	for (i = 0; v && i < v->len; i++)
		sp_set_add(s, v->items[i]);

	return s;
}

bool sp_set_add(struct sp_set *s, const char *item)
{
	if (sp_map_has(&s->map, item))
		return false;

	sp_map_set(&s->map, item, s);

	return true;
}

bool sp_set_has(const struct sp_set *s, const char *item)
{
	return s && sp_map_has(&s->map, item);
}

bool sp_set_del(struct sp_set *s, const char *item)
{
	return sp_map_del(&s->map, item);
}

size_t sp_set_len(const struct sp_set *s)
{
	return s ? s->map.len : 0;
}

struct sp_strv *sp_set_items(const struct sp_set *s)
{
	return sp_map_keys(s ? &s->map : NULL);
}

struct sp_strv *sp_set_sorted(const struct sp_set *s)
{
	struct sp_strv *out = sp_set_items(s);

	sp_strv_sort(out);

	return out;
}

void sp_set_update(struct sp_set *s, const struct sp_set *other)
{
	size_t i, n = sp_set_len(other);

	for (i = 0; i < n; i++)
		sp_set_add(s, other->map.entries[i].key);
}

struct sp_set *sp_set_copy(const struct sp_set *s)
{
	struct sp_set *out = sp_set_new();

	sp_set_update(out, s);

	return out;
}

struct sp_set *sp_set_union(const struct sp_set *a, const struct sp_set *b)
{
	struct sp_set *out = sp_set_copy(a);

	sp_set_update(out, b);

	return out;
}

struct sp_set *sp_set_intersection(const struct sp_set *a, const struct sp_set *b)
{
	struct sp_set *out = sp_set_new();
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (sp_set_has(b, a->map.entries[i].key))
			sp_set_add(out, a->map.entries[i].key);

	return out;
}

struct sp_set *sp_set_difference(const struct sp_set *a, const struct sp_set *b)
{
	struct sp_set *out = sp_set_new();
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (!sp_set_has(b, a->map.entries[i].key))
			sp_set_add(out, a->map.entries[i].key);

	return out;
}

bool sp_set_issubset(const struct sp_set *a, const struct sp_set *b)
{
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (!sp_set_has(b, a->map.entries[i].key))
			return false;

	return true;
}

bool sp_set_isdisjoint(const struct sp_set *a, const struct sp_set *b)
{
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (sp_set_has(b, a->map.entries[i].key))
			return false;

	return true;
}

bool sp_set_eq(const struct sp_set *a, const struct sp_set *b)
{
	return sp_set_len(a) == sp_set_len(b) && sp_set_issubset(a, b);
}
