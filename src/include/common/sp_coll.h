/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Containers of pointers: a vector (list), an insertion-ordered map with
 * string keys (dict) and a string set. Lists of strings use Strv.
 */

#ifndef SP_COLL_H
#define SP_COLL_H

#include <common/sp_core.h>
#include <common/sp_str.h>

class Map;
class Set;
class Vec;

/**
 * @brief Ordering of two items: negative, zero or positive as a sorts before,
 *        with or after b. ctx is the caller's.
 */

typedef int (*sp_cmp_fn)(const void *a, const void *b, void *ctx);

/**
 * @brief A growable list of pointers.
 */

class Vec {
public:
	void **items; /**< items[0..len) may be read directly. */
	size_t len;   /**< Number of items. */
	size_t cap;   /**< Allocated slots. */

	/**
	 * @brief Creates an empty vector.
	 *
	 * @return The vector.
	 */

	static Vec *create();

	/**
	 * @brief Appends an item to a vector.
	 *
	 * @param item  Item to append; may be NULL.
	 */

	void push(void *item);

	/**
	 * @brief Appends every item of another vector.
	 *
	 * @param other  Items to append; may be NULL.
	 */

	void extend(const Vec *other);

	/**
	 * @brief Inserts an item before a position.
	 *
	 * @param index  Position; negative counts from the end, out of range is
	 *               clamped to the nearest end.
	 * @param item   Item to insert.
	 */

	void insert(int64_t index, void *item);

	/**
	 * @brief Removes the item at a position and returns it.
	 *
	 * @param index  Position; negative counts from the end.
	 * @return The item; NULL with a pending error on failure.
	 * @exception IndexError when index is out of range.
	 */

	void *pop(int64_t index);

	/**
	 * @brief Reads the item at a position.
	 *
	 * @param v      Vector to read; may be NULL.
	 * @param index  Position; negative counts from the end.
	 * @return The item; NULL when index is out of range.
	 */

	static void *at(const Vec *v, int64_t index);

	/**
	 * @brief Empties a vector.
	 *
	 */

	void clear();

	/**
	 * @brief Copies a vector; the items themselves are shared.
	 *
	 * @return The copy.
	 */

	Vec *copy() const;

	/**
	 * @brief Copies the items [start, end) of a vector.
	 *
	 * @param v      Vector to slice; may be NULL.
	 * @param start  First item; negative counts from the end.
	 * @param end    Item after the last; negative counts from the end, SP_END is
	 *               the end. Bounds out of range are clamped.
	 * @return The slice.
	 */

	static Vec *slice(const Vec *v, int64_t start, int64_t end);

	/**
	 * @brief Reverses a vector in place.
	 *
	 */

	void reverse();

	/**
	 * @brief Finds an item by identity.
	 *
	 * @param v     Vector to search; may be NULL.
	 * @param item  Pointer to look for.
	 * @return Position of the first item that is this very pointer; -1 when
	 *         there is none.
	 */

	static ssize_t index(const Vec *v, const void *item);

	/**
	 * @brief Sorts a vector in place; items that compare equal keep their order.
	 *
	 * @param cmp  Ordering of two items.
	 * @param ctx  Passed to cmp.
	 */

	void sort(sp_cmp_fn cmp, void *ctx);
};

/**
 * @brief Item i of the vector v as a pointer to T, without a bounds check.
 */

#define SP_VEC_AT(T, v, i) ((T *)(v)->items[i])

/**
 * @brief One key of a map and its value.
 */

struct sp_map_entry {
	const char *key; /**< The map's own copy of the key. */
	void *value;     /**< May be NULL. */
	uint64_t hash;   /**< Hash of the key. */
};

/**
 * @brief A map from strings to pointers that keeps insertion order; its entries
 *        may be read directly.
 */

class Map {
public:
	struct sp_map_entry *entries; /**< entries[0..len) are in insertion order. */
	size_t len;                   /**< Number of entries. */
	size_t cap;                   /**< Allocated entries. */
	int32_t *index;               /**< Hash table of positions in entries; -1 is a free slot. */
	size_t index_cap;             /**< Slots of index, a power of two. */

	/**
	 * @brief Creates an empty map.
	 *
	 * @return The map.
	 */

	static Map *create();

	/**
	 * @brief Stores a value under a key.
	 *
	 * Setting a key the map already has replaces its value and keeps its
	 * position.
	 *
	 * @param key    Key, copied; NULL is a fatal error.
	 * @param value  Value to store; may be NULL.
	 */

	void set(const char *key, void *value);

	/**
	 * @brief Reads the value stored under a key.
	 *
	 * @param key  Key to look up.
	 * @return The value; NULL when the key is absent. Use Map::has() where a
	 *         NULL value may be stored.
	 */

	void *get(const char *key) const;

	/**
	 * @brief Tells whether a map has a key.
	 *
	 * @param key  Key to look up.
	 * @return true when the key is present, whatever its value.
	 */

	bool has(const char *key) const;

	/**
	 * @brief Removes a key.
	 *
	 * @param key  Key to remove.
	 * @return false when the key was absent.
	 */

	bool del(const char *key);

	/**
	 * @brief Removes a key and returns its value.
	 *
	 * @param m    Map to change.
	 * @param key  Key to remove.
	 * @return The value; NULL when the key was absent.
	 */

	static void *pop(Map *m, const char *key);

	/**
	 * @brief Stores a value under a key unless the map already has that key.
	 *
	 * @param key   Key to look up.
	 * @param dflt  Value stored when the key is absent.
	 * @return The value now under the key.
	 */

	void *setdefault(const char *key, void *dflt);

	/**
	 * @brief Counts the entries of a map.
	 *
	 * @param m  Map to read; may be NULL.
	 * @return The number of entries.
	 */

	static size_t get_len(const Map *m);

	/**
	 * @brief Empties a map.
	 *
	 */

	void clear();

	/**
	 * @brief Copies a map; the values themselves are shared.
	 *
	 * @return The copy.
	 */

	Map *copy() const;

	/**
	 * @brief Stores every entry of another map, replacing the values of the keys
	 *        both have.
	 *
	 * @param other  Entries to store; may be NULL.
	 */

	void update(const Map *other);

	/**
	 * @brief Lists the keys of a map in insertion order.
	 *
	 * @param m  Map to read; may be NULL.
	 * @return The keys.
	 */

	static Strv *keys(const Map *m);

	/**
	 * @brief Lists the values of a map in insertion order.
	 *
	 * @param m  Map to read; may be NULL.
	 * @return The values.
	 */

	static Vec *values(const Map *m);
};

/**
 * @brief Runs the statement that follows for every entry of the map m, in
 *        insertion order, with the key in k and the value in v. A NULL map
 *        has no entry.
 */

#define SP_MAP_FOREACH(m, k, v)                                                       \
	for (size_t sp_i_##k = 0;                                                     \
	     (m) && sp_i_##k < (m)->len &&                                            \
	     ((k) = (m)->entries[sp_i_##k].key,                                       \
	      (v) = static_cast<decltype(v)>((m)->entries[sp_i_##k].value), 1);         \
	     sp_i_##k++)

/**
 * @brief A set of strings, kept in insertion order.
 */

class Set {
public:
	Map map; /**< The keys are the members. */

	/**
	 * @brief Creates an empty set.
	 *
	 * @return The set.
	 */

	static Set *create();

	/**
	 * @brief Creates a set from its arguments.
	 *
	 * @param first  First member.
	 * @param ...    The other members, then the NULL that ends them.
	 * @return The set.
	 */

	static Set *of(const char *first, ...) __attribute__((sentinel));

	/**
	 * @brief Creates a set from a list of strings.
	 *
	 * @param v  Members to add; may be NULL.
	 * @return The set.
	 */

	static Set *from_strv(const Strv *v);

	/**
	 * @brief Adds a member to a set.
	 *
	 * @param s     Set to change.
	 * @param item  Member to add.
	 * @return false when the set already had it.
	 */

	static bool add(Set *s, const char *item);

	/**
	 * @brief Tells whether a set has a member.
	 *
	 * @param s     Set to read; may be NULL.
	 * @param item  Member to look up.
	 * @return true when the set has it.
	 */

	static bool has(const Set *s, const char *item);

	/**
	 * @brief Removes a member from a set.
	 *
	 * @param s     Set to change.
	 * @param item  Member to remove.
	 * @return false when the set did not have it.
	 */

	static bool del(Set *s, const char *item);

	/**
	 * @brief Counts the members of a set.
	 *
	 * @param s  Set to read; may be NULL.
	 * @return The number of members.
	 */

	static size_t len(const Set *s);

	/**
	 * @brief Lists the members of a set in insertion order.
	 *
	 * @param s  Set to read; may be NULL.
	 * @return The members.
	 */

	static Strv *items(const Set *s);

	/**
	 * @brief Lists the members of a set in code-point order.
	 *
	 * @return The members, sorted.
	 */

	Strv *sorted() const;

	/**
	 * @brief Copies a set.
	 *
	 * @return The copy.
	 */

	Set *copy() const;

	/**
	 * @brief Adds every member of another set.
	 *
	 * @param other  Members to add; may be NULL.
	 */

	void update(const Set *other);

	/**
	 * @brief Builds the set of the members of either set.
	 *
	 * @param b  Second set; may be NULL.
	 * @return A new set: the members of a, then those only b has.
	 */

	Set *union_(const Set *b) const;

	/**
	 * @brief Builds the set of the members both sets have.
	 *
	 * @param b  Second set; may be NULL.
	 * @return A new set, in the order of a.
	 */

	Set *intersection(const Set *b) const;

	/**
	 * @brief Builds the set of the members of a that b does not have.
	 *
	 * @param b  Members to leave out; may be NULL.
	 * @return A new set, in the order of a.
	 */

	Set *difference(const Set *b) const;

	/**
	 * @brief Tells whether every member of a set belongs to another.
	 *
	 * @param b  Candidate superset; may be NULL.
	 * @return true when b has every member of a.
	 */

	bool issubset(const Set *b) const;

	/**
	 * @brief Tells whether two sets have no member in common.
	 *
	 * @param b  Second set; may be NULL.
	 * @return true when they share nothing.
	 */

	bool isdisjoint(const Set *b) const;

	/**
	 * @brief Tells whether two sets have the same members, in any order.
	 *
	 * @param b  Second set; may be NULL.
	 * @return true when they are equal.
	 */

	bool eq(const Set *b) const;
};

#endif
