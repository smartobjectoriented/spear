/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The vector, the insertion-ordered hash map and the string set. */

#include <common/sp_coll.h>

/**
 * @brief Creates an empty vector.
 *
 * @return The vector.
 */

Vec *Vec::create()
{
	return SP_NEW(Vec);
}

/**
 * @brief Appends an item to a vector.
 *
 * @param item  Item to append; may be NULL.
 */

void Vec::push(void *item)
{
	if (this->len == this->cap) {
		this->cap = this->cap ? this->cap * 2 : 8;
		this->items = static_cast<void**>(sp_realloc(this->items, this->cap * sizeof(*this->items)));
	}

	this->items[this->len++] = item;
}

/**
 * @brief Appends every item of another vector.
 *
 * @param other  Items to append; may be NULL.
 */

void Vec::extend(const Vec *other)
{
	size_t i, n = other ? other->len : 0;

	for (i = 0; i < n; i++)
		this->push(other->items[i]);
}

/**
 * @brief Inserts an item before a position.
 *
 * @param index  Position; negative counts from the end, out of range is
 *               clamped to the nearest end.
 * @param item   Item to insert.
 */

void Vec::insert(int64_t index, void *item)
{
	int64_t end = index;

	sp_slice_bounds(this->len, &index, &end);
	this->push(NULL);
	memmove(this->items + index + 1, this->items + index, (this->len - 1 - (size_t)index) * sizeof(*this->items));
	this->items[index] = item;
}

/**
 * @brief Removes the item at a position and returns it.
 *
 * @param index  Position; negative counts from the end.
 * @return The item; NULL with a pending error on failure.
 * @exception IndexError when index is out of range.
 */

void *Vec::pop(int64_t index)
{
	void *item;

	if (index < 0)
		index += (int64_t)this->len;

	if (index < 0 || index >= (int64_t)this->len)
		return sp_raise(&IndexError, "pop index out of range");

	item = this->items[index];
	memmove(this->items + index, this->items + index + 1, (this->len - 1 - (size_t)index) * sizeof(*this->items));
	this->len--;

	return item;
}

/**
 * @brief Reads the item at a position.
 *
 * @param v      Vector to read; may be NULL.
 * @param index  Position; negative counts from the end.
 * @return The item; NULL when index is out of range.
 */

void *Vec::at(const Vec *v, int64_t index)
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
 */

void Vec::clear()
{
	this->len = 0;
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

Vec *Vec::slice(const Vec *v, int64_t start, int64_t end)
{
	Vec *out = Vec::create();
	int64_t i;

	if (!v)
		return out;

	sp_slice_bounds(v->len, &start, &end);

	for (i = start; i < end; i++)
		out->push(v->items[i]);

	return out;
}

/**
 * @brief Copies a vector; the items themselves are shared.
 *
 * @return The copy.
 */

Vec *Vec::copy() const
{
	return Vec::slice(this, 0, SP_END);
}

/**
 * @brief Reverses a vector in place.
 *
 */

void Vec::reverse()
{
	size_t i;

	for (i = 0; i < this->len / 2; i++) {
		void *tmp = this->items[i];

		this->items[i] = this->items[this->len - 1 - i];
		this->items[this->len - 1 - i] = tmp;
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

ssize_t Vec::index(const Vec *v, const void *item)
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
 * @param cmp  Ordering of two items.
 * @param ctx  Passed to cmp.
 */

void Vec::sort(sp_cmp_fn cmp, void *ctx)
{
	if (this->len < 2)
		return;

	merge_sort(this->items, SP_NEW_N(void *, this->len), this->len, cmp, ctx);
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

static void rebuild_index(Map *m, size_t index_cap)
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

static ssize_t find_entry(const Map *m, const char *key, uint64_t hash)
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

Map *Map::create()
{
	return SP_NEW(Map);
}

/**
 * @brief Stores a value under a key.
 *
 * Setting a key the map already has replaces its value and keeps its
 * position.
 *
 * @param key    Key, copied; NULL is a fatal error.
 * @param value  Value to store; may be NULL.
 */

void Map::set(const char *key, void *value)
{
	uint64_t hash;
	ssize_t at;
	size_t slot;

	if (!key)
		sp_panic("Map::set: NULL key");

	hash = hash_key(key);
	at = find_entry(this, key, hash);

	if (at >= 0) {
		this->entries[at].value = value;
		return;
	}

	if (this->len == this->cap) {
		this->cap = this->cap ? this->cap * 2 : 8;
		this->entries = static_cast<sp_map_entry*>(sp_realloc(this->entries, this->cap * sizeof(*this->entries)));
	}

	this->entries[this->len].key = sp_strdup(key);
	this->entries[this->len].value = value;
	this->entries[this->len].hash = hash;
	this->len++;

	if (this->len * 2 > this->index_cap) {
		rebuild_index(this, this->index_cap ? this->index_cap * 2 : 16);
		return;
	}

	slot = hash & (this->index_cap - 1);

	while (this->index[slot] >= 0)
		slot = (slot + 1) & (this->index_cap - 1);

	this->index[slot] = (int32_t)(this->len - 1);
}

/**
 * @brief Reads the value stored under a key.
 *
 * @param key  Key to look up.
 * @return The value; NULL when the key is absent. Use Map::has() where a
 *         NULL value may be stored.
 */

void *Map::get(const char *key) const
{
	ssize_t at = key ? find_entry(this, key, hash_key(key)) : -1;

	return at < 0 ? NULL : this->entries[at].value;
}

/**
 * @brief Tells whether a map has a key.
 *
 * @param key  Key to look up.
 * @return true when the key is present, whatever its value.
 */

bool Map::has(const char *key) const
{
	return key && find_entry(this, key, hash_key(key)) >= 0;
}

/**
 * @brief Removes a key and returns its value.
 *
 * @param m    Map to change.
 * @param key  Key to remove.
 * @return The value; NULL when the key was absent.
 */

void *Map::pop(Map *m, const char *key)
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
 * @param key  Key to remove.
 * @return false when the key was absent.
 */

bool Map::del(const char *key)
{
	if (!this->has(key))
		return false;

	Map::pop(this, key);

	return true;
}

/**
 * @brief Stores a value under a key unless the map already has that key.
 *
 * @param key   Key to look up.
 * @param dflt  Value stored when the key is absent.
 * @return The value now under the key.
 */

void *Map::setdefault(const char *key, void *dflt)
{
	if (!this->has(key))
		this->set(key, dflt);

	return this->get(key);
}

/**
 * @brief Counts the entries of a map.
 *
 * @param m  Map to read; may be NULL.
 * @return The number of entries.
 */

size_t Map::get_len(const Map *m)
{
	return m ? m->len : 0;
}

/**
 * @brief Empties a map.
 *
 */

void Map::clear()
{
	memset(this, 0, sizeof(*this));
}

/**
 * @brief Stores every entry of another map, replacing the values of the keys
 *        both have.
 *
 * @param other  Entries to store; may be NULL.
 */

void Map::update(const Map *other)
{
	size_t i, n = other ? other->len : 0;

	for (i = 0; i < n; i++)
		this->set(other->entries[i].key, other->entries[i].value);
}

/**
 * @brief Copies a map; the values themselves are shared.
 *
 * @return The copy.
 */

Map *Map::copy() const
{
	Map *out = Map::create();

	out->update(this);

	return out;
}

/**
 * @brief Lists the keys of a map in insertion order.
 *
 * @param m  Map to read; may be NULL.
 * @return The keys.
 */

Strv *Map::keys(const Map *m)
{
	Strv *out = Strv::create();
	size_t i;

	for (i = 0; m && i < m->len; i++)
		out->push(m->entries[i].key);

	return out;
}

/**
 * @brief Lists the values of a map in insertion order.
 *
 * @param m  Map to read; may be NULL.
 * @return The values.
 */

Vec *Map::values(const Map *m)
{
	Vec *out = Vec::create();
	size_t i;

	for (i = 0; m && i < m->len; i++)
		out->push(m->entries[i].value);

	return out;
}

/**
 * @brief Creates an empty set.
 *
 * @return The set.
 */

Set *Set::create()
{
	return SP_NEW(Set);
}

/**
 * @brief Creates a set from its arguments.
 *
 * @param first  First member.
 * @param ...    The other members, then the NULL that ends them.
 * @return The set.
 */

Set *Set::of(const char *first, ...)
{
	Set *s = Set::create();
	const char *item;
	va_list ap;

	va_start(ap, first);

	for (item = first; item; item = va_arg(ap, const char *))
		Set::add(s, item);

	va_end(ap);

	return s;
}

/**
 * @brief Creates a set from a list of strings.
 *
 * @param v  Members to add; may be NULL.
 * @return The set.
 */

Set *Set::from_strv(const Strv *v)
{
	Set *s = Set::create();
	size_t i;

	for (i = 0; v && i < v->len; i++)
		Set::add(s, v->items[i]);

	return s;
}

/**
 * @brief Adds a member to a set.
 *
 * @param s     Set to change.
 * @param item  Member to add.
 * @return false when the set already had it.
 */

bool Set::add(Set *s, const char *item)
{
	if (s->map.has(item))
		return false;

	s->map.set(item, s);

	return true;
}

/**
 * @brief Tells whether a set has a member.
 *
 * @param s     Set to read; may be NULL.
 * @param item  Member to look up.
 * @return true when the set has it.
 */

bool Set::has(const Set *s, const char *item)
{
	return s && s->map.has(item);
}

/**
 * @brief Removes a member from a set.
 *
 * @param s     Set to change.
 * @param item  Member to remove.
 * @return false when the set did not have it.
 */

bool Set::del(Set *s, const char *item)
{
	return s->map.del(item);
}

/**
 * @brief Counts the members of a set.
 *
 * @param s  Set to read; may be NULL.
 * @return The number of members.
 */

size_t Set::len(const Set *s)
{
	return s ? s->map.len : 0;
}

/**
 * @brief Lists the members of a set in insertion order.
 *
 * @param s  Set to read; may be NULL.
 * @return The members.
 */

Strv *Set::items(const Set *s)
{
	return Map::keys(s ? &s->map : NULL);
}

/**
 * @brief Lists the members of a set in code-point order.
 *
 * @return The members, sorted.
 */

Strv *Set::sorted() const
{
	Strv *out = Set::items(this);

	out->sort();

	return out;
}

/**
 * @brief Adds every member of another set.
 *
 * @param other  Members to add; may be NULL.
 */

void Set::update(const Set *other)
{
	size_t i, n = Set::len(other);

	for (i = 0; i < n; i++)
		Set::add(this, other->map.entries[i].key);
}

/**
 * @brief Copies a set.
 *
 * @return The copy.
 */

Set *Set::copy() const
{
	Set *out = Set::create();

	out->update(this);

	return out;
}

/**
 * @brief Builds the set of the members of either set.
 *
 * @param b  Second set; may be NULL.
 * @return A new set: the members of a, then those only b has.
 */

Set *Set::union_(const Set *b) const
{
	Set *out = this->copy();

	out->update(b);

	return out;
}

/**
 * @brief Builds the set of the members both sets have.
 *
 * @param b  Second set; may be NULL.
 * @return A new set, in the order of a.
 */

Set *Set::intersection(const Set *b) const
{
	Set *out = Set::create();
	size_t i;

	for (i = 0; i < Set::len(this); i++)
		if (Set::has(b, this->map.entries[i].key))
			Set::add(out, this->map.entries[i].key);

	return out;
}

/**
 * @brief Builds the set of the members of a that b does not have.
 *
 * @param b  Members to leave out; may be NULL.
 * @return A new set, in the order of a.
 */

Set *Set::difference(const Set *b) const
{
	Set *out = Set::create();
	size_t i;

	for (i = 0; i < Set::len(this); i++)
		if (!Set::has(b, this->map.entries[i].key))
			Set::add(out, this->map.entries[i].key);

	return out;
}

/**
 * @brief Tells whether every member of a set belongs to another.
 *
 * @param b  Candidate superset; may be NULL.
 * @return true when b has every member of a.
 */

bool Set::issubset(const Set *b) const
{
	size_t i;

	for (i = 0; i < Set::len(this); i++)
		if (!Set::has(b, this->map.entries[i].key))
			return false;

	return true;
}

/**
 * @brief Tells whether two sets have no member in common.
 *
 * @param b  Second set; may be NULL.
 * @return true when they share nothing.
 */

bool Set::isdisjoint(const Set *b) const
{
	size_t i;

	for (i = 0; i < Set::len(this); i++)
		if (Set::has(b, this->map.entries[i].key))
			return false;

	return true;
}

/**
 * @brief Tells whether two sets have the same members, in any order.
 *
 * @param b  Second set; may be NULL.
 * @return true when they are equal.
 */

bool Set::eq(const Set *b) const
{
	return Set::len(this) == Set::len(b) && this->issubset(b);
}
