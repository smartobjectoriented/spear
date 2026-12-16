/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Dynamic values: untyped data made of None, booleans, numbers, strings,
 * lists and dicts, with its JSON reader and writer.
 *
 * None is the NULL pointer, everywhere: a list may hold NULL items and a
 * dict NULL values. Every accessor takes NULL and values of another kind
 * without failing, so "the string under k, else the empty string" is
 * spv_str_or(spv_get(d, "k"), ""). Dicts keep insertion order and have
 * string keys; a key that is not a string is stored as its text form.
 */

#ifndef SP_VAL_H
#define SP_VAL_H

#include <common/sp_coll.h>
#include <common/sp_core.h>
#include <common/sp_str.h>

/**
 * @brief What a value holds.
 */

enum spv_kind {
	SPV_NONE,  /**< None; also the kind of a NULL pointer. */
	SPV_BOOL,  /**< true or false. */
	SPV_INT,   /**< 64-bit signed integer. */
	SPV_FLOAT, /**< Double. */
	SPV_STR,   /**< UTF-8 string. */
	SPV_LIST,  /**< Ordered values. */
	SPV_DICT,  /**< Values under string keys, in insertion order. */
	SPV_PTR,   /**< Opaque C object. */
};

/**
 * @brief A dynamic value; u holds the member that kind selects.
 */

typedef struct sp_val {
	enum spv_kind kind;
	union {
		bool b;
		int64_t i;
		double f;
		const char *s;
		Vec *list; /**< Items are sp_val pointers. */
		Map *dict; /**< Values are sp_val pointers. */
		void *ptr;
	} u;
	const char *tag; /**< Names the struct behind a SPV_PTR. */
} sp_val;

/**
 * @brief Creates a boolean value.
 *
 * @param value  The boolean.
 * @return The value.
 */

sp_val *spv_bool(bool value);

/**
 * @brief Creates an integer value.
 *
 * @param value  The integer.
 * @return The value.
 */

sp_val *spv_int(int64_t value);

/**
 * @brief Creates a float value.
 *
 * @param value  The number.
 * @return The value.
 */

sp_val *spv_float(double value);

/**
 * @brief Creates a string value.
 *
 * @param s  The string, copied.
 * @return The value; None when s is NULL.
 */

sp_val *spv_str(const char *s);

/**
 * @brief Creates an empty list.
 *
 * @return The list.
 */

sp_val *spv_list(void);

/**
 * @brief Creates an empty dict.
 *
 * @return The dict.
 */

sp_val *spv_dict(void);

/**
 * @brief Wraps a C object so that a dict or a list can hold it.
 *
 * @param ptr  The object.
 * @param tag  Name of its struct.
 * @return The value.
 */

sp_val *spv_ptr(void *ptr, const char *tag);

/**
 * @brief Creates a list from its arguments.
 *
 * @param n    Number of items.
 * @param ...  The n items, as sp_val pointers; NULL is None.
 * @return The list.
 */

sp_val *spv_list_of(size_t n, ...);

/**
 * @brief Creates a dict from its arguments.
 *
 * @param key  First key; NULL for an empty dict.
 * @param ...  Its value, then alternating keys and values, then a NULL key.
 * @return The dict.
 */

sp_val *spv_dict_of(const char *key, ...);

/**
 * @brief Gives the kind of a value.
 *
 * @param v  Value to read.
 * @return The kind; SPV_NONE for NULL.
 */

enum spv_kind spv_kind(const sp_val *v);

/**
 * @brief Tells whether a value is None.
 *
 * @param v  Value to test.
 * @return true for NULL.
 */

bool spv_is_none(const sp_val *v);

/**
 * @brief Tells whether a value is a boolean.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_bool(const sp_val *v);

/**
 * @brief Tells whether a value is an integer.
 *
 * @param v  Value to test.
 * @return true when it is; false for a boolean.
 */

bool spv_is_int(const sp_val *v);

/**
 * @brief Tells whether a value is a float.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_float(const sp_val *v);

/**
 * @brief Tells whether a value is a number.
 *
 * @param v  Value to test.
 * @return true for an integer or a float; false for a boolean.
 */

bool spv_is_number(const sp_val *v);

/**
 * @brief Tells whether a value is a string.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_str(const sp_val *v);

/**
 * @brief Tells whether a value is a list.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_list(const sp_val *v);

/**
 * @brief Tells whether a value is a dict.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_dict(const sp_val *v);

/**
 * @brief Tells whether a value counts as true in a condition.
 *
 * @param v  Value to test.
 * @return false for None, false, 0, 0.0, "", an empty list and an empty dict.
 */

bool spv_truthy(const sp_val *v);

/**
 * @brief Reads a value as a string.
 *
 * @param v  Value to read.
 * @return The string; NULL when v is not a string.
 */

const char *spv_as_str(const sp_val *v);

/**
 * @brief Reads a value as a string, with a default.
 *
 * @param v     Value to read.
 * @param dflt  Returned when v is not a string or is "".
 * @return The string or dflt.
 */

const char *spv_str_or(const sp_val *v, const char *dflt);

/**
 * @brief Reads a value as an integer.
 *
 * @param v     Value to read.
 * @param dflt  Returned when v is not an integer, a float or a boolean.
 * @return The number, a float being truncated, or dflt.
 */

int64_t spv_as_int(const sp_val *v, int64_t dflt);

/**
 * @brief Reads a value as a float.
 *
 * @param v     Value to read.
 * @param dflt  Returned when v is not an integer, a float or a boolean.
 * @return The number or dflt.
 */

double spv_as_float(const sp_val *v, double dflt);

/**
 * @brief Reads the C object a value wraps.
 *
 * @param v  Value to read.
 * @return The object; NULL when v is not a SPV_PTR.
 */

void *spv_as_ptr(const sp_val *v);

/**
 * @brief Writes a value as text for a reader.
 *
 * @param v  Value to write.
 * @return A string as it is; any other value as spv_repr() writes it.
 */

char *spv_to_str(const sp_val *v);

/**
 * @brief Writes a value as a literal.
 *
 * @param v  Value to write.
 * @return None, True, False, the number, the quoted string, [a, b] or
 *         {'k': v}, nested values included; <tag object> for an opaque object.
 */

char *spv_repr(const sp_val *v);

/**
 * @brief Measures a value.
 *
 * @param v  Value to measure.
 * @return The code points of a string, the items of a list or a dict; 0 for
 *         any other kind.
 */

size_t spv_len(const sp_val *v);

/**
 * @brief Tells whether two values are equal, in depth.
 *
 * Numbers compare by value whatever their kind: 1, 1.0 and true are equal.
 * Dicts compare whatever their order, opaque objects by identity.
 *
 * @param a  First value.
 * @param b  Second value.
 * @return true when they are equal.
 */

bool spv_eq(const sp_val *a, const sp_val *b);

/**
 * @brief Orders two values, for sorting.
 *
 * None comes first, then numbers by value, then strings in code-point order,
 * then the rest; lists compare item by item.
 *
 * @param a  First value.
 * @param b  Second value.
 * @return Negative, zero or positive as a sorts before, with or after b.
 */

int spv_cmp(const sp_val *a, const sp_val *b);

/**
 * @brief Copies a value one level deep: a new list or dict shares its items.
 *
 * @param v  Value to copy.
 * @return The copy; None for None.
 */

sp_val *spv_copy(const sp_val *v);

/**
 * @brief Copies a value and, recursively, the lists and dicts it holds.
 *
 * @param v  Value to copy.
 * @return The copy; opaque objects are shared.
 */

sp_val *spv_deepcopy(const sp_val *v);

/**
 * @brief Reads the item at a position of a list.
 *
 * @param list   List to read.
 * @param index  Position; negative counts from the end.
 * @return The item; None when index is out of range or list is not a list.
 */

sp_val *spv_at(const sp_val *list, int64_t index);

/**
 * @brief Appends an item to a list.
 *
 * @param list  List to extend; anything else is a fatal error.
 * @param item  Item to append.
 */

void spv_append(sp_val *list, sp_val *item);

/**
 * @brief Appends every item of another list.
 *
 * @param list   List to extend; anything else is a fatal error.
 * @param other  Items to append; ignored when not a list.
 */

void spv_extend(sp_val *list, const sp_val *other);

/**
 * @brief Inserts an item before a position of a list.
 *
 * @param list   List to change; anything else is a fatal error.
 * @param index  Position; negative counts from the end, out of range is
 *               clamped to the nearest end.
 * @param item   Item to insert.
 */

void spv_insert(sp_val *list, int64_t index, sp_val *item);

/**
 * @brief Removes the item at a position of a list and returns it.
 *
 * @param list   List to change; anything else is a fatal error.
 * @param index  Position; negative counts from the end.
 * @return The item; NULL with a pending error on failure, to tell apart from
 *         a None item with sp_err().
 * @exception IndexError when index is out of range.
 */

sp_val *spv_pop(sp_val *list, int64_t index);

/**
 * @brief Copies the items [start, end) of a list.
 *
 * @param list   List to slice.
 * @param start  First item; negative counts from the end.
 * @param end    Item after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return A new list; empty when list is not a list.
 */

sp_val *spv_slice(const sp_val *list, int64_t start, int64_t end);

/**
 * @brief Tells whether a value contains another.
 *
 * @param v     A list, a dict or a string.
 * @param item  Looked up as an equal item of a list, a key of a dict or a
 *              substring of a string.
 * @return true when it is found; false for any other kind of v.
 */

bool spv_contains(const sp_val *v, const sp_val *item);

/**
 * @brief Tells whether a value contains a string.
 *
 * @param v     A list, a dict or a string.
 * @param item  Looked up as spv_contains() does.
 * @return true when it is found; false when item is NULL.
 */

bool spv_contains_str(const sp_val *v, const char *item);

/**
 * @brief Sorts a list in place; items that compare equal keep their order.
 *
 * @param list  List to sort; anything else is a fatal error.
 * @param cmp   Ordering of two items; NULL for spv_cmp().
 * @param ctx   Passed to cmp.
 */

void spv_sort(sp_val *list, sp_cmp_fn cmp, void *ctx);

/**
 * @brief Creates a list of string values.
 *
 * @param v  Strings to copy; may be NULL.
 * @return The list.
 */

sp_val *spv_from_strv(const Strv *v);

/**
 * @brief Lists the items of a list as strings.
 *
 * @param list  List to read.
 * @return The strings, an item that is not a string being written as
 *         spv_to_str() does; empty when list is not a list.
 */

Strv *spv_to_strv(const sp_val *list);

/**
 * @brief Runs the statement that follows for every item of a list, with the
 *        item in the variable item. A value that is not a list has no item.
 */

#define SPV_LIST_FOREACH(lst, item)                                                   \
	for (size_t sp_i_##item = 0;                                                  \
	     spv_is_list(lst) && sp_i_##item < (lst)->u.list->len &&                  \
	     ((item) = (sp_val *)(lst)->u.list->items[sp_i_##item], 1);               \
	     sp_i_##item++)

/**
 * @brief Reads the value under a key of a dict.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return The value; None when the key is absent, holds None, or d is not a
 *         dict.
 */

sp_val *spv_get(const sp_val *d, const char *key);

/**
 * @brief Tells whether a dict has a key.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return true when the key is present, even with None; false when d is not
 *         a dict.
 */

bool spv_has(const sp_val *d, const char *key);

/**
 * @brief Stores a value under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key; setting one the dict already has keeps its position.
 * @param value  Value to store.
 */

void spv_set(sp_val *d, const char *key, sp_val *value);

/**
 * @brief Stores a string under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  String to store; NULL stores None.
 */

void spv_set_str(sp_val *d, const char *key, const char *value);

/**
 * @brief Stores an integer under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  Integer to store.
 */

void spv_set_int(sp_val *d, const char *key, int64_t value);

/**
 * @brief Stores a float under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  Number to store.
 */

void spv_set_float(sp_val *d, const char *key, double value);

/**
 * @brief Stores a boolean under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  Boolean to store.
 */

void spv_set_bool(sp_val *d, const char *key, bool value);

/**
 * @brief Reads the string under a key of a dict.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return The string; NULL when the key is absent or does not hold a string.
 */

const char *spv_get_str(const sp_val *d, const char *key);

/**
 * @brief Reads the integer under a key of a dict.
 *
 * @param d     Dict to read.
 * @param key   Key to look up.
 * @param dflt  Returned when the key is absent or does not hold a number.
 * @return The number, as spv_as_int() reads it, or dflt.
 */

int64_t spv_get_int(const sp_val *d, const char *key, int64_t dflt);

/**
 * @brief Reads the float under a key of a dict.
 *
 * @param d     Dict to read.
 * @param key   Key to look up.
 * @param dflt  Returned when the key is absent or does not hold a number.
 * @return The number, as spv_as_float() reads it, or dflt.
 */

double spv_get_float(const sp_val *d, const char *key, double dflt);

/**
 * @brief Reads the value under a key of a dict as a condition.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return What spv_truthy() gives for the value; false when the key is absent.
 */

bool spv_get_bool(const sp_val *d, const char *key);

/**
 * @brief Stores a value under a key unless the dict already has that key.
 *
 * @param d     Dict to change; anything else is a fatal error.
 * @param key   Key to look up.
 * @param dflt  Value stored when the key is absent.
 * @return The value now under the key.
 */

sp_val *spv_setdefault(sp_val *d, const char *key, sp_val *dflt);

/**
 * @brief Removes a key of a dict and returns its value.
 *
 * @param d    Dict to change.
 * @param key  Key to remove.
 * @return The value; None when the key was absent or d is not a dict.
 */

sp_val *spv_pop_key(sp_val *d, const char *key);

/**
 * @brief Removes a key of a dict.
 *
 * @param d    Dict to change.
 * @param key  Key to remove.
 * @return false when the key was absent or d is not a dict.
 */

bool spv_del(sp_val *d, const char *key);

/**
 * @brief Stores every entry of another dict, replacing the values of the keys
 *        both have.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param other  Entries to store; ignored when not a dict.
 */

void spv_update(sp_val *d, const sp_val *other);

/**
 * @brief Lists the keys of a dict in insertion order.
 *
 * @param d  Dict to read.
 * @return The keys; empty when d is not a dict.
 */

Strv *spv_keys(const sp_val *d);

/**
 * @brief Runs the statement that follows for every entry of a dict, in
 *        insertion order, with the key in k and the value in v. A value that
 *        is not a dict has no entry.
 */

#define SPV_DICT_FOREACH(d, k, v)                                                     \
	for (size_t sp_i_##k = 0;                                                     \
	     spv_is_dict(d) && sp_i_##k < (d)->u.dict->len &&                         \
	     ((k) = (d)->u.dict->entries[sp_i_##k].key,                               \
	      (v) = (sp_val *)(d)->u.dict->entries[sp_i_##k].value, 1);               \
	     sp_i_##k++)

/*
 * Flags of sp_json_dumps_ex().
 *
 * JSON output is byte-compatible with the files the harness already wrote:
 * floats in their shortest round-trip form, keys in insertion order, ", "
 * and ": " as separators, non-ASCII characters as \uXXXX escapes. The flags
 * change one of these each.
 */

#define SP_JSON_UNICODE (1 << 0)   /**< Write non-ASCII characters as UTF-8. */
#define SP_JSON_SORT_KEYS (1 << 1) /**< Write the keys of a dict in code-point order. */
#define SP_JSON_COMPACT (1 << 2)   /**< Use "," and ":" as separators. */
#define SP_JSON_DEFAULT_STR (1 << 3) /**< Write an opaque object as its text form. */
#define SP_JSON_NO_NAN (1 << 4)      /**< Refuse NaN and the infinities with a ValueError. */

/**
 * @brief Reads a JSON document.
 *
 * NaN, Infinity and -Infinity are accepted. An integer that does not fit in
 * 64 bits is read as a float.
 *
 * @param text  The document.
 * @return The value. A JSON null is None, hence NULL too: test sp_err() to
 *         tell it from a failure.
 * @exception JSONDecodeError when text is not JSON; the message ends with
 *            ": line L column C (char N)".
 * @exception RecursionError when lists and dicts are nested too deep.
 */

sp_val *sp_json_loads(const char *text);

/**
 * @brief Reads a JSON document and reports an object key written twice.
 *
 * The document is read as sp_json_loads() reads it: the last value of a
 * repeated key wins. The caller decides whether a repeated key is an error.
 *
 * @param text     The document.
 * @param dup_key  Receives the first key found twice in one object; NULL when
 *                 there is none or when reading failed.
 * @return The value, as sp_json_loads().
 * @exception JSONDecodeError when text is not JSON.
 * @exception RecursionError when lists and dicts are nested too deep.
 */

sp_val *sp_json_loads_dup(const char *text, const char **dup_key);

/**
 * @brief Reads a JSON document whose strings may hold raw control characters.
 *
 * Otherwise as sp_json_loads(): for text written by a model, where a literal
 * newline inside a string is common.
 *
 * @param text  The document.
 * @return The value, as sp_json_loads().
 * @exception JSONDecodeError when text is not JSON.
 * @exception RecursionError when lists and dicts are nested too deep.
 */

sp_val *sp_json_loads_lax(const char *text);

/**
 * @brief Writes a value as JSON on one line, in ASCII.
 *
 * @param v  Value to write.
 * @return The JSON text; NULL with a pending error on failure.
 * @exception TypeError when v holds an opaque object.
 */

char *sp_json_dumps(const sp_val *v);

/**
 * @brief Writes a value as JSON with a chosen layout.
 *
 * @param v       Value to write.
 * @param flags   SP_JSON_ flags, or-ed; 0 for none.
 * @param indent  Spaces per nesting level, one item per line; negative
 *                writes one line.
 * @return The JSON text; NULL with a pending error on failure.
 * @exception TypeError when v holds an opaque object and SP_JSON_DEFAULT_STR
 *            is not set.
 */

char *sp_json_dumps_ex(const sp_val *v, int flags, int indent);

#endif
