/* SPDX-License-Identifier: Apache-2.0 */
/* Dynamic values and their JSON writer and reader. */

#include <common/sp_val.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>

/**
 * @brief Allocates a value of a kind, its content zeroed.
 *
 * @param kind  Kind of the value.
 * @return The value.
 */

static sp_val *new_val(enum spv_kind kind)
{
	sp_val *v = SP_NEW(sp_val);

	v->kind = kind;

	return v;
}

/**
 * @brief Creates a boolean value.
 *
 * @param value  The boolean.
 * @return The value.
 */

sp_val *spv_bool(bool value)
{
	sp_val *v = new_val(SPV_BOOL);

	v->u.b = value;

	return v;
}

/**
 * @brief Creates an integer value.
 *
 * @param value  The integer.
 * @return The value.
 */

sp_val *spv_int(int64_t value)
{
	sp_val *v = new_val(SPV_INT);

	v->u.i = value;

	return v;
}

/**
 * @brief Creates a float value.
 *
 * @param value  The number.
 * @return The value.
 */

sp_val *spv_float(double value)
{
	sp_val *v = new_val(SPV_FLOAT);

	v->u.f = value;

	return v;
}

/**
 * @brief Creates a string value.
 *
 * @param s  The string, copied.
 * @return The value; None when s is NULL.
 */

sp_val *spv_str(const char *s)
{
	sp_val *v;

	if (!s)
		return NULL;

	v = new_val(SPV_STR);
	v->u.s = sp_strdup(s);

	return v;
}

/**
 * @brief Creates an empty list.
 *
 * @return The list.
 */

sp_val *spv_list(void)
{
	sp_val *v = new_val(SPV_LIST);

	v->u.list = sp_vec_new();

	return v;
}

/**
 * @brief Creates an empty dict.
 *
 * @return The dict.
 */

sp_val *spv_dict(void)
{
	sp_val *v = new_val(SPV_DICT);

	v->u.dict = sp_map_new();

	return v;
}

/**
 * @brief Wraps a C object so that a dict or a list can hold it.
 *
 * @param ptr  The object.
 * @param tag  Name of its struct.
 * @return The value.
 */

sp_val *spv_ptr(void *ptr, const char *tag)
{
	sp_val *v = new_val(SPV_PTR);

	v->u.ptr = ptr;
	v->tag = tag;

	return v;
}

/**
 * @brief Creates a list from its arguments.
 *
 * @param n    Number of items.
 * @param ...  The n items, as sp_val pointers; NULL is None.
 * @return The list.
 */

sp_val *spv_list_of(size_t n, ...)
{
	sp_val *list = spv_list();
	va_list ap;
	size_t i;

	va_start(ap, n);

	for (i = 0; i < n; i++)
		spv_append(list, va_arg(ap, sp_val *));

	va_end(ap);

	return list;
}

/**
 * @brief Creates a dict from its arguments.
 *
 * @param key  First key; NULL for an empty dict.
 * @param ...  Its value, then alternating keys and values, then a NULL key.
 * @return The dict.
 */

sp_val *spv_dict_of(const char *key, ...)
{
	sp_val *d = spv_dict();
	va_list ap;

	va_start(ap, key);

	for (; key; key = va_arg(ap, const char *))
		spv_set(d, key, va_arg(ap, sp_val *));

	va_end(ap);

	return d;
}

/**
 * @brief Gives the kind of a value.
 *
 * @param v  Value to read.
 * @return The kind; SPV_NONE for NULL.
 */

enum spv_kind spv_kind(const sp_val *v)
{
	return v ? v->kind : SPV_NONE;
}

/**
 * @brief Tells whether a value is None.
 *
 * @param v  Value to test.
 * @return true for NULL.
 */

bool spv_is_none(const sp_val *v)
{
	return !v || v->kind == SPV_NONE;
}

/**
 * @brief Tells whether a value is a boolean.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_bool(const sp_val *v)
{
	return v && v->kind == SPV_BOOL;
}

/**
 * @brief Tells whether a value is an integer.
 *
 * @param v  Value to test.
 * @return true when it is; false for a boolean.
 */

bool spv_is_int(const sp_val *v)
{
	return v && v->kind == SPV_INT;
}

/**
 * @brief Tells whether a value is a float.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_float(const sp_val *v)
{
	return v && v->kind == SPV_FLOAT;
}

/**
 * @brief Tells whether a value is a number.
 *
 * @param v  Value to test.
 * @return true for an integer or a float; false for a boolean.
 */

bool spv_is_number(const sp_val *v)
{
	return v && (v->kind == SPV_INT || v->kind == SPV_FLOAT);
}

/**
 * @brief Tells whether a value is a string.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_str(const sp_val *v)
{
	return v && v->kind == SPV_STR;
}

/**
 * @brief Tells whether a value is a list.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_list(const sp_val *v)
{
	return v && v->kind == SPV_LIST;
}

/**
 * @brief Tells whether a value is a dict.
 *
 * @param v  Value to test.
 * @return true when it is.
 */

bool spv_is_dict(const sp_val *v)
{
	return v && v->kind == SPV_DICT;
}

/**
 * @brief Tells whether a value counts as true in a condition.
 *
 * @param v  Value to test.
 * @return false for None, false, 0, 0.0, "", an empty list and an empty dict.
 */

bool spv_truthy(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return false;
	case SPV_BOOL:
		return v->u.b;
	case SPV_INT:
		return v->u.i != 0;
	case SPV_FLOAT:
		return v->u.f != 0;
	case SPV_STR:
		return v->u.s[0] != '\0';
	case SPV_LIST:
		return v->u.list->len != 0;
	case SPV_DICT:
		return v->u.dict->len != 0;
	case SPV_PTR:
		return v->u.ptr != NULL;
	}

	return false;
}

/**
 * @brief Reads a value as a string.
 *
 * @param v  Value to read.
 * @return The string; NULL when v is not a string.
 */

const char *spv_as_str(const sp_val *v)
{
	return spv_is_str(v) ? v->u.s : NULL;
}

/**
 * @brief Reads a value as a string, with a default.
 *
 * @param v     Value to read.
 * @param dflt  Returned when v is not a string or is "".
 * @return The string or dflt.
 */

const char *spv_str_or(const sp_val *v, const char *dflt)
{
	return spv_is_str(v) && v->u.s[0] ? v->u.s : dflt;
}

/**
 * @brief Reads a value as an integer.
 *
 * @param v     Value to read.
 * @param dflt  Returned when v is not an integer, a float or a boolean.
 * @return The number, a float being truncated, or dflt.
 */

int64_t spv_as_int(const sp_val *v, int64_t dflt)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
		return v->u.b;
	case SPV_INT:
		return v->u.i;
	case SPV_FLOAT:
		return (int64_t)v->u.f;
	default:
		return dflt;
	}
}

/**
 * @brief Reads a value as a float.
 *
 * @param v     Value to read.
 * @param dflt  Returned when v is not an integer, a float or a boolean.
 * @return The number or dflt.
 */

double spv_as_float(const sp_val *v, double dflt)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
		return v->u.b;
	case SPV_INT:
		return (double)v->u.i;
	case SPV_FLOAT:
		return v->u.f;
	default:
		return dflt;
	}
}

/**
 * @brief Reads the C object a value wraps.
 *
 * @param v  Value to read.
 * @return The object; NULL when v is not a SPV_PTR.
 */

void *spv_as_ptr(const sp_val *v)
{
	return v && v->kind == SPV_PTR ? v->u.ptr : NULL;
}

/**
 * @brief Appends the literal form of a value, and of what it holds, to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param v    Value to write.
 */

static void repr_into(struct sp_buf *buf, const sp_val *v)
{
	size_t i;

	switch (spv_kind(v)) {
	case SPV_NONE:
		sp_buf_add(buf, "None");
		break;
	case SPV_BOOL:
		sp_buf_add(buf, v->u.b ? "True" : "False");
		break;
	case SPV_INT:
		sp_buf_addf(buf, "%lld", (long long)v->u.i);
		break;
	case SPV_FLOAT:
		sp_buf_add(buf, sp_float_repr(v->u.f));
		break;
	case SPV_STR:
		sp_buf_add(buf, sp_repr(v->u.s));
		break;
	case SPV_LIST:
		sp_buf_addc(buf, '[');

		for (i = 0; i < v->u.list->len; i++) {
			if (i)
				sp_buf_add(buf, ", ");

			repr_into(buf, static_cast<const sp_val*>(v->u.list->items[i]));
		}

		sp_buf_addc(buf, ']');
		break;
	case SPV_DICT:
		sp_buf_addc(buf, '{');

		for (i = 0; i < v->u.dict->len; i++) {
			if (i)
				sp_buf_add(buf, ", ");

			sp_buf_add(buf, sp_repr(v->u.dict->entries[i].key));
			sp_buf_add(buf, ": ");
			repr_into(buf, static_cast<const sp_val*>(v->u.dict->entries[i].value));
		}

		sp_buf_addc(buf, '}');
		break;
	case SPV_PTR:
		sp_buf_addf(buf, "<%s object>", v->tag ? v->tag : "opaque");
		break;
	}
}

/**
 * @brief Writes a value as a literal.
 *
 * @param v  Value to write.
 * @return None, True, False, the number, the quoted string, [a, b] or
 *         {'k': v}, nested values included; <tag object> for an opaque object.
 */

char *spv_repr(const sp_val *v)
{
	struct sp_buf *buf = sp_buf_new();

	repr_into(buf, v);

	return sp_buf_str(buf);
}

/**
 * @brief Writes a value as text for a reader.
 *
 * @param v  Value to write.
 * @return A string as it is; any other value as spv_repr() writes it.
 */

char *spv_to_str(const sp_val *v)
{
	if (spv_is_str(v))
		return sp_strdup(v->u.s);

	return spv_repr(v);
}

/**
 * @brief Measures a value.
 *
 * @param v  Value to measure.
 * @return The code points of a string, the items of a list or a dict; 0 for
 *         any other kind.
 */

size_t spv_len(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_STR:
		return sp_cplen(v->u.s);
	case SPV_LIST:
		return v->u.list->len;
	case SPV_DICT:
		return v->u.dict->len;
	default:
		return 0;
	}
}

/**
 * @brief Tells whether a value compares as a number.
 *
 * @param v  Value to test.
 * @return true for a boolean, an integer or a float.
 */

static bool is_numeric(const sp_val *v)
{
	return v && (v->kind == SPV_BOOL || v->kind == SPV_INT || v->kind == SPV_FLOAT);
}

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

bool spv_eq(const sp_val *a, const sp_val *b)
{
	size_t i;

	if (spv_is_none(a) || spv_is_none(b))
		return spv_is_none(a) && spv_is_none(b);

	if (is_numeric(a) && is_numeric(b)) {
		if (a->kind != SPV_FLOAT && b->kind != SPV_FLOAT)
			return spv_as_int(a, 0) == spv_as_int(b, 0);

		return spv_as_float(a, 0) == spv_as_float(b, 0);
	}

	if (a->kind != b->kind)
		return false;

	switch (a->kind) {
	case SPV_STR:
		return strcmp(a->u.s, b->u.s) == 0;
	case SPV_LIST:
		if (a->u.list->len != b->u.list->len)
			return false;

		for (i = 0; i < a->u.list->len; i++)
			if (!spv_eq(static_cast<const sp_val*>(a->u.list->items[i]), static_cast<const sp_val*>(b->u.list->items[i])))
				return false;

		return true;
	case SPV_DICT:
		if (a->u.dict->len != b->u.dict->len)
			return false;

		for (i = 0; i < a->u.dict->len; i++) {
			const char *key = a->u.dict->entries[i].key;

			if (!sp_map_has(b->u.dict, key) ||
			    !spv_eq(static_cast<const sp_val*>(a->u.dict->entries[i].value), static_cast<const sp_val*>(sp_map_get(b->u.dict, key))))
				return false;
		}

		return true;
	case SPV_PTR:
		return a->u.ptr == b->u.ptr;
	default:
		return false;
	}
}

/**
 * @brief Ranks the kind of a value for spv_cmp().
 *
 * @param v  Value to rank.
 * @return 0 for None, 1 for a number, 2 for a string, 3 for anything else.
 */

static int kind_rank(const sp_val *v)
{
	if (spv_is_none(v))
		return 0;

	if (is_numeric(v))
		return 1;

	return v->kind == SPV_STR ? 2 : 3;
}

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

int spv_cmp(const sp_val *a, const sp_val *b)
{
	int ra = kind_rank(a), rb = kind_rank(b);
	size_t i;

	if (ra != rb)
		return ra < rb ? -1 : 1;

	if (ra == 1) {
		double fa = spv_as_float(a, 0), fb = spv_as_float(b, 0);

		if (a->kind != SPV_FLOAT && b->kind != SPV_FLOAT) {
			int64_t ia = spv_as_int(a, 0), ib = spv_as_int(b, 0);

			return ia < ib ? -1 : ia > ib;
		}

		return fa < fb ? -1 : fa > fb;
	}

	if (ra == 2)
		return strcmp(a->u.s, b->u.s);

	if (spv_is_list(a) && spv_is_list(b)) {
		for (i = 0; i < a->u.list->len && i < b->u.list->len; i++) {
			int c = spv_cmp(static_cast<const sp_val*>(a->u.list->items[i]), static_cast<const sp_val*>(b->u.list->items[i]));

			if (c)
				return c;
		}

		return a->u.list->len < b->u.list->len ? -1 : a->u.list->len > b->u.list->len;
	}

	return 0;
}

/**
 * @brief Copies a value one level deep: a new list or dict shares its items.
 *
 * @param v  Value to copy.
 * @return The copy; None for None.
 */

sp_val *spv_copy(const sp_val *v)
{
	sp_val *out;

	if (!v)
		return NULL;

	out = new_val(v->kind);
	*out = *v;

	if (v->kind == SPV_LIST)
		out->u.list = sp_vec_copy(v->u.list);
	else if (v->kind == SPV_DICT)
		out->u.dict = sp_map_copy(v->u.dict);

	return out;
}

/**
 * @brief Copies a value and, recursively, the lists and dicts it holds.
 *
 * @param v  Value to copy.
 * @return The copy; opaque objects are shared.
 */

sp_val *spv_deepcopy(const sp_val *v)
{
	sp_val *out = spv_copy(v);
	size_t i;

	if (spv_is_list(out)) {
		for (i = 0; i < out->u.list->len; i++)
			out->u.list->items[i] = spv_deepcopy(static_cast<const sp_val*>(out->u.list->items[i]));
	} else if (spv_is_dict(out)) {
		for (i = 0; i < out->u.dict->len; i++)
			out->u.dict->entries[i].value = spv_deepcopy(static_cast<const sp_val*>(out->u.dict->entries[i].value));
	}

	return out;
}

/**
 * @brief Reads the item at a position of a list.
 *
 * @param list   List to read.
 * @param index  Position; negative counts from the end.
 * @return The item; None when index is out of range or list is not a list.
 */

sp_val *spv_at(const sp_val *list, int64_t index)
{
	return spv_is_list(list) ? static_cast<sp_val *>(sp_vec_at(list->u.list, index)) : NULL;
}

/**
 * @brief Ends the program when a value is not of the kind a function requires.
 *
 * @param v     Value to check.
 * @param kind  SPV_LIST or SPV_DICT.
 * @param what  Name of the calling function, for the message.
 */

static void need(const sp_val *v, enum spv_kind kind, const char *what)
{
	if (spv_kind(v) != kind)
		sp_panic("%s: value is not a %s", what, kind == SPV_LIST ? "list" : "dict");
}

/**
 * @brief Appends an item to a list.
 *
 * @param list  List to extend; anything else is a fatal error.
 * @param item  Item to append.
 */

void spv_append(sp_val *list, sp_val *item)
{
	need(list, SPV_LIST, "spv_append");
	sp_vec_push(list->u.list, item);
}

/**
 * @brief Appends every item of another list.
 *
 * @param list   List to extend; anything else is a fatal error.
 * @param other  Items to append; ignored when not a list.
 */

void spv_extend(sp_val *list, const sp_val *other)
{
	need(list, SPV_LIST, "spv_extend");

	if (spv_is_list(other))
		sp_vec_extend(list->u.list, other->u.list);
}

/**
 * @brief Inserts an item before a position of a list.
 *
 * @param list   List to change; anything else is a fatal error.
 * @param index  Position; negative counts from the end, out of range is
 *               clamped to the nearest end.
 * @param item   Item to insert.
 */

void spv_insert(sp_val *list, int64_t index, sp_val *item)
{
	need(list, SPV_LIST, "spv_insert");
	sp_vec_insert(list->u.list, index, item);
}

/**
 * @brief Removes the item at a position of a list and returns it.
 *
 * @param list   List to change; anything else is a fatal error.
 * @param index  Position; negative counts from the end.
 * @return The item; NULL with a pending error on failure, to tell apart from
 *         a None item with sp_err().
 * @exception IndexError when index is out of range.
 */

sp_val *spv_pop(sp_val *list, int64_t index)
{
	need(list, SPV_LIST, "spv_pop");

	return static_cast<sp_val*>(sp_vec_pop(list->u.list, index));
}

/**
 * @brief Copies the items [start, end) of a list.
 *
 * @param list   List to slice.
 * @param start  First item; negative counts from the end.
 * @param end    Item after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return A new list; empty when list is not a list.
 */

sp_val *spv_slice(const sp_val *list, int64_t start, int64_t end)
{
	sp_val *out = new_val(SPV_LIST);

	out->u.list = sp_vec_slice(spv_is_list(list) ? list->u.list : NULL, start, end);

	return out;
}

/**
 * @brief Tells whether a value contains another.
 *
 * @param v     A list, a dict or a string.
 * @param item  Looked up as an equal item of a list, a key of a dict or a
 *              substring of a string.
 * @return true when it is found; false for any other kind of v.
 */

bool spv_contains(const sp_val *v, const sp_val *item)
{
	size_t i;

	switch (spv_kind(v)) {
	case SPV_LIST:
		for (i = 0; i < v->u.list->len; i++)
			if (spv_eq(static_cast<const sp_val*>(v->u.list->items[i]), item))
				return true;

		return false;
	case SPV_DICT:
		return spv_is_str(item) && sp_map_has(v->u.dict, item->u.s);
	case SPV_STR:
		return spv_is_str(item) && sp_contains(v->u.s, item->u.s);
	default:
		return false;
	}
}

/**
 * @brief Tells whether a value contains a string.
 *
 * @param v     A list, a dict or a string.
 * @param item  Looked up as spv_contains() does.
 * @return true when it is found; false when item is NULL.
 */

bool spv_contains_str(const sp_val *v, const char *item)
{
	sp_val probe = {};

	probe.kind = SPV_STR;
	probe.u.s = item;

	return item && spv_contains(v, &probe);
}

/**
 * @brief Orders two values with spv_cmp(), for sp_vec_sort().
 *
 * @param a    First value.
 * @param b    Second value.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a sorts before, with or after b.
 */

static int cmp_vals(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return spv_cmp(static_cast<const sp_val*>(a), static_cast<const sp_val*>(b));
}

/**
 * @brief Sorts a list in place; items that compare equal keep their order.
 *
 * @param list  List to sort; anything else is a fatal error.
 * @param cmp   Ordering of two items; NULL for spv_cmp().
 * @param ctx   Passed to cmp.
 */

void spv_sort(sp_val *list, sp_cmp_fn cmp, void *ctx)
{
	need(list, SPV_LIST, "spv_sort");
	sp_vec_sort(list->u.list, cmp ? cmp : cmp_vals, ctx);
}

/**
 * @brief Creates a list of string values.
 *
 * @param v  Strings to copy; may be NULL.
 * @return The list.
 */

sp_val *spv_from_strv(const struct sp_strv *v)
{
	sp_val *list = spv_list();
	size_t i;

	for (i = 0; v && i < v->len; i++)
		spv_append(list, spv_str(v->items[i]));

	return list;
}

/**
 * @brief Lists the items of a list as strings.
 *
 * @param list  List to read.
 * @return The strings, an item that is not a string being written as
 *         spv_to_str() does; empty when list is not a list.
 */

struct sp_strv *spv_to_strv(const sp_val *list)
{
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; spv_is_list(list) && i < list->u.list->len; i++)
		sp_strv_push(out, spv_to_str(static_cast<const sp_val*>(list->u.list->items[i])));

	return out;
}

/**
 * @brief Reads the value under a key of a dict.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return The value; None when the key is absent, holds None, or d is not a
 *         dict.
 */

sp_val *spv_get(const sp_val *d, const char *key)
{
	return spv_is_dict(d) ? static_cast<sp_val *>(sp_map_get(d->u.dict, key)) : NULL;
}

/**
 * @brief Tells whether a dict has a key.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return true when the key is present, even with None; false when d is not
 *         a dict.
 */

bool spv_has(const sp_val *d, const char *key)
{
	return spv_is_dict(d) && sp_map_has(d->u.dict, key);
}

/**
 * @brief Stores a value under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key; setting one the dict already has keeps its position.
 * @param value  Value to store.
 */

void spv_set(sp_val *d, const char *key, sp_val *value)
{
	need(d, SPV_DICT, "spv_set");
	sp_map_set(d->u.dict, key, value);
}

/**
 * @brief Stores a string under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  String to store; NULL stores None.
 */

void spv_set_str(sp_val *d, const char *key, const char *value)
{
	spv_set(d, key, spv_str(value));
}

/**
 * @brief Stores an integer under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  Integer to store.
 */

void spv_set_int(sp_val *d, const char *key, int64_t value)
{
	spv_set(d, key, spv_int(value));
}

/**
 * @brief Stores a float under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  Number to store.
 */

void spv_set_float(sp_val *d, const char *key, double value)
{
	spv_set(d, key, spv_float(value));
}

/**
 * @brief Stores a boolean under a key of a dict.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param key    Key.
 * @param value  Boolean to store.
 */

void spv_set_bool(sp_val *d, const char *key, bool value)
{
	spv_set(d, key, spv_bool(value));
}

/**
 * @brief Reads the string under a key of a dict.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return The string; NULL when the key is absent or does not hold a string.
 */

const char *spv_get_str(const sp_val *d, const char *key)
{
	return spv_as_str(spv_get(d, key));
}

/**
 * @brief Reads the integer under a key of a dict.
 *
 * @param d     Dict to read.
 * @param key   Key to look up.
 * @param dflt  Returned when the key is absent or does not hold a number.
 * @return The number, as spv_as_int() reads it, or dflt.
 */

int64_t spv_get_int(const sp_val *d, const char *key, int64_t dflt)
{
	return spv_as_int(spv_get(d, key), dflt);
}

/**
 * @brief Reads the float under a key of a dict.
 *
 * @param d     Dict to read.
 * @param key   Key to look up.
 * @param dflt  Returned when the key is absent or does not hold a number.
 * @return The number, as spv_as_float() reads it, or dflt.
 */

double spv_get_float(const sp_val *d, const char *key, double dflt)
{
	return spv_as_float(spv_get(d, key), dflt);
}

/**
 * @brief Reads the value under a key of a dict as a condition.
 *
 * @param d    Dict to read.
 * @param key  Key to look up.
 * @return What spv_truthy() gives for the value; false when the key is absent.
 */

bool spv_get_bool(const sp_val *d, const char *key)
{
	return spv_truthy(spv_get(d, key));
}

/**
 * @brief Stores a value under a key unless the dict already has that key.
 *
 * @param d     Dict to change; anything else is a fatal error.
 * @param key   Key to look up.
 * @param dflt  Value stored when the key is absent.
 * @return The value now under the key.
 */

sp_val *spv_setdefault(sp_val *d, const char *key, sp_val *dflt)
{
	need(d, SPV_DICT, "spv_setdefault");

	return static_cast<sp_val*>(sp_map_setdefault(d->u.dict, key, dflt));
}

/**
 * @brief Removes a key of a dict and returns its value.
 *
 * @param d    Dict to change.
 * @param key  Key to remove.
 * @return The value; None when the key was absent or d is not a dict.
 */

sp_val *spv_pop_key(sp_val *d, const char *key)
{
	return spv_is_dict(d) ? static_cast<sp_val *>(sp_map_pop(d->u.dict, key)) : NULL;
}

/**
 * @brief Removes a key of a dict.
 *
 * @param d    Dict to change.
 * @param key  Key to remove.
 * @return false when the key was absent or d is not a dict.
 */

bool spv_del(sp_val *d, const char *key)
{
	return spv_is_dict(d) && sp_map_del(d->u.dict, key);
}

/**
 * @brief Stores every entry of another dict, replacing the values of the keys
 *        both have.
 *
 * @param d      Dict to change; anything else is a fatal error.
 * @param other  Entries to store; ignored when not a dict.
 */

void spv_update(sp_val *d, const sp_val *other)
{
	need(d, SPV_DICT, "spv_update");

	if (spv_is_dict(other))
		sp_map_update(d->u.dict, other->u.dict);
}

/**
 * @brief Lists the keys of a dict in insertion order.
 *
 * @param d  Dict to read.
 * @return The keys; empty when d is not a dict.
 */

struct sp_strv *spv_keys(const sp_val *d)
{
	return sp_map_keys(spv_is_dict(d) ? d->u.dict : NULL);
}

/**
 * @brief State of one sp_json_dumps_ex() call.
 */

struct writer {
	struct sp_buf *buf;
	int flags;
	int indent;
};

/**
 * @brief Writes a string as a JSON string, quotes and escapes included.
 *
 * @param w  Writer.
 * @param s  String to write.
 */

static void write_string(struct writer *w, const char *s)
{
	const char *p = s;

	sp_buf_addc(w->buf, '"');

	while (*p) {
		const char *before = p;
		uint32_t cp = sp_utf8_next(&p);

		switch (cp) {
		case '"':
			sp_buf_add(w->buf, "\\\"");
			continue;
		case '\\':
			sp_buf_add(w->buf, "\\\\");
			continue;
		case '\n':
			sp_buf_add(w->buf, "\\n");
			continue;
		case '\r':
			sp_buf_add(w->buf, "\\r");
			continue;
		case '\t':
			sp_buf_add(w->buf, "\\t");
			continue;
		case '\b':
			sp_buf_add(w->buf, "\\b");
			continue;
		case '\f':
			sp_buf_add(w->buf, "\\f");
			continue;
		default:
			break;
		}

		if (cp < 0x20) {
			sp_buf_addf(w->buf, "\\u%04x", cp);
		} else if (cp < 0x80) {
			sp_buf_addc(w->buf, (char)cp);
		} else if (!(w->flags & SP_JSON_UNICODE)) {
			if (cp >= 0x10000) {
				cp -= 0x10000;
				sp_buf_addf(w->buf, "\\u%04x\\u%04x", 0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF));
			} else {
				sp_buf_addf(w->buf, "\\u%04x", cp);
			}
		} else if (cp >= 0xDC80 && cp <= 0xDCFF && p - before == 1) {
			/* A byte that is not UTF-8 cannot be written as text. */

			sp_buf_add(w->buf, "\xEF\xBF\xBD");
		} else {
			sp_buf_addn(w->buf, before, (size_t)(p - before));
		}
	}

	sp_buf_addc(w->buf, '"');
}

/**
 * @brief Starts a new line, indented for a nesting level.
 *
 * @param w      Writer.
 * @param depth  Nesting level of what follows.
 */

static void write_newline(struct writer *w, int depth)
{
	int i;

	sp_buf_addc(w->buf, '\n');

	for (i = 0; i < depth * w->indent; i++)
		sp_buf_addc(w->buf, ' ');
}

/**
 * @brief Orders two entries of a dict by key, for SP_JSON_SORT_KEYS.
 *
 * @param a    First struct sp_map_entry.
 * @param b    Second struct sp_map_entry.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a sorts before, with or after b.
 */

static int cmp_entries(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return strcmp(((const struct sp_map_entry *)a)->key, ((const struct sp_map_entry *)b)->key);
}

/**
 * @brief Writes a value, and what it holds, as JSON.
 *
 * @param w      Writer.
 * @param v      Value to write.
 * @param depth  Nesting level of v.
 * @return 0; -1 with a pending error on failure.
 * @exception TypeError when v holds an opaque object and SP_JSON_DEFAULT_STR
 *            is not set.
 */

static int write_value(struct writer *w, const sp_val *v, int depth)
{
	const char *item_sep = w->indent >= 0 || (w->flags & SP_JSON_COMPACT) ? "," : ", ";
	const char *key_sep = w->flags & SP_JSON_COMPACT ? ":" : ": ";
	struct sp_vec *order;
	size_t i;

	switch (spv_kind(v)) {
	case SPV_NONE:
		sp_buf_add(w->buf, "null");
		return 0;
	case SPV_BOOL:
		sp_buf_add(w->buf, v->u.b ? "true" : "false");
		return 0;
	case SPV_INT:
		sp_buf_addf(w->buf, "%lld", (long long)v->u.i);
		return 0;
	case SPV_FLOAT:
		if ((w->flags & SP_JSON_NO_NAN) && !isfinite(v->u.f))
			return SP_RAISE_INT(&ValueError, "Out of range float values are not JSON compliant: %s",
					    sp_float_repr(v->u.f));

		if (isnan(v->u.f))
			sp_buf_add(w->buf, "NaN");
		else if (isinf(v->u.f))
			sp_buf_add(w->buf, v->u.f < 0 ? "-Infinity" : "Infinity");
		else
			sp_buf_add(w->buf, sp_float_repr(v->u.f));

		return 0;
	case SPV_STR:
		write_string(w, v->u.s);
		return 0;
	case SPV_LIST:
		if (!v->u.list->len) {
			sp_buf_add(w->buf, "[]");
			return 0;
		}

		sp_buf_addc(w->buf, '[');

		for (i = 0; i < v->u.list->len; i++) {
			if (i)
				sp_buf_add(w->buf, item_sep);

			if (w->indent >= 0)
				write_newline(w, depth + 1);

			if (write_value(w, static_cast<const sp_val*>(v->u.list->items[i]), depth + 1) < 0)
				return -1;
		}

		if (w->indent >= 0)
			write_newline(w, depth);

		sp_buf_addc(w->buf, ']');
		return 0;
	case SPV_DICT:
		if (!v->u.dict->len) {
			sp_buf_add(w->buf, "{}");
			return 0;
		}

		order = sp_vec_new();

		for (i = 0; i < v->u.dict->len; i++)
			sp_vec_push(order, &v->u.dict->entries[i]);

		if (w->flags & SP_JSON_SORT_KEYS)
			sp_vec_sort(order, cmp_entries, NULL);

		sp_buf_addc(w->buf, '{');

		for (i = 0; i < order->len; i++) {
			const struct sp_map_entry *e = static_cast<const sp_map_entry*>(order->items[i]);

			if (i)
				sp_buf_add(w->buf, item_sep);

			if (w->indent >= 0)
				write_newline(w, depth + 1);

			write_string(w, e->key);
			sp_buf_add(w->buf, key_sep);

			if (write_value(w, static_cast<const sp_val*>(e->value), depth + 1) < 0)
				return -1;
		}

		if (w->indent >= 0)
			write_newline(w, depth);

		sp_buf_addc(w->buf, '}');
		return 0;
	case SPV_PTR:
		if (w->flags & SP_JSON_DEFAULT_STR) {
			write_string(w, spv_repr(v));
			return 0;
		}

		return SP_RAISE_INT(&TypeError, "Object of type %s is not JSON serializable",
				    v->tag ? v->tag : "object");
	}

	return 0;
}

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

char *sp_json_dumps_ex(const sp_val *v, int flags, int indent)
{
	struct writer w = { sp_buf_new(), flags, indent };

	if (write_value(&w, v, 0) < 0)
		return NULL;

	return sp_buf_str(w.buf);
}

/**
 * @brief Writes a value as JSON on one line, in ASCII.
 *
 * @param v  Value to write.
 * @return The JSON text; NULL with a pending error on failure.
 * @exception TypeError when v holds an opaque object.
 */

char *sp_json_dumps(const sp_val *v)
{
	return sp_json_dumps_ex(v, 0, -1);
}

/**
 * @brief State of one sp_json_loads() call.
 */

struct reader {
	const char *text;
	const char *p;
	int depth;
	const char *dup_key;
	bool lax;
};

/**
 * @brief Records a decoding error with its position in the document.
 *
 * @param r     Reader.
 * @param what  Beginning of the message.
 * @param at    Where in the text the error is.
 * @return Always NULL.
 * @exception JSONDecodeError "what: line L column C (char N)".
 */

static void *json_error(struct reader *r, const char *what, const char *at)
{
	size_t line = 1, col = 1, chars = 0;
	const char *p = r->text;

	while (p < at && *p) {
		uint32_t cp = sp_utf8_next(&p);

		chars++;

		if (cp == '\n') {
			line++;
			col = 1;
		} else {
			col++;
		}
	}

	return sp_raise(&JSONDecodeError, "%s: line %zu column %zu (char %zu)", what, line, col, chars);
}

/**
 * @brief Advances past JSON whitespace.
 *
 * @param r  Reader.
 */

static void skip_ws(struct reader *r)
{
	while (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')
		r->p++;
}

/**
 * @brief Reads four hexadecimal digits.
 *
 * @param p    Text to read.
 * @param out  Receives the value.
 * @return 0; -1, without a pending error, when p does not begin with four such digits.
 */

static int hex4(const char *p, uint32_t *out)
{
	uint32_t value = 0;
	int i;

	for (i = 0; i < 4; i++) {
		if (!isxdigit((unsigned char)p[i]))
			return -1;

		value = value * 16 + (uint32_t)(isdigit((unsigned char)p[i]) ? p[i] - '0' :
						 tolower((unsigned char)p[i]) - 'a' + 10);
	}

	*out = value;

	return 0;
}

/**
 * @brief Reads a JSON string.
 *
 * @param r  Reader, on the opening quote.
 * @return The decoded string; NULL with a pending error on failure.
 * @exception JSONDecodeError when the string does not end, or holds a control
 *            character or an unknown escape.
 */

static char *read_string(struct reader *r)
{
	struct sp_buf *buf = sp_buf_new();
	const char *start = r->p;
	uint32_t cp, low;

	r->p++;

	for (;;) {
		unsigned char c = (unsigned char)*r->p;

		if (c == '\0')
			return static_cast<char*>(json_error(r, "Unterminated string starting at", start));

		if (c == '"') {
			r->p++;
			return sp_buf_str(buf);
		}

		if (c < 0x20 && !r->lax)
			return static_cast<char*>(json_error(r, "Invalid control character at", r->p));

		if (c != '\\') {
			sp_buf_addc(buf, (char)c);
			r->p++;
			continue;
		}

		r->p++;

		switch (*r->p) {
		case '"':
			sp_buf_addc(buf, '"');
			break;
		case '\\':
			sp_buf_addc(buf, '\\');
			break;
		case '/':
			sp_buf_addc(buf, '/');
			break;
		case 'b':
			sp_buf_addc(buf, '\b');
			break;
		case 'f':
			sp_buf_addc(buf, '\f');
			break;
		case 'n':
			sp_buf_addc(buf, '\n');
			break;
		case 'r':
			sp_buf_addc(buf, '\r');
			break;
		case 't':
			sp_buf_addc(buf, '\t');
			break;
		case 'u':
			if (hex4(r->p + 1, &cp) < 0)
				return static_cast<char*>(json_error(r, "Invalid \\uXXXX escape", r->p - 1));

			r->p += 4;

			if (cp >= 0xD800 && cp <= 0xDBFF && r->p[1] == '\\' && r->p[2] == 'u' &&
			    hex4(r->p + 3, &low) == 0 && low >= 0xDC00 && low <= 0xDFFF) {
				cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
				r->p += 6;
			}

			/* NUL cannot live in a C string. */

			sp_buf_addcp(buf, cp ? cp : 0xFFFD);
			break;
		default:
			return static_cast<char*>(json_error(r, "Invalid \\escape", r->p - 1));
		}

		r->p++;
	}
}

/**
 * @brief Reads a JSON number.
 *
 * @param r  Reader, on the sign or the first digit.
 * @return An integer, or a float when the text has a fraction or an exponent or
 *         does not fit in 64 bits; NULL with a pending error on failure.
 * @exception JSONDecodeError when no digit follows the sign.
 */

static sp_val *read_number(struct reader *r)
{
	const char *start = r->p, *p = r->p;
	bool is_float = false;
	char *text;

	if (*p == '-')
		p++;

	if (*p == '0') {
		p++;
	} else if (isdigit((unsigned char)*p)) {
		while (isdigit((unsigned char)*p))
			p++;
	} else {
		return static_cast<sp_val*>(json_error(r, "Expecting value", start));
	}

	if (*p == '.' && isdigit((unsigned char)p[1])) {
		is_float = true;
		p++;

		while (isdigit((unsigned char)*p))
			p++;
	}

	if ((*p == 'e' || *p == 'E') &&
	    (isdigit((unsigned char)p[1]) || ((p[1] == '+' || p[1] == '-') && isdigit((unsigned char)p[2])))) {
		is_float = true;
		p += 2;

		while (isdigit((unsigned char)*p))
			p++;
	}

	text = sp_strndup(start, (size_t)(p - start));
	r->p = p;

	if (!is_float) {
		long long value;

		errno = 0;
		value = strtoll(text, NULL, 10);

		/* An integer that does not fit in 64 bits is kept as a float. */

		if (!errno)
			return spv_int(value);
	}

	return spv_float(strtod(text, NULL));
}

static sp_val *read_value(struct reader *r);

/**
 * @brief Reads a JSON array.
 *
 * @param r  Reader, on the opening bracket.
 * @return The list; NULL with a pending error on failure.
 * @exception JSONDecodeError when an item or a delimiter is missing.
 */

static sp_val *read_array(struct reader *r)
{
	sp_val *list = spv_list();

	r->p++;
	skip_ws(r);

	if (*r->p == ']') {
		r->p++;
		return list;
	}

	for (;;) {
		sp_val *item = read_value(r);

		if (sp_err())
			return NULL;

		spv_append(list, item);
		skip_ws(r);

		if (*r->p == ']') {
			r->p++;
			return list;
		}

		if (*r->p != ',')
			return static_cast<sp_val*>(json_error(r, "Expecting ',' delimiter", r->p));

		r->p++;
		skip_ws(r);
	}
}

/**
 * @brief Reads a JSON object.
 *
 * @param r  Reader, on the opening brace.
 * @return The dict; NULL with a pending error on failure.
 * @exception JSONDecodeError when a key, a value or a delimiter is missing.
 */

static sp_val *read_object(struct reader *r)
{
	sp_val *d = spv_dict();

	r->p++;
	skip_ws(r);

	if (*r->p == '}') {
		r->p++;
		return d;
	}

	for (;;) {
		sp_val *value;
		char *key;

		if (*r->p != '"')
			return static_cast<sp_val*>(json_error(r, "Expecting property name enclosed in double quotes", r->p));

		key = read_string(r);

		if (!key)
			return NULL;

		skip_ws(r);

		if (*r->p != ':')
			return static_cast<sp_val*>(json_error(r, "Expecting ':' delimiter", r->p));

		r->p++;
		value = read_value(r);

		if (sp_err())
			return NULL;

		if (!r->dup_key && spv_has(d, key))
			r->dup_key = key;

		spv_set(d, key, value);
		skip_ws(r);

		if (*r->p == '}') {
			r->p++;
			return d;
		}

		if (*r->p != ',')
			return static_cast<sp_val*>(json_error(r, "Expecting ',' delimiter", r->p));

		r->p++;
		skip_ws(r);
	}
}

/**
 * @brief Consumes a word when the text continues with it.
 *
 * @param r     Reader.
 * @param word  Expected text.
 * @return true when the word was there and the reader is now past it.
 */

static bool take_word(struct reader *r, const char *word)
{
	size_t len = strlen(word);

	if (strncmp(r->p, word, len) != 0)
		return false;

	r->p += len;

	return true;
}

/**
 * @brief Reads any JSON value, after the whitespace before it.
 *
 * @param r  Reader.
 * @return The value; NULL for a JSON null and on failure, to tell apart with sp_err().
 * @exception JSONDecodeError when the text is not a JSON value.
 * @exception RecursionError when lists and dicts are nested too deep.
 */

static sp_val *read_value(struct reader *r)
{
	sp_val *out;
	char *s;

	skip_ws(r);

	switch (*r->p) {
	case '{':
	case '[':
		if (++r->depth > 990)
			return static_cast<sp_val*>(sp_raise(&RecursionError, "maximum recursion depth exceeded while decoding a JSON object"));

		out = *r->p == '{' ? read_object(r) : read_array(r);
		r->depth--;

		return out;
	case '"':
		s = read_string(r);

		return s ? spv_str(s) : NULL;
	case 't':
		if (take_word(r, "true"))
			return spv_bool(true);

		break;
	case 'f':
		if (take_word(r, "false"))
			return spv_bool(false);

		break;
	case 'n':
		if (take_word(r, "null"))
			return NULL;

		break;
	case 'N':
		if (take_word(r, "NaN"))
			return spv_float(NAN);

		break;
	case 'I':
		if (take_word(r, "Infinity"))
			return spv_float(INFINITY);

		break;
	case '-':
		if (take_word(r, "-Infinity"))
			return spv_float(-INFINITY);

		return read_number(r);
	default:
		if (isdigit((unsigned char)*r->p))
			return read_number(r);

		break;
	}

	return static_cast<sp_val*>(json_error(r, "Expecting value", r->p));
}

/**
 * @brief Reads a whole document with a prepared reader.
 *
 * @param r  Reader positioned at the start of the document.
 * @return The value; NULL with a pending error on failure.
 */

static sp_val *read_document(struct reader *r)
{
	sp_val *value;

	/* A UTF-8 signature is not skipped: it fails as any other unexpected character. */

	value = read_value(r);

	if (sp_err())
		return NULL;

	skip_ws(r);

	if (*r->p)
		return static_cast<sp_val*>(json_error(r, "Extra data", r->p));

	return value;
}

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

sp_val *sp_json_loads(const char *text)
{
	struct reader r = { text ? text : "", text ? text : "", 0, NULL, false };

	return read_document(&r);
}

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

sp_val *sp_json_loads_dup(const char *text, const char **dup_key)
{
	struct reader r = { text ? text : "", text ? text : "", 0, NULL, false };
	sp_val *value = read_document(&r);

	if (dup_key)
		*dup_key = sp_err() ? NULL : r.dup_key;

	return value;
}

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

sp_val *sp_json_loads_lax(const char *text)
{
	struct reader r = { text ? text : "", text ? text : "", 0, NULL, true };

	return read_document(&r);
}
