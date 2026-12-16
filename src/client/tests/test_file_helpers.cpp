/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the pure helpers of the file tools. The expected values are the
 * reference output for the same inputs.
 */

#include <client/agent/hermes/file_helpers.h>

#include <common/sp_test.h>

/**
 * @brief Magic bytes, the binary refusal and the byte-level binary test.
 */

static void test_binary(void)
{
	SP_EXPECT_STR(file_helpers_identify_binary_bytes(
			      (const uint8_t *)"\211\120\116\107\015\012\032\012\170\170", 10),
		      "PNG image data");
	SP_EXPECT_STR(
		file_helpers_identify_binary_bytes(
			(const uint8_t *)"\000\000\000\030\146\164\171\160\155\160\064\062", 12),
		"ISO media container (MP4/MOV family)");
	SP_EXPECT_STR(file_helpers_identify_binary_bytes(
			      (const uint8_t *)"\000\000\000\030\170\170\170\170", 8),
		      "unknown binary");
	SP_EXPECT_STR(
		file_helpers_identify_binary_bytes((const uint8_t *)"\150\145\154\154\157", 5),
		"unknown binary");
	SP_EXPECT_STR(file_helpers_identify_binary_bytes((const uint8_t *)"\120\113\003\004", 4),
		      "ZIP archive (also docx/xlsx/jar/apk)");
	SP_EXPECT_STR(file_helpers_identify_binary_bytes((const uint8_t *)"", 0), "unknown binary");
	SP_EXPECT_STR(file_helpers_describe_binary_file((const uint8_t *)"\107\111\106\070\071\141",
							6, 4200),
		      "Binary file (GIF image data, 4.1 KB) \342\200\224 cannot display as text"
		      ".");
	SP_EXPECT_STR(file_helpers_describe_binary_file((const uint8_t *)"", 0, 3145828),
		      "Binary file (unknown binary, 3.0 MB) \342\200\224 cannot display as text"
		      ".");
	SP_EXPECT_STR(file_helpers_describe_binary_file((const uint8_t *)"\102\132\150\071", 4, 12),
		      "Binary file (bzip2 compressed data, 12 bytes) \342\200\224 cannot displa"
		      "y as text.");
	SP_EXPECT(!file_helpers_is_likely_binary_bytes(
		(const uint8_t *)"\160\154\141\151\156\040\164\145\170\164", 10));
	SP_EXPECT(file_helpers_is_likely_binary_bytes((const uint8_t *)"\141\000\142", 3));
	SP_EXPECT(!file_helpers_is_likely_binary_bytes((const uint8_t *)"\143\141\146\303", 4));
	SP_EXPECT(file_helpers_is_likely_binary_bytes(
		(const uint8_t *)"\377\376\141\142\143\144\145\146", 8));
	SP_EXPECT(!file_helpers_is_likely_binary_bytes((const uint8_t *)"\141\142\143\342\202", 5));
	SP_EXPECT(file_helpers_is_likely_binary_bytes(
		(const uint8_t *)"\351\164\351\040\154\141\164\151\156\061\040\164\145\170\164",
		15));
}

/**
 * @brief Line endings, byte order mark, read budget and echoed display text.
 */

static void test_text(void)
{
	int64_t kept;
	bool trunc, bom;

	SP_EXPECT_STR(file_helpers_detect_line_ending("a\r\nb\n"), "\r\n");
	SP_EXPECT_STR(file_helpers_detect_line_ending("a\nb"), "\n");
	SP_EXPECT_STR(file_helpers_detect_line_ending("single"), NULL);
	SP_EXPECT_STR(file_helpers_detect_line_ending(""), NULL);
	SP_EXPECT_STR(file_helpers_normalize_line_endings("a\r\nb\rc\n", "\r\n"),
		      "a\r\nb\r\nc\r\n");
	SP_EXPECT_STR(file_helpers_normalize_line_endings("a\r\nb\rc\n", "\n"), "a\nb\nc\n");
	SP_EXPECT_STR(file_helpers_normalize_line_endings("x\n", "bogus"), "x\n");
	SP_EXPECT_STR(file_helpers_strip_bom("\357\273\277x\357\273\277", &bom), "x\357\273\277");
	SP_EXPECT(bom);
	SP_EXPECT_STR(file_helpers_truncate_to_char_budget("1|a\n2|b\n3|\303\251\303\251\303\251",
							   8, &kept, &trunc),
		      "1|a\n2|b");
	SP_EXPECT_INT(kept, 2);
	SP_EXPECT(trunc);
	SP_EXPECT_STR(file_helpers_truncate_to_char_budget("1|a\n2|b", 100, &kept, &trunc),
		      "1|a\n2|b");
	SP_EXPECT_INT(kept, 2);
	SP_EXPECT(!trunc);
	SP_EXPECT_STR(file_helpers_truncate_to_char_budget(
			      "\303\251\303\251\303\251\303\251\303\251\nx", 3, &kept, &trunc),
		      "\303\251\303\251\303\251");
	SP_EXPECT_INT(kept, 1);
	SP_EXPECT(trunc);
	SP_EXPECT(file_helpers_is_internal_file_tool_content(" 1|import os\n 2|import sys\n 3|\n"));
	SP_EXPECT(!file_helpers_is_internal_file_tool_content("1|value\n"));
	SP_EXPECT(file_helpers_is_internal_file_tool_content(
		"Note: File unchanged since last read. The content from the earlier read_"
		"file result in this conversation is still current \342\200\224 refer to "
		"that instead of re-reading."));
	SP_EXPECT(!file_helpers_is_internal_file_tool_content(
		sp_cat(sp_repeat("x\n", 300), FILE_HELPERS_READ_DEDUP_STATUS_MESSAGE, NULL)));
	SP_EXPECT(!file_helpers_is_internal_file_tool_content("1|a\n5|b\n9|c\n"));
}

/**
 * @brief Superscript digits before a pipe are no line numbers.
 *
 * The original raised on them instead of answering.
 */

static void test_superscript_prefix(void)
{
	SP_EXPECT(!file_helpers_is_internal_file_tool_content("\302\262|a\n\302\263|b\n"));
	SP_EXPECT(file_helpers_is_internal_file_tool_content("7|a\n8|b\n"));
}

/**
 * @brief The syntax checks of JSON, YAML and TOML.
 */

static void test_lint(void)
{
	const char *err;
	bool ok;

	ok = file_helpers_linters_inproc(".yaml")("a: \"x", &err);
	SP_EXPECT(!ok);
	SP_EXPECT_STR(err,
		      "YAMLError: while scanning a quoted scalar\n  in \"<unicode string>\", li"
		      "ne 1, column 4:\n    a: \"x\n       ^\nfound unexpected end of stream\n "
		      " in \"<unicode string>\", line 1, column 6:\n    a: \"x\n         ^");
	ok = file_helpers_linters_inproc(".yaml")("a:\n  b: 1\n c: 2", &err);
	SP_EXPECT(!ok);
	SP_EXPECT_STR(err,
		      "YAMLError: while parsing a block mapping\n  in \"<unicode string>\", lin"
		      "e 1, column 1:\n    a:\n    ^\nexpected <block end>, but found '<block m"
		      "apping start>'\n  in \"<unicode string>\", line 3, column 2:\n     c: 2"
		      "\n     ^");
	ok = file_helpers_linters_inproc(".yaml")("---\na: 1\n---\nb: !Ref x\n", &err);
	SP_EXPECT(ok);
	SP_EXPECT_STR(err, "");
	ok = file_helpers_linters_inproc(".yml")("a: 1\007", &err);
	SP_EXPECT(!ok);
	SP_EXPECT_STR(err,
		      "YAMLError: unacceptable character #x0007: special characters are not all"
		      "owed\n  in \"<unicode string>\", position 4");
	ok = file_helpers_linters_inproc(".toml")("[a]\nb = 1\n[a]\n", &err);
	SP_EXPECT(!ok);
	SP_EXPECT_STR(err, "TOMLDecodeError: Cannot declare ('a',) twice (at line 3, column 3)");
	ok = file_helpers_linters_inproc(".toml")("x = 1979-02-30\n", &err);
	SP_EXPECT(!ok);
	SP_EXPECT_STR(err, "TOMLDecodeError: Invalid date or datetime (at line 1, column 5)");
	ok = file_helpers_linters_inproc(".toml")("a = {b = 1, b = 2}\n", &err);
	SP_EXPECT(!ok);
	SP_EXPECT_STR(err,
		      "TOMLDecodeError: Duplicate inline table key 'b' (at line 1, column 18)");
	ok = file_helpers_linters_inproc(".toml")("ok = [1, 2]\n", &err);
	SP_EXPECT(ok);
	SP_EXPECT_STR(err, "");
	ok = file_helpers_linters_inproc(".json")("{\"a\": [1, }", &err);
	SP_EXPECT(!ok);
	SP_EXPECT_STR(err, "JSONDecodeError: Expecting value (line 1, column 11)");
	SP_EXPECT(!file_helpers_linters_inproc(".md"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_binary);
	SP_RUN(test_text);
	SP_RUN(test_lint);
	SP_RUN(test_superscript_prefix);

	return sp_test_report();
}
