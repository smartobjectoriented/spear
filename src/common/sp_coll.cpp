/* SPDX-License-Identifier: Apache-2.0 */
/* The vector, the insertion-ordered hash map and the string set. */

#include <common/sp_coll.h>

/**
 * @brief Creates an empty vector.
 *
 * @return The vector.
 */

struct sp_vec *sp_vec_new(void)
{
	return SP_NEW(struct sp_vec);
}

/**
 * @brief Appends an item to a vector.
 *
 * @param v     Vector to extend.
 * @param item  Item to append; may be NULL.
 */

void sp_vec_push(struct sp_vec *v, void *item)
{
	if (v->len == v->cap) {
		v->cap = v->cap ? v->cap * 2 : 8;
		v->items = static_cast<void**>(sp_realloc(v->items, v->cap * sizeof(*v->items)));
	}

	v->items[v->len++] = item;
}

/**
 * @brief Appends every item of another vector.
 *
 * @param v      Vector to extend.
 * @param other  Items to append; may be NULL.
 */

void sp_vec_extend(struct sp_vec *v, const struct sp_vec *other)
{
	size_t i, n = other ? other->len : 0;

	for (i = 0; i < n; i++)
		sp_vec_push(v, other->items[i]);
}

/**
 * @brief Inserts an item before a position.
 *
 * @param v      Vector to change.
 * @param index  Position; negative counts from the end, out of range is
 *               clamped to the nearest end.
 * @param item   Item to insert.
 */

void sp_vec_insert(struct sp_vec *v, int64_t index, void *item)
{
	int64_t end = index;

	sp_slice_bounds(v->len, &index, &end);
	sp_vec_push(v, NULL);
	memmove(v->items + index + 1, v->items + index, (v->len - 1 - (size_t)index) * sizeof(*v->items));
	v->items[index] = item;
}

/**
 * @brief Removes the item at a position and returns it.
 *
 * @param v      Vector to change.
 * @param index  Position; negative counts from the end.
 * @return The item; NULL with a pending error on failure.
 * @exception IndexError when index is out of range.
 */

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

/**
 * @brief Reads the item at a position.
 *
 * @param v      Vector to read; may be NULL.
 * @param index  Position; negative counts from the end.
 * @return The item; NULL when index is out of range.
 */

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

/**
 * @brief Empties a vector.
 *
 * @param v  Vector to empty.
 */

void sp_vec_clear(struct sp_vec *v)
{
	v->len = 0;
}

/**
 * @brief Copies the items [start, end) of a vector.
 *
 * @param v      Vector to slice; may be NULL.
 * @param start  First item; negative counts from the end.
 * @param end    Item after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return The slice.
 */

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

/**
 * @brief Copies a vector; the items themselves are shared.
 *
 * @param v  Vector to copy; may be NULL.
 * @return The copy.
 */

struct sp_vec *sp_vec_copy(const struct sp_vec *v)
{
	return sp_vec_slice(v, 0, SP_END);
}

/**
 * @brief Reverses a vector in place.
 *
 * @param v  Vector to reverse.
 */

void sp_vec_reverse(struct sp_vec *v)
{
	size_t i;

	for (i = 0; i < v->len / 2; i++) {
		void *tmp = v->items[i];

		v->items[i] = v->items[v->len - 1 - i];
		v->items[v->len - 1 - i] = tmp;
	}
}

/**
 * @brief Finds an item by identity.
 *
 * @param v     Vector to search; may be NULL.
 * @param item  Pointer to look for.
 * @return Position of the first item that is this very pointer; -1 when
 *         there is none.
 */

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

/**
 * @brief Sorts a vector in place; items that compare equal keep their order.
 *
 * @param v    Vector to sort.
 * @param cmp  Ordering of two items.
 * @param ctx  Passed to cmp.
 */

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
	m->index = static_cast<int32_t*>(sp_alloc_atomic(index_cap * sizeof(*m->index)));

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

/**
 * @brief Creates an empty map.
 *
 * @return The map.
 */

struct sp_map *sp_map_new(void)
{
	return SP_NEW(struct sp_map);
}

/**
 * @brief Stores a value under a key.
 *
 * Setting a key the map already has replaces its value and keeps its
 * position.
 *
 * @param m      Map to change.
 * @param key    Key, copied; NULL is a fatal error.
 * @param value  Value to store; may be NULL.
 */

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
		m->entries = static_cast<sp_map_entry*>(sp_realloc(m->entries, m->cap * sizeof(*m->entries)));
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

/**
 * @brief Reads the value stored under a key.
 *
 * @param m    Map to read; may be NULL.
 * @param key  Key to look up.
 * @return The value; NULL when the key is absent. Use sp_map_has() where a
 *         NULL value may be stored.
 */

void *sp_map_get(const struct sp_map *m, const char *key)
{
	ssize_t at = key ? find_entry(m, key, hash_key(key)) : -1;

	return at < 0 ? NULL : m->entries[at].value;
}

/**
 * @brief Tells whether a map has a key.
 *
 * @param m    Map to read; may be NULL.
 * @param key  Key to look up.
 * @return true when the key is present, whatever its value.
 */

bool sp_map_has(const struct sp_map *m, const char *key)
{
	return key && find_entry(m, key, hash_key(key)) >= 0;
}

/**
 * @brief Removes a key and returns its value.
 *
 * @param m    Map to change.
 * @param key  Key to remove.
 * @return The value; NULL when the key was absent.
 */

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

/**
 * @brief Removes a key.
 *
 * @param m    Map to change.
 * @param key  Key to remove.
 * @return false when the key was absent.
 */

bool sp_map_del(struct sp_map *m, const char *key)
{
	if (!sp_map_has(m, key))
		return false;

	sp_map_pop(m, key);

	return true;
}

/**
 * @brief Stores a value under a key unless the map already has that key.
 *
 * @param m     Map to change.
 * @param key   Key to look up.
 * @param dflt  Value stored when the key is absent.
 * @return The value now under the key.
 */

void *sp_map_setdefault(struct sp_map *m, const char *key, void *dflt)
{
	if (!sp_map_has(m, key))
		sp_map_set(m, key, dflt);

	return sp_map_get(m, key);
}

/**
 * @brief Counts the entries of a map.
 *
 * @param m  Map to read; may be NULL.
 * @return The number of entries.
 */

size_t sp_map_len(const struct sp_map *m)
{
	return m ? m->len : 0;
}

/**
 * @brief Empties a map.
 *
 * @param m  Map to empty.
 */

void sp_map_clear(struct sp_map *m)
{
	memset(m, 0, sizeof(*m));
}

/**
 * @brief Stores every entry of another map, replacing the values of the keys
 *        both have.
 *
 * @param m      Map to change.
 * @param other  Entries to store; may be NULL.
 */

void sp_map_update(struct sp_map *m, const struct sp_map *other)
{
	size_t i, n = other ? other->len : 0;

	for (i = 0; i < n; i++)
		sp_map_set(m, other->entries[i].key, other->entries[i].value);
}

/**
 * @brief Copies a map; the values themselves are shared.
 *
 * @param m  Map to copy; may be NULL.
 * @return The copy.
 */

struct sp_map *sp_map_copy(const struct sp_map *m)
{
	struct sp_map *out = sp_map_new();

	sp_map_update(out, m);

	return out;
}

/**
 * @brief Lists the keys of a map in insertion order.
 *
 * @param m  Map to read; may be NULL.
 * @return The keys.
 */

struct sp_strv *sp_map_keys(const struct sp_map *m)
{
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; m && i < m->len; i++)
		sp_strv_push(out, m->entries[i].key);

	return out;
}

/**
 * @brief Lists the values of a map in insertion order.
 *
 * @param m  Map to read; may be NULL.
 * @return The values.
 */

struct sp_vec *sp_map_values(const struct sp_map *m)
{
	struct sp_vec *out = sp_vec_new();
	size_t i;

	for (i = 0; m && i < m->len; i++)
		sp_vec_push(out, m->entries[i].value);

	return out;
}

/**
 * @brief Creates an empty set.
 *
 * @return The set.
 */

struct sp_set *sp_set_new(void)
{
	return SP_NEW(struct sp_set);
}

/**
 * @brief Creates a set from its arguments.
 *
 * @param first  First member.
 * @param ...    The other members, then the NULL that ends them.
 * @return The set.
 */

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

/**
 * @brief Creates a set from a list of strings.
 *
 * @param v  Members to add; may be NULL.
 * @return The set.
 */

struct sp_set *sp_set_from_strv(const struct sp_strv *v)
{
	struct sp_set *s = sp_set_new();
	size_t i;

	for (i = 0; v && i < v->len; i++)
		sp_set_add(s, v->items[i]);

	return s;
}

/**
 * @brief Adds a member to a set.
 *
 * @param s     Set to change.
 * @param item  Member to add.
 * @return false when the set already had it.
 */

bool sp_set_add(struct sp_set *s, const char *item)
{
	if (sp_map_has(&s->map, item))
		return false;

	sp_map_set(&s->map, item, s);

	return true;
}

/**
 * @brief Tells whether a set has a member.
 *
 * @param s     Set to read; may be NULL.
 * @param item  Member to look up.
 * @return true when the set has it.
 */

bool sp_set_has(const struct sp_set *s, const char *item)
{
	return s && sp_map_has(&s->map, item);
}

/**
 * @brief Removes a member from a set.
 *
 * @param s     Set to change.
 * @param item  Member to remove.
 * @return false when the set did not have it.
 */

bool sp_set_del(struct sp_set *s, const char *item)
{
	return sp_map_del(&s->map, item);
}

/**
 * @brief Counts the members of a set.
 *
 * @param s  Set to read; may be NULL.
 * @return The number of members.
 */

size_t sp_set_len(const struct sp_set *s)
{
	return s ? s->map.len : 0;
}

/**
 * @brief Lists the members of a set in insertion order.
 *
 * @param s  Set to read; may be NULL.
 * @return The members.
 */

struct sp_strv *sp_set_items(const struct sp_set *s)
{
	return sp_map_keys(s ? &s->map : NULL);
}

/**
 * @brief Lists the members of a set in code-point order.
 *
 * @param s  Set to read; may be NULL.
 * @return The members, sorted.
 */

struct sp_strv *sp_set_sorted(const struct sp_set *s)
{
	struct sp_strv *out = sp_set_items(s);

	sp_strv_sort(out);

	return out;
}

/**
 * @brief Adds every member of another set.
 *
 * @param s      Set to change.
 * @param other  Members to add; may be NULL.
 */

void sp_set_update(struct sp_set *s, const struct sp_set *other)
{
	size_t i, n = sp_set_len(other);

	for (i = 0; i < n; i++)
		sp_set_add(s, other->map.entries[i].key);
}

/**
 * @brief Copies a set.
 *
 * @param s  Set to copy; may be NULL.
 * @return The copy.
 */

struct sp_set *sp_set_copy(const struct sp_set *s)
{
	struct sp_set *out = sp_set_new();

	sp_set_update(out, s);

	return out;
}

/**
 * @brief Builds the set of the members of either set.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return A new set: the members of a, then those only b has.
 */

struct sp_set *sp_set_union(const struct sp_set *a, const struct sp_set *b)
{
	struct sp_set *out = sp_set_copy(a);

	sp_set_update(out, b);

	return out;
}

/**
 * @brief Builds the set of the members both sets have.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return A new set, in the order of a.
 */

struct sp_set *sp_set_intersection(const struct sp_set *a, const struct sp_set *b)
{
	struct sp_set *out = sp_set_new();
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (sp_set_has(b, a->map.entries[i].key))
			sp_set_add(out, a->map.entries[i].key);

	return out;
}

/**
 * @brief Builds the set of the members of a that b does not have.
 *
 * @param a  Set to filter; may be NULL.
 * @param b  Members to leave out; may be NULL.
 * @return A new set, in the order of a.
 */

struct sp_set *sp_set_difference(const struct sp_set *a, const struct sp_set *b)
{
	struct sp_set *out = sp_set_new();
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (!sp_set_has(b, a->map.entries[i].key))
			sp_set_add(out, a->map.entries[i].key);

	return out;
}

/**
 * @brief Tells whether every member of a set belongs to another.
 *
 * @param a  Candidate subset; may be NULL.
 * @param b  Candidate superset; may be NULL.
 * @return true when b has every member of a.
 */

bool sp_set_issubset(const struct sp_set *a, const struct sp_set *b)
{
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (!sp_set_has(b, a->map.entries[i].key))
			return false;

	return true;
}

/**
 * @brief Tells whether two sets have no member in common.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return true when they share nothing.
 */

bool sp_set_isdisjoint(const struct sp_set *a, const struct sp_set *b)
{
	size_t i;

	for (i = 0; i < sp_set_len(a); i++)
		if (sp_set_has(b, a->map.entries[i].key))
			return false;

	return true;
}

/**
 * @brief Tells whether two sets have the same members, in any order.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return true when they are equal.
 */

bool sp_set_eq(const struct sp_set *a, const struct sp_set *b)
{
	return sp_set_len(a) == sp_set_len(b) && sp_set_issubset(a, b);
}
