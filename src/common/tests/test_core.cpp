/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the support library. The expected strings are the reference
 * output, which the library must reproduce byte for byte.
 */

#include <math.h>

#include <common/sp_test.h>

/**
 * @brief Builds the nested value the JSON checks serialise.
 *
 * @return A dict with one list and one dict of floats.
 */

static sp_val *sample(void)
{
	sp_val *floats = spv_dict_of("x", spv_float(1e-07), "y", spv_float(1e16), "z", spv_float(0.1),
				     "w", spv_float(123456789.125), "k", spv_float(-0.0),
				     "big", spv_float(1.7976931348623157e308), NULL);
	sp_val *items = spv_list_of(5, spv_int(1), spv_float(2.5), spv_bool(true), NULL,
				    spv_str("\xC3\xA9\"\n\xE2\x80\xA8\xF0\x9D\x84\x9E"));

	return spv_dict_of("b", items, "a", floats, NULL);
}

/**
 * @brief sp_json_dumps_ex() in its four layouts, and sp_json_loads() round trips.
 */

static void test_json(void)
{
	sp_val *v = sample(), *back;
	const char *dup;

	SP_EXPECT_STR(sp_json_dumps(v),
		      "{\"b\": [1, 2.5, true, null, \"\\u00e9\\\"\\n\\u2028\\ud834\\udd1e\"], "
		      "\"a\": {\"x\": 1e-07, \"y\": 1e+16, \"z\": 0.1, \"w\": 123456789.125, "
		      "\"k\": -0.0, \"big\": 1.7976931348623157e+308}}");
	SP_EXPECT_STR(sp_json_dumps_ex(v, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1),
		      "{\"a\": {\"big\": 1.7976931348623157e+308, \"k\": -0.0, \"w\": 123456789.125, "
		      "\"x\": 1e-07, \"y\": 1e+16, \"z\": 0.1}, "
		      "\"b\": [1, 2.5, true, null, \"\xC3\xA9\\\"\\n\xE2\x80\xA8\xF0\x9D\x84\x9E\"]}");
	SP_EXPECT_STR(sp_json_dumps_ex(spv_dict_of("a", spv_dict(), "b", spv_list_of(2, spv_int(1), spv_list()), NULL),
				       SP_JSON_SORT_KEYS, 2),
		      "{\n  \"a\": {},\n  \"b\": [\n    1,\n    []\n  ]\n}");
	SP_EXPECT_STR(sp_json_dumps_ex(spv_get(v, "b"), SP_JSON_COMPACT, -1),
		      "[1,2.5,true,null,\"\\u00e9\\\"\\n\\u2028\\ud834\\udd1e\"]");

	back = sp_json_loads(sp_json_dumps(v));
	SP_EXPECT(!sp_err());
	SP_EXPECT(spv_eq(v, back));

	back = sp_json_loads("{\"a\": \"\\ud834\\udd1e\\u00e9\", \"n\": 12345678901234567890, \"f\": 1E3, \"g\": -0}");
	SP_EXPECT_STR(spv_get_str(back, "a"), "\xF0\x9D\x84\x9E\xC3\xA9");
	SP_EXPECT(spv_is_float(spv_get(back, "n")));
	SP_EXPECT(spv_is_float(spv_get(back, "f")));
	SP_EXPECT(spv_is_int(spv_get(back, "g")));

	sp_json_loads("{\"a\": [1, 2,]}");
	SP_EXPECT(sp_err_is(&JSONDecodeError) && sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "Expecting value: line 1 column 13 (char 12)");
	sp_err_clear();

	sp_json_loads("{\"a\" 1}");
	SP_EXPECT_STR(sp_err_msg(), "Expecting ':' delimiter: line 1 column 6 (char 5)");
	sp_err_clear();

	SP_EXPECT(sp_json_loads("null") == NULL && !sp_err());

	SP_EXPECT(!sp_json_dumps_ex(spv_float(INFINITY), SP_JSON_NO_NAN, -1));
	SP_EXPECT_STR(sp_err_msg(), "Out of range float values are not JSON compliant: inf");
	sp_err_clear();

	SP_EXPECT_STR(spv_as_str(sp_json_loads_lax("\"a\nb\"")), "a\nb");
	SP_EXPECT(!sp_json_loads("\"a\nb\"") && sp_err_is(&JSONDecodeError));
	sp_err_clear();

	SP_EXPECT_STR(sp_repr("a\xEF\xBB\xBF\xC2\xAD\xF0\x9F\x98\x80\xF3\xA0\x80\x81"),
		      "'a\\ufeff\\xad\xF0\x9F\x98\x80\\U000e0001'");

	sp_json_loads_dup("{\"a\": 1, \"b\": {\"c\": 1, \"c\": 2}}", &dup);
	SP_EXPECT_STR(dup, "c");
	sp_json_loads_dup("{\"a\": 1}", &dup);
	SP_EXPECT(dup == NULL);
	SP_EXPECT_STR(sp_casefold("Stra\xC3\x9F" "E"), "strasse");
}

/**
 * @brief The string functions whose corner cases differ most from the C library.
 */

static void test_str(void)
{
	char *head, *tail;

	SP_EXPECT_STR(sp_repr("it's"), "\"it's\"");
	SP_EXPECT_STR(sp_repr("a\"b'c"), "'a\"b\\'c'");
	SP_EXPECT_STR(sp_repr("tab\t\x01\xC3\xA9"), "'tab\\t\\x01\xC3\xA9'");
	SP_EXPECT_STR(sp_join("|", sp_split("  a b  c ", NULL)), "a|b|c");
	SP_EXPECT_STR(sp_join("|", sp_split("a,b,,c", ",")), "a|b||c");
	SP_EXPECT_STR(sp_join("|", sp_rsplit_n("a b c d", NULL, 2)), "a b|c|d");
	SP_EXPECT_STR(sp_join("|", sp_rsplit_n("a,b,c", ",", 1)), "a,b|c");
	SP_EXPECT_STR(sp_join("|", sp_split_n("a b c d", NULL, 2)), "a|b|c d");
	SP_EXPECT_STR(sp_join("|", sp_splitlines("x\ny\r\nz\n", false)), "x|y|z");
	SP_EXPECT_STR(sp_join("|", sp_splitlines("x\ny\r\nz\n", true)), "x\n|y\r\n|z\n");
	SP_EXPECT_STR(sp_center("abc", 8, '*'), "**abc***");
	SP_EXPECT_STR(sp_center("ab", 5, '*'), "**ab*");
	SP_EXPECT_STR(sp_center("abc", 6, '*'), "*abc**");
	SP_EXPECT_STR(sp_zfill("-42", 6), "-00042");
	SP_EXPECT_STR(sp_thousands(1234567), "1,234,567");
	SP_EXPECT_STR(sp_title("h\xC3\xA9llo w\xC3\xB6rld"), "H\xC3\xA9llo W\xC3\xB6rld");
	SP_EXPECT_STR(sp_lower("\xC3\x80" "B"), "\xC3\xA0" "b");
	SP_EXPECT_STR(sp_replace_n("aXbXc", "X", "--", 1), "a--bXc");
	SP_EXPECT_STR(sp_replace("abc", "", "-"), "-a-b-c-");
	SP_EXPECT_STR(sp_strip(" \t\xC2\xA0 x y \n"), "x y");
	SP_EXPECT_STR(sp_strip_chars("xxhixx", "x"), "hi");
	SP_EXPECT_STR(sp_slice("hello", -3, SP_END), "llo");
	SP_EXPECT_STR(sp_slice("hello", 1, -1), "ell");
	SP_EXPECT_STR(sp_cpslice("h\xC3\xA9llo", 0, 2), "h\xC3\xA9");
	SP_EXPECT_STR(sp_cpslice("h\xC3\xA9llo", -2, SP_END), "lo");
	SP_EXPECT_INT(sp_cplen("h\xC3\xA9llo"), 5);
	SP_EXPECT_INT(sp_count("aaaa", "aa"), 2);
	SP_EXPECT_INT(sp_rfind("a.b.c", "."), 3);

	SP_EXPECT(sp_partition("k=v=w", "=", &head, &tail));
	SP_EXPECT_STR(head, "k");
	SP_EXPECT_STR(tail, "v=w");
	SP_EXPECT(!sp_rpartition("kv", "=", &head, &tail));
	SP_EXPECT_STR(head, "");
	SP_EXPECT_STR(tail, "kv");

	SP_EXPECT_INT(sp_to_int(" 1_000 "), 1000);
	sp_to_int("1.5");
	SP_EXPECT_STR(sp_err_msg(), "invalid literal for int() with base 10: '1.5'");
	sp_err_clear();
	SP_EXPECT(!sp_parse_float("0x10", NULL));
	SP_EXPECT(sp_utf8_valid("\xC3\xA9", 2) && !sp_utf8_valid("\xC3", 1));
	SP_EXPECT_STR(sp_utf8_replace("a\xFFz", 3), "a\xEF\xBF\xBDz");
}

/**
 * @brief Float formatting: shortest round trip, exponents below 1e-4 and from 1e16.
 */

static void test_float_repr(void)
{
	static const struct {
		double value;
		const char *want;
	} cases[] = {
		{ 0.1, "0.1" }, { 1.0, "1.0" }, { 1e22, "1e+22" }, { 1.5e-5, "1.5e-05" },
		{ 123456789012345680.0, "1.2345678901234568e+17" }, { 0.0001, "0.0001" },
		{ 0.00001, "1e-05" }, { 5e-324, "5e-324" }, { 100.0, "100.0" },
		{ 1e15, "1000000000000000.0" }, { 1e16, "1e+16" }, { 3.14159, "3.14159" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++)
		SP_EXPECT_STR(sp_float_repr(cases[i].value), cases[i].want);
}

/**
 * @brief Insertion order, replacement in place, deletion and set algebra.
 */

static void test_containers(void)
{
	struct sp_map *m = sp_map_new();
	struct sp_set *a = sp_set_of("x", "y", "z", NULL), *b = sp_set_of("y", "q", NULL);
	sp_val *d = spv_dict_of("a", spv_list_of(4, spv_int(1), spv_str("x"), NULL, spv_float(2.0)), NULL);
	const char *name;
	sp_val *value;
	char key[16];
	int i, count = 0;

	for (i = 0; i < 1000; i++) {
		snprintf(key, sizeof(key), "k%d", i);
		sp_map_set(m, key, m);
	}

	sp_map_set(m, "k3", NULL);
	SP_EXPECT_INT(sp_map_len(m), 1000);
	SP_EXPECT(sp_map_has(m, "k3") && !sp_map_get(m, "k3"));
	SP_EXPECT(sp_map_del(m, "k0") && !sp_map_has(m, "k0"));
	SP_EXPECT_STR(m->entries[0].key, "k1");
	SP_EXPECT(sp_map_get(m, "k999") == m);

	SP_EXPECT_STR(sp_join(",", sp_set_items(sp_set_intersection(a, b))), "y");
	SP_EXPECT_STR(sp_join(",", sp_set_sorted(sp_set_union(a, b))), "q,x,y,z");
	SP_EXPECT_STR(sp_join(",", sp_set_items(sp_set_difference(a, b))), "x,z");
	SP_EXPECT_STR(sp_join(",", sp_strv_sorted(sp_strv_of("b", "a", "C", NULL))), "C,a,b");
	SP_EXPECT_STR(sp_join(",", sp_strv_unique(sp_strv_of("b", "a", "b", NULL))), "b,a");

	SP_EXPECT_STR(spv_to_str(d), "{'a': [1, 'x', None, 2.0]}");

	SPV_LIST_FOREACH(spv_get(d, "a"), value)
		count += value != NULL;

	SPV_DICT_FOREACH(d, name, value)
		count += sp_streq(name, "a") && spv_is_list(value);

	SP_EXPECT_INT(count, 4);

	SP_EXPECT(spv_eq(spv_int(1), spv_float(1.0)) && spv_eq(spv_bool(true), spv_int(1)));
	SP_EXPECT(spv_eq(d, spv_deepcopy(d)) && !spv_truthy(spv_get(d, "missing")));
	SP_EXPECT_STR(spv_str_or(spv_get(d, "missing"), "dflt"), "dflt");
}

/**
 * @brief Pending errors: hierarchy, errno mapping, fetch and restore.
 */

static void test_errors(void)
{
	struct sp_err_state *saved;

	SP_EXPECT(!sp_err());
	sp_raise_errno(2, "/no/such");
	SP_EXPECT(sp_err_is(&FileNotFoundError) && sp_err_is(&OSError) && !sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "[Errno 2] No such file or directory: '/no/such'");
	SP_EXPECT_STR(sp_err_format(), "FileNotFoundError: [Errno 2] No such file or directory: '/no/such'");

	saved = sp_err_fetch();
	SP_EXPECT(!sp_err());
	sp_err_restore(saved);
	SP_EXPECT(sp_err_errno() == 2);
	sp_err_clear();

	sp_raise(&KeyError, "%s", sp_repr("k"));
	SP_EXPECT_STR(sp_err_repr(), "KeyError(\"'k'\")");
	sp_err_clear();
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_json);
	SP_RUN(test_str);
	SP_RUN(test_float_repr);
	SP_RUN(test_containers);
	SP_RUN(test_errors);

	return sp_test_report();
}
