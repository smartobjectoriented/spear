/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Containers of pointers: a vector (list), an insertion-ordered map with
 * string keys (dict) and a string set. Lists of strings use struct sp_strv.
 */

#ifndef SP_COLL_H
#define SP_COLL_H

#include <common/sp_core.h>
#include <common/sp_str.h>

/**
 * @brief A growable list of pointers.
 */

struct sp_vec {
	void **items; /**< items[0..len) may be read directly. */
	size_t len;   /**< Number of items. */
	size_t cap;   /**< Allocated slots. */
};

/**
 * @brief Ordering of two items: negative, zero or positive as a sorts before,
 *        with or after b. ctx is the caller's.
 */

typedef int (*sp_cmp_fn)(const void *a, const void *b, void *ctx);

/**
 * @brief Item i of the vector v as a pointer to T, without a bounds check.
 */

#define SP_VEC_AT(T, v, i) ((T *)(v)->items[i])

/**
 * @brief Creates an empty vector.
 *
 * @return The vector.
 */

struct sp_vec *sp_vec_new(void);

/**
 * @brief Appends an item to a vector.
 *
 * @param v     Vector to extend.
 * @param item  Item to append; may be NULL.
 */

void sp_vec_push(struct sp_vec *v, void *item);

/**
 * @brief Appends every item of another vector.
 *
 * @param v      Vector to extend.
 * @param other  Items to append; may be NULL.
 */

void sp_vec_extend(struct sp_vec *v, const struct sp_vec *other);

/**
 * @brief Inserts an item before a position.
 *
 * @param v      Vector to change.
 * @param index  Position; negative counts from the end, out of range is
 *               clamped to the nearest end.
 * @param item   Item to insert.
 */

void sp_vec_insert(struct sp_vec *v, int64_t index, void *item);

/**
 * @brief Removes the item at a position and returns it.
 *
 * @param v      Vector to change.
 * @param index  Position; negative counts from the end.
 * @return The item; NULL with a pending error on failure.
 * @exception IndexError when index is out of range.
 */

void *sp_vec_pop(struct sp_vec *v, int64_t index);

/**
 * @brief Reads the item at a position.
 *
 * @param v      Vector to read; may be NULL.
 * @param index  Position; negative counts from the end.
 * @return The item; NULL when index is out of range.
 */

void *sp_vec_at(const struct sp_vec *v, int64_t index);

/**
 * @brief Empties a vector.
 *
 * @param v  Vector to empty.
 */

void sp_vec_clear(struct sp_vec *v);

/**
 * @brief Copies a vector; the items themselves are shared.
 *
 * @param v  Vector to copy; may be NULL.
 * @return The copy.
 */

struct sp_vec *sp_vec_copy(const struct sp_vec *v);

/**
 * @brief Copies the items [start, end) of a vector.
 *
 * @param v      Vector to slice; may be NULL.
 * @param start  First item; negative counts from the end.
 * @param end    Item after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return The slice.
 */

struct sp_vec *sp_vec_slice(const struct sp_vec *v, int64_t start, int64_t end);

/**
 * @brief Reverses a vector in place.
 *
 * @param v  Vector to reverse.
 */

void sp_vec_reverse(struct sp_vec *v);

/**
 * @brief Finds an item by identity.
 *
 * @param v     Vector to search; may be NULL.
 * @param item  Pointer to look for.
 * @return Position of the first item that is this very pointer; -1 when
 *         there is none.
 */

ssize_t sp_vec_index(const struct sp_vec *v, const void *item);

/**
 * @brief Sorts a vector in place; items that compare equal keep their order.
 *
 * @param v    Vector to sort.
 * @param cmp  Ordering of two items.
 * @param ctx  Passed to cmp.
 */

void sp_vec_sort(struct sp_vec *v, sp_cmp_fn cmp, void *ctx);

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

struct sp_map {
	struct sp_map_entry *entries; /**< entries[0..len) are in insertion order. */
	size_t len;                   /**< Number of entries. */
	size_t cap;                   /**< Allocated entries. */
	int32_t *index;               /**< Hash table of positions in entries; -1 is a free slot. */
	size_t index_cap;             /**< Slots of index, a power of two. */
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
 * @brief Creates an empty map.
 *
 * @return The map.
 */

struct sp_map *sp_map_new(void);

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

void sp_map_set(struct sp_map *m, const char *key, void *value);

/**
 * @brief Reads the value stored under a key.
 *
 * @param m    Map to read; may be NULL.
 * @param key  Key to look up.
 * @return The value; NULL when the key is absent. Use sp_map_has() where a
 *         NULL value may be stored.
 */

void *sp_map_get(const struct sp_map *m, const char *key);

/**
 * @brief Tells whether a map has a key.
 *
 * @param m    Map to read; may be NULL.
 * @param key  Key to look up.
 * @return true when the key is present, whatever its value.
 */

bool sp_map_has(const struct sp_map *m, const char *key);

/**
 * @brief Removes a key.
 *
 * @param m    Map to change.
 * @param key  Key to remove.
 * @return false when the key was absent.
 */

bool sp_map_del(struct sp_map *m, const char *key);

/**
 * @brief Removes a key and returns its value.
 *
 * @param m    Map to change.
 * @param key  Key to remove.
 * @return The value; NULL when the key was absent.
 */

void *sp_map_pop(struct sp_map *m, const char *key);

/**
 * @brief Stores a value under a key unless the map already has that key.
 *
 * @param m     Map to change.
 * @param key   Key to look up.
 * @param dflt  Value stored when the key is absent.
 * @return The value now under the key.
 */

void *sp_map_setdefault(struct sp_map *m, const char *key, void *dflt);

/**
 * @brief Counts the entries of a map.
 *
 * @param m  Map to read; may be NULL.
 * @return The number of entries.
 */

size_t sp_map_len(const struct sp_map *m);

/**
 * @brief Empties a map.
 *
 * @param m  Map to empty.
 */

void sp_map_clear(struct sp_map *m);

/**
 * @brief Copies a map; the values themselves are shared.
 *
 * @param m  Map to copy; may be NULL.
 * @return The copy.
 */

struct sp_map *sp_map_copy(const struct sp_map *m);

/**
 * @brief Stores every entry of another map, replacing the values of the keys
 *        both have.
 *
 * @param m      Map to change.
 * @param other  Entries to store; may be NULL.
 */

void sp_map_update(struct sp_map *m, const struct sp_map *other);

/**
 * @brief Lists the keys of a map in insertion order.
 *
 * @param m  Map to read; may be NULL.
 * @return The keys.
 */

struct sp_strv *sp_map_keys(const struct sp_map *m);

/**
 * @brief Lists the values of a map in insertion order.
 *
 * @param m  Map to read; may be NULL.
 * @return The values.
 */

struct sp_vec *sp_map_values(const struct sp_map *m);

/**
 * @brief A set of strings, kept in insertion order.
 */

struct sp_set {
	struct sp_map map; /**< The keys are the members. */
};

/**
 * @brief Creates an empty set.
 *
 * @return The set.
 */

struct sp_set *sp_set_new(void);

/**
 * @brief Creates a set from its arguments.
 *
 * @param first  First member.
 * @param ...    The other members, then the NULL that ends them.
 * @return The set.
 */

struct sp_set *sp_set_of(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Creates a set from a list of strings.
 *
 * @param v  Members to add; may be NULL.
 * @return The set.
 */

struct sp_set *sp_set_from_strv(const struct sp_strv *v);

/**
 * @brief Adds a member to a set.
 *
 * @param s     Set to change.
 * @param item  Member to add.
 * @return false when the set already had it.
 */

bool sp_set_add(struct sp_set *s, const char *item);

/**
 * @brief Tells whether a set has a member.
 *
 * @param s     Set to read; may be NULL.
 * @param item  Member to look up.
 * @return true when the set has it.
 */

bool sp_set_has(const struct sp_set *s, const char *item);

/**
 * @brief Removes a member from a set.
 *
 * @param s     Set to change.
 * @param item  Member to remove.
 * @return false when the set did not have it.
 */

bool sp_set_del(struct sp_set *s, const char *item);

/**
 * @brief Counts the members of a set.
 *
 * @param s  Set to read; may be NULL.
 * @return The number of members.
 */

size_t sp_set_len(const struct sp_set *s);

/**
 * @brief Lists the members of a set in insertion order.
 *
 * @param s  Set to read; may be NULL.
 * @return The members.
 */

struct sp_strv *sp_set_items(const struct sp_set *s);

/**
 * @brief Lists the members of a set in code-point order.
 *
 * @param s  Set to read; may be NULL.
 * @return The members, sorted.
 */

struct sp_strv *sp_set_sorted(const struct sp_set *s);

/**
 * @brief Copies a set.
 *
 * @param s  Set to copy; may be NULL.
 * @return The copy.
 */

struct sp_set *sp_set_copy(const struct sp_set *s);

/**
 * @brief Adds every member of another set.
 *
 * @param s      Set to change.
 * @param other  Members to add; may be NULL.
 */

void sp_set_update(struct sp_set *s, const struct sp_set *other);

/**
 * @brief Builds the set of the members of either set.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return A new set: the members of a, then those only b has.
 */

struct sp_set *sp_set_union(const struct sp_set *a, const struct sp_set *b);

/**
 * @brief Builds the set of the members both sets have.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return A new set, in the order of a.
 */

struct sp_set *sp_set_intersection(const struct sp_set *a, const struct sp_set *b);

/**
 * @brief Builds the set of the members of a that b does not have.
 *
 * @param a  Set to filter; may be NULL.
 * @param b  Members to leave out; may be NULL.
 * @return A new set, in the order of a.
 */

struct sp_set *sp_set_difference(const struct sp_set *a, const struct sp_set *b);

/**
 * @brief Tells whether every member of a set belongs to another.
 *
 * @param a  Candidate subset; may be NULL.
 * @param b  Candidate superset; may be NULL.
 * @return true when b has every member of a.
 */

bool sp_set_issubset(const struct sp_set *a, const struct sp_set *b);

/**
 * @brief Tells whether two sets have no member in common.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return true when they share nothing.
 */

bool sp_set_isdisjoint(const struct sp_set *a, const struct sp_set *b);

/**
 * @brief Tells whether two sets have the same members, in any order.
 *
 * @param a  First set; may be NULL.
 * @param b  Second set; may be NULL.
 * @return true when they are equal.
 */

bool sp_set_eq(const struct sp_set *a, const struct sp_set *b);

#endif
