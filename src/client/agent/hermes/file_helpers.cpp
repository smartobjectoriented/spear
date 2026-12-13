/* SPDX-License-Identifier: MIT */
/*
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * Pure helpers of the file tools: line endings and byte order mark kept
 * across an edit, binary detection, syntax checks, the character budget of a
 * read and the refusal to write tool display text as content.
 *
 * The YAML check is a scanner and parser of the YAML 1.1 event stream that
 * only reports the first syntax error, with the messages and source marks of
 * the usual YAML library. The TOML check is a TOML 1.0 parser that keeps only
 * the shape of the document, enough to detect redefined keys and tables. The
 * check of script sources runs the language's own interpreter.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent) at
 * commit 0cbc6e37 (v0.21.0), behaviour unchanged, from its tools/file_operations
 * and tools/file_tools modules. Copyright (c) 2025 Nous Research. MIT License
 * -- see THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/file_helpers.h>

#include <ctype.h>
#include <setjmp.h>
#include <stdlib.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>

/**
 * @brief The dominant line ending of a text.
 *
 * Looks at the first 4096 characters only. Lets a write or a patch keep the
 * endings the file had on disk.
 *
 * @param sample  Text of the file, or its beginning.
 * @return "\r\n" when one is present, else "\n" when one is present, else
 *         NULL (empty or single-line text).
 */

const char *file_helpers_detect_line_ending(const char *sample)
{
	char *head;

	if (sp_empty(sample))
		return NULL;

	/* The first chunk is enough to tell, and cheap to scan. */

	head = sp_cpslice(sample, 0, 4096);
	if (sp_contains(head, "\r\n"))
		return "\r\n";

	if (sp_contains(head, "\n"))
		return "\n";

	return NULL;
}

/**
 * @brief Converts every line ending of a text to one form.
 *
 * CRLF and lone CR both collapse to LF first, so mixed endings come out
 * homogeneous and the conversion is idempotent.
 *
 * @param text    Text to convert.
 * @param target  "\n" or "\r\n".
 * @return The converted text; text itself for any other target.
 */

const char *file_helpers_normalize_line_endings(const char *text, const char *target)
{
	/*
	 * Collapse to LF first, then expand: replacing separately would turn
	 * a CRLF into two line feeds.
	 */

	char *lf_normalized = sp_replace(sp_replace(text, "\r\n", "\n"), "\r", "\n");

	if (sp_streq(target, "\n"))
		return lf_normalized;

	if (sp_streq(target, "\r\n"))
		return sp_replace(lf_normalized, "\n", "\r\n");

	return text;
}

/* U+FEFF, which some editors put at the start of UTF-8 text files. */

#define UTF8_BOM "\xef\xbb\xbf"

/**
 * @brief Removes a leading UTF-8 byte order mark (U+FEFF).
 *
 * Only one mark, and only at the very start: further on it is data.
 *
 * @param text     Decoded content of a file.
 * @param had_bom  Receives whether a mark was removed; may be NULL.
 * @return The text without its leading mark.
 */

const char *file_helpers_strip_bom(const char *text, bool *had_bom)
{
	if (!sp_empty(text) && sp_startswith(text, UTF8_BOM)) {
		if (had_bom)
			*had_bom = true;

		return text + strlen(UTF8_BOM);
	}

	if (had_bom)
		*had_bom = false;

	return text;
}

/** A magic prefix and the name of the content it announces. */

struct magic_signature {
	const char *prefix;
	size_t len;
	const char *name;
};

#define MAGIC(p, n) { p, sizeof(p) - 1, n }

/* First match wins; the longest prefixes sharing a first byte come first. */

static const struct magic_signature magic_signatures[] = {
	MAGIC("\x89PNG\r\n\x1a\n", "PNG image data"),
	MAGIC("\xff\xd8\xff", "JPEG image data"),
	MAGIC("GIF87a", "GIF image data"),
	MAGIC("GIF89a", "GIF image data"),
	MAGIC("RIFF", "RIFF container (WAV/AVI/WebP family)"),
	MAGIC("%PDF-", "PDF document"),
	MAGIC("PK\x03\x04", "ZIP archive (also docx/xlsx/jar/apk)"),
	MAGIC("PK\x05\x06", "ZIP archive (empty)"),
	MAGIC("\x1f\x8b", "gzip compressed data"),
	MAGIC("BZh", "bzip2 compressed data"),
	MAGIC("\xfd" "7zXZ\x00", "xz compressed data"),
	MAGIC("7z\xbc\xaf\x27\x1c", "7-Zip archive"),
	MAGIC("\x7f" "ELF", "ELF executable"),
	MAGIC("MZ", "Windows PE executable"),
	MAGIC("\xcf\xfa\xed\xfe", "Mach-O executable (64-bit)"),
	MAGIC("\xca\xfe\xba\xbe", "Mach-O universal binary / Java class"),
	MAGIC("SQLite format 3\x00", "SQLite database"),
	MAGIC("OggS", "Ogg container"),
	MAGIC("fLaC", "FLAC audio"),
	MAGIC("ID3", "MP3 audio (ID3 tag)"),
	MAGIC("\x00\x00\x00", "ISO media container (MP4/MOV family)"),
	MAGIC("BM", "BMP image data"),
	MAGIC("II*\x00", "TIFF image data (little-endian)"),
	MAGIC("MM\x00*", "TIFF image data (big-endian)"),
};

/**
 * @brief Names binary content from its magic bytes.
 *
 * The first signature that matches wins. The ISO media one also needs "ftyp"
 * at offset 4, three NUL bytes alone being too weak.
 *
 * @param sample      First bytes of the file; may be NULL.
 * @param sample_len  Number of bytes in sample.
 * @return A name such as "PNG image data", or "unknown binary".
 */

const char *file_helpers_identify_binary_bytes(const uint8_t *sample, size_t sample_len)
{
	size_t i;

	if (!sample || !sample_len)
		return "unknown binary";

	for (i = 0; i < SP_ARRAY_LEN(magic_signatures); i++) {
		const struct magic_signature *sig = &magic_signatures[i];

		if (sample_len < sig->len || memcmp(sample, sig->prefix, sig->len) != 0)
			continue;

		/* Three NUL bytes alone are too weak: the box type must follow. */

		if (sp_startswith(sig->name, "ISO media") &&
		    (sample_len < 8 || memcmp(sample + 4, "ftyp", 4) != 0))
			continue;

		return sig->name;
	}

	return "unknown binary";
}

/**
 * @brief The one-line refusal to display a binary file.
 *
 * Names the type and the size ("PNG image data, 4.1 KB"), which answers what
 * the file is in a single read.
 *
 * @param sample      First bytes of the file; NULL when there are none.
 * @param sample_len  Number of bytes in sample.
 * @param file_size   Size of the whole file, in bytes.
 * @return The message.
 */

char *file_helpers_describe_binary_file(const uint8_t *sample, size_t sample_len,
					int64_t file_size)
{
	const char *kind = file_helpers_identify_binary_bytes(sample, sample_len);
	char *size;

	if (file_size >= 1024 * 1024)
		size = sp_fmt("%.1f MB", (double)file_size / (1024 * 1024));
	else if (file_size >= 1024)
		size = sp_fmt("%.1f KB", (double)file_size / 1024);
	else
		size = sp_fmt("%lld bytes", (long long)file_size);

	return sp_fmt("Binary file (%s, %s) — cannot display as text.", kind, size);
}

/**
 * @brief Checks the syntax of a JSON document.
 *
 * @param content  Text of the file.
 * @param error    Receives "" or the decoder's message with its position.
 * @return true when the text parses.
 */

static bool lint_json_inproc(const char *content, const char **error)
{
	struct sp_match *m;

	sp_json_loads(content);
	if (!sp_err()) {
		*error = "";

		return true;
	}

	if (sp_err_is(&JSONDecodeError)) {
		m = sp_re_fullmatch_p("(.*): line (\\d+) column (\\d+) \\(char \\d+\\)", SP_RE_S,
				      sp_err_msg());
		if (m) {
			*error = sp_fmt("JSONDecodeError: %s (line %s, column %s)",
					sp_match_group(m, 1), sp_match_group(m, 2),
					sp_match_group(m, 3));
			sp_err_clear();

			return false;
		}
	}

	*error = sp_strdup(sp_err_format());
	sp_err_clear();

	return false;
}

/*
 * YAML syntax check.
 *
 * A port of the reference YAML library's reader, scanner and parser, keeping
 * their order of evaluation (tokens are scanned lazily, as the parser asks
 * for them) so that the first error reported is the same, with the same
 * message and marks. Only the syntax matters: no token value is built beyond
 * what the parser checks (directives and tag handles).
 */

/** A position in the document; offsets count code points. */

struct yaml_mark {
	int64_t index;
	int64_t line;
	int64_t column;
};

/** Kinds of tokens, in the order of yaml_token_ids. */

enum yaml_token_kind {
	YT_DIRECTIVE,
	YT_DOCUMENT_START,
	YT_DOCUMENT_END,
	YT_STREAM_START,
	YT_STREAM_END,
	YT_BLOCK_SEQUENCE_START,
	YT_BLOCK_MAPPING_START,
	YT_BLOCK_END,
	YT_FLOW_SEQUENCE_START,
	YT_FLOW_MAPPING_START,
	YT_FLOW_SEQUENCE_END,
	YT_FLOW_MAPPING_END,
	YT_KEY,
	YT_VALUE,
	YT_BLOCK_ENTRY,
	YT_FLOW_ENTRY,
	YT_ALIAS,
	YT_ANCHOR,
	YT_TAG,
	YT_SCALAR,
};

static const char *const yaml_token_ids[] = {
	"<directive>", "<document start>", "<document end>", "<stream start>",
	"<stream end>", "<block sequence start>", "<block mapping start>", "<block end>",
	"[", "{", "]", "}", "?", ":", "-", ",", "<alias>", "<anchor>", "<tag>", "<scalar>",
};

/** A token: its kind, its marks and the values the parser checks. */

struct yaml_token {
	enum yaml_token_kind kind;
	struct yaml_mark start;
	struct yaml_mark end;
	const char *name;    /**< Directive name. */
	bool version_one;    /**< YAML directive: its major version is 1. */
	const char *handle;  /**< TAG directive handle, or tag handle (NULL for none). */
};

/** A place where a simple key may start. */

struct yaml_simple_key {
	int64_t level;        /**< Flow level it belongs to. */
	int64_t token_number;
	bool required;
	int64_t index;
	int64_t line;
	struct yaml_mark mark;
	int64_t column;
};

/** Parser states. */

enum yaml_state {
	YS_NONE,
	YS_STREAM_START,
	YS_IMPLICIT_DOCUMENT_START,
	YS_DOCUMENT_START,
	YS_DOCUMENT_END,
	YS_DOCUMENT_CONTENT,
	YS_BLOCK_NODE,
	YS_BLOCK_SEQUENCE_FIRST_ENTRY,
	YS_BLOCK_SEQUENCE_ENTRY,
	YS_INDENTLESS_SEQUENCE_ENTRY,
	YS_BLOCK_MAPPING_FIRST_KEY,
	YS_BLOCK_MAPPING_KEY,
	YS_BLOCK_MAPPING_VALUE,
	YS_FLOW_SEQUENCE_FIRST_ENTRY,
	YS_FLOW_SEQUENCE_ENTRY,
	YS_FLOW_SEQUENCE_ENTRY_MAPPING_KEY,
	YS_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE,
	YS_FLOW_SEQUENCE_ENTRY_MAPPING_END,
	YS_FLOW_MAPPING_FIRST_KEY,
	YS_FLOW_MAPPING_KEY,
	YS_FLOW_MAPPING_VALUE,
	YS_FLOW_MAPPING_EMPTY_VALUE,
};

/** Room past the end of the buffer, read as NUL by look-ahead. */

#define YAML_PAD 8

/** The whole state of one YAML check. */

struct yaml_checker {
	uint32_t *buf;           /**< Code points, a NUL, then YAML_PAD more. */
	int64_t len;             /**< Code points of the document plus its NUL. */
	int64_t pointer;
	int64_t line;
	int64_t column;
	jmp_buf jmp;
	const char *error;       /**< Message of the first error. */
	bool done;
	int64_t flow_level;
	struct sp_vec *tokens;   /**< Queue of struct yaml_token *. */
	int64_t tokens_taken;
	int64_t indent;
	int64_t *indents;
	size_t n_indents;
	size_t cap_indents;
	bool allow_simple_key;
	struct sp_vec *simple_keys; /**< struct yaml_simple_key *, in insertion order. */
	enum yaml_state state;
	enum yaml_state *states;
	size_t n_states;
	size_t cap_states;
	struct yaml_mark *marks;
	size_t n_marks;
	size_t cap_marks;
	struct sp_set *tag_handles;
	bool have_version;
};

/* Character sets: flags for the non-printable members, then ASCII ones. */

#define YC_Z 1 /* NUL */
#define YC_B 2 /* line breaks: \r \n U+0085 U+2028 U+2029 */
#define YC_S 4 /* space */
#define YC_T 8 /* tab */

/**
 * @brief Whether a character belongs to a set.
 *
 * @param ch     Character.
 * @param flags  YC_* classes in the set.
 * @param ascii  Other ASCII members.
 * @return true for a member.
 */

static bool yin(uint32_t ch, unsigned flags, const char *ascii)
{
	if (ch == 0)
		return flags & YC_Z;

	if (ch == '\r' || ch == '\n' || ch == 0x85 || ch == 0x2028 || ch == 0x2029)
		return flags & YC_B;

	if (ch == ' ')
		return flags & YC_S;

	if (ch == '\t')
		return flags & YC_T;

	return ch < 0x80 && ascii && strchr(ascii, (int)ch);
}

/** NUL, blanks and breaks: what ends most tokens. */

#define YC_BLANKZ (YC_Z | YC_B | YC_S | YC_T)

/**
 * @brief Whether a character is an ASCII letter, digit, '-' or '_'.
 *
 * @param ch  Character.
 * @return true for a word character.
 */

static bool yword(uint32_t ch)
{
	return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
	       ch == '-' || ch == '_';
}

/**
 * @brief Whether a character is a hexadecimal digit.
 *
 * @param ch  Character.
 * @return true for 0-9, A-F and a-f.
 */

static bool yhex(uint32_t ch)
{
	return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f');
}

/**
 * @brief The character k places after the current one.
 *
 * @param y  Checker.
 * @param k  Offset.
 * @return The character, NUL past the end.
 */

static uint32_t ypeek(const struct yaml_checker *y, int64_t k)
{
	int64_t i = y->pointer + k;

	return i < y->len + YAML_PAD ? y->buf[i] : 0;
}

/**
 * @brief Whether the next characters are an ASCII string.
 *
 * @param y  Checker.
 * @param s  String.
 * @return true when they are.
 */

static bool yprefix_is(const struct yaml_checker *y, const char *s)
{
	int64_t k;

	for (k = 0; s[k]; k++) {
		if (ypeek(y, k) != (uint32_t)(unsigned char)s[k])
			return false;
	}

	return true;
}

/**
 * @brief The next characters as a string.
 *
 * @param y       Checker.
 * @param length  Number of characters.
 * @return The UTF-8 text.
 */

static char *yprefix(const struct yaml_checker *y, int64_t length)
{
	struct sp_buf *b = sp_buf_new();
	int64_t k;

	for (k = 0; k < length; k++)
		sp_buf_addcp(b, ypeek(y, k));

	return sp_buf_str(b);
}

/**
 * @brief The quoted form of one character, as error messages show it.
 *
 * @param ch  Character.
 * @return The literal.
 */

static char *yrepr(uint32_t ch)
{
	struct sp_buf *b = sp_buf_new();

	if (ch == 0)
		return (char*)"'\\x00'";

	sp_buf_addcp(b, ch);

	return sp_repr(sp_buf_str(b));
}

/**
 * @brief Moves past characters, keeping the line and the column.
 *
 * @param y       Checker.
 * @param length  Number of characters.
 */

static void yforward(struct yaml_checker *y, int64_t length)
{
	while (length--) {
		uint32_t ch = ypeek(y, 0);

		y->pointer++;
		if (ch == '\n' || ch == 0x85 || ch == 0x2028 || ch == 0x2029 ||
		    (ch == '\r' && ypeek(y, 0) != '\n')) {
			y->line++;
			y->column = 0;
		} else if (ch != 0xfeff) {
			y->column++;
		}
	}
}

/**
 * @brief The current position.
 *
 * @param y  Checker.
 * @return The mark.
 */

static struct yaml_mark ymark(const struct yaml_checker *y)
{
	struct yaml_mark m = { y->pointer, y->line, y->column };

	return m;
}

/**
 * @brief Whether a character ends a line for a snippet.
 *
 * @param ch  Character.
 * @return true for NUL and the line breaks.
 */

static bool ysnippet_stop(uint32_t ch)
{
	return yin(ch, YC_Z | YC_B, NULL);
}

/**
 * @brief Describes a mark: its line and column, then the line with a caret.
 *
 * Long lines are cut around the mark, with " ... " where they are cut.
 *
 * @param y  Checker.
 * @param m  Mark.
 * @return The text.
 */

static char *ymark_str(const struct yaml_checker *y, struct yaml_mark m)
{
	const int64_t indent = 4, max_length = 75;
	const char *head = "", *tail = "";
	int64_t start = m.index, end = m.index;
	struct sp_buf *b = sp_buf_new();
	int64_t i;

	while (start > 0 && !ysnippet_stop(y->buf[start - 1])) {
		start--;
		if (2 * (m.index - start) > max_length - 2) {
			head = " ... ";
			start += 5;
			break;
		}
	}

	while (end < y->len && !ysnippet_stop(y->buf[end])) {
		end++;
		if (2 * (end - m.index) > max_length - 2) {
			tail = " ... ";
			end -= 5;
			break;
		}
	}

	sp_buf_addf(b, "  in \"<unicode string>\", line %lld, column %lld:\n",
		    (long long)(m.line + 1), (long long)(m.column + 1));
	sp_buf_add(b, sp_repeat(" ", (size_t)indent));
	sp_buf_add(b, head);
	for (i = start; i < end; i++)
		sp_buf_addcp(b, y->buf[i]);
	sp_buf_add(b, tail);
	sp_buf_addc(b, '\n');
	sp_buf_add(b, sp_repeat(" ", (size_t)(indent + m.index - start + (int64_t)strlen(head))));
	sp_buf_addc(b, '^');

	return sp_buf_str(b);
}

/**
 * @brief Stops the check on a marked error.
 *
 * The context mark is left out when it is the problem mark.
 *
 * @param y        Checker.
 * @param context  What was being read; may be NULL.
 * @param cmark    Where that started; may be NULL.
 * @param problem  What went wrong.
 * @param pmark    Where; may be NULL.
 */

static __attribute__((noreturn)) void yfail(struct yaml_checker *y, const char *context,
					    const struct yaml_mark *cmark, const char *problem,
					    const struct yaml_mark *pmark)
{
	struct sp_strv *lines = sp_strv_new();

	if (context)
		sp_strv_push(lines, context);

	if (cmark && (!problem || !pmark || cmark->line != pmark->line ||
		      cmark->column != pmark->column))
		sp_strv_push(lines, ymark_str(y, *cmark));

	if (problem)
		sp_strv_push(lines, problem);

	if (pmark)
		sp_strv_push(lines, ymark_str(y, *pmark));

	y->error = sp_cat("YAMLError: ", sp_join("\n", lines), NULL);
	longjmp(y->jmp, 1);
}

/**
 * @brief Stops the check on an error that is not a YAML one.
 *
 * @param y        Checker.
 * @param message  Full message, type name included.
 */

static __attribute__((noreturn)) void yfail_raw(struct yaml_checker *y, const char *message)
{
	y->error = message;
	longjmp(y->jmp, 1);
}

/**
 * @brief Stops the check on a scanner error at the current position.
 *
 * @param y        Checker.
 * @param context  What was being read; may be NULL.
 * @param cmark    Where that started; may be NULL.
 * @param problem  What went wrong.
 */

static __attribute__((noreturn)) void yfail_here(struct yaml_checker *y, const char *context,
						 const struct yaml_mark *cmark,
						 const char *problem)
{
	struct yaml_mark here = ymark(y);

	yfail(y, context, cmark, problem, &here);
}

/**
 * @brief A new token.
 *
 * @param kind   Kind.
 * @param start  Start mark.
 * @param end    End mark.
 * @return The token.
 */

static struct yaml_token *ytoken(enum yaml_token_kind kind, struct yaml_mark start,
				 struct yaml_mark end)
{
	struct yaml_token *t = SP_NEW(struct yaml_token);

	t->kind = kind;
	t->start = start;
	t->end = end;

	return t;
}

/**
 * @brief Appends a token of no extent at the current position.
 *
 * @param y     Checker.
 * @param kind  Kind.
 */

static void yadd_here(struct yaml_checker *y, enum yaml_token_kind kind)
{
	struct yaml_mark m = ymark(y);

	sp_vec_push(y->tokens, ytoken(kind, m, m));
}

/**
 * @brief Appends a one-character token and moves past it.
 *
 * @param y     Checker.
 * @param kind  Kind.
 */

static void yadd_forward(struct yaml_checker *y, enum yaml_token_kind kind)
{
	struct yaml_mark start = ymark(y);

	yforward(y, 1);
	sp_vec_push(y->tokens, ytoken(kind, start, ymark(y)));
}

/**
 * @brief The possible simple key of a flow level.
 *
 * @param y      Checker.
 * @param level  Flow level.
 * @param pos    Receives its index in the list; may be NULL.
 * @return The key, or NULL.
 */

static struct yaml_simple_key *ykey_at(const struct yaml_checker *y, int64_t level, size_t *pos)
{
	size_t i;

	for (i = 0; i < y->simple_keys->len; i++) {
		struct yaml_simple_key *key = static_cast<struct yaml_simple_key*>(y->simple_keys->items[i]);

		if (key->level == level) {
			if (pos)
				*pos = i;

			return key;
		}
	}

	return NULL;
}

/**
 * @brief The lowest token number of the possible simple keys.
 *
 * @param y      Checker.
 * @param found  Receives whether there is any key.
 * @return The number.
 */

static int64_t ynext_possible_simple_key(const struct yaml_checker *y, bool *found)
{
	int64_t min_token_number = 0;
	size_t i;

	*found = false;
	for (i = 0; i < y->simple_keys->len; i++) {
		const struct yaml_simple_key *key = static_cast<const struct yaml_simple_key*>(y->simple_keys->items[i]);

		if (!*found || key->token_number < min_token_number)
			min_token_number = key->token_number;
		*found = true;
	}

	return min_token_number;
}

/**
 * @brief Drops the possible simple keys that can no longer be keys.
 *
 * A simple key fits on one line and in 1024 characters; a required one
 * that went stale is an error.
 *
 * @param y  Checker.
 */

static void ystale_possible_simple_keys(struct yaml_checker *y)
{
	size_t i = 0;

	while (i < y->simple_keys->len) {
		struct yaml_simple_key *key = static_cast<struct yaml_simple_key*>(y->simple_keys->items[i]);

		if (key->line != y->line || y->pointer - key->index > 1024) {
			if (key->required)
				yfail_here(y, "while scanning a simple key", &key->mark,
					   "could not find expected ':'");
			sp_vec_pop(y->simple_keys, (int64_t)i);
			continue;
		}
		i++;
	}
}

/**
 * @brief Removes the possible simple key of the current flow level.
 *
 * @param y  Checker.
 */

static void yremove_possible_simple_key(struct yaml_checker *y)
{
	size_t pos;
	struct yaml_simple_key *key = ykey_at(y, y->flow_level, &pos);

	if (!key)
		return;

	if (key->required)
		yfail_here(y, "while scanning a simple key", &key->mark,
			   "could not find expected ':'");
	sp_vec_pop(y->simple_keys, (int64_t)pos);
}

/**
 * @brief Records that a simple key may start here.
 *
 * In block context, a key at the indentation column is required.
 *
 * @param y  Checker.
 */

static void ysave_possible_simple_key(struct yaml_checker *y)
{
	bool required = !y->flow_level && y->indent == y->column;
	struct yaml_simple_key *key;

	if (!y->allow_simple_key)
		return;

	yremove_possible_simple_key(y);
	key = SP_NEW(struct yaml_simple_key);
	key->level = y->flow_level;
	key->token_number = y->tokens_taken + (int64_t)y->tokens->len;
	key->required = required;
	key->index = y->pointer;
	key->line = y->line;
	key->column = y->column;
	key->mark = ymark(y);
	sp_vec_push(y->simple_keys, key);
}

/**
 * @brief Closes the block collections indented more than a column.
 *
 * @param y       Checker.
 * @param column  Column of the next token.
 */

static void yunwind_indent(struct yaml_checker *y, int64_t column)
{
	if (y->flow_level)
		return;

	while (y->indent > column) {
		y->indent = y->n_indents ? y->indents[--y->n_indents] : -1;
		yadd_here(y, YT_BLOCK_END);
	}
}

/**
 * @brief Opens a block collection when a column is deeper than the indentation.
 *
 * @param y       Checker.
 * @param column  Column of the collection.
 * @return true when the indentation increased.
 */

static bool yadd_indent(struct yaml_checker *y, int64_t column)
{
	if (y->indent >= column)
		return false;

	if (y->n_indents == y->cap_indents) {
		size_t cap = y->cap_indents ? y->cap_indents * 2 : 16;
		int64_t *items = SP_NEW_N(int64_t, cap);

		if (y->n_indents)
			memcpy(items, y->indents, y->n_indents * sizeof(*items));
		y->indents = items;
		y->cap_indents = cap;
	}
	y->indents[y->n_indents++] = y->indent;
	y->indent = column;

	return true;
}

/**
 * @brief Moves past one line break.
 *
 * @param y  Checker.
 * @return true when there was one.
 */

static bool yscan_line_break(struct yaml_checker *y)
{
	uint32_t ch = ypeek(y, 0);

	if (ch == '\r' || ch == '\n' || ch == 0x85) {
		yforward(y, ch == '\r' && ypeek(y, 1) == '\n' ? 2 : 1);

		return true;
	}

	if (ch == 0x2028 || ch == 0x2029) {
		yforward(y, 1);

		return true;
	}

	return false;
}

/**
 * @brief Skips spaces, comments and line breaks up to the next token.
 *
 * @param y  Checker.
 */

static void yscan_to_next_token(struct yaml_checker *y)
{
	bool found = false;

	if (y->pointer == 0 && ypeek(y, 0) == 0xfeff)
		yforward(y, 1);

	while (!found) {
		while (ypeek(y, 0) == ' ')
			yforward(y, 1);

		if (ypeek(y, 0) == '#') {
			while (!yin(ypeek(y, 0), YC_Z | YC_B, NULL))
				yforward(y, 1);
		}

		if (yscan_line_break(y)) {
			if (!y->flow_level)
				y->allow_simple_key = true;
		} else {
			found = true;
		}
	}
}

/**
 * @brief Reads the digits of a YAML directive version number.
 *
 * @param y           Checker.
 * @param start_mark  Start of the directive.
 * @return Whether the number is 1.
 */

static bool yscan_yaml_directive_number(struct yaml_checker *y, const struct yaml_mark *start_mark)
{
	uint32_t ch = ypeek(y, 0);
	int64_t length = 0;
	char *digits;

	if (!(ch >= '0' && ch <= '9'))
		yfail_here(y, "while scanning a directive", start_mark,
			   sp_fmt("expected a digit, but found %s", yrepr(ch)));

	while (ypeek(y, length) >= '0' && ypeek(y, length) <= '9')
		length++;

	digits = sp_lstrip_chars(yprefix(y, length), "0");
	yforward(y, length);

	return sp_streq(digits, "1");
}

/**
 * @brief Reads the value of a YAML directive: major.minor.
 *
 * @param y           Checker.
 * @param start_mark  Start of the directive.
 * @return Whether the major version is 1.
 */

static bool yscan_yaml_directive_value(struct yaml_checker *y, const struct yaml_mark *start_mark)
{
	bool major_one;

	while (ypeek(y, 0) == ' ')
		yforward(y, 1);

	major_one = yscan_yaml_directive_number(y, start_mark);
	if (ypeek(y, 0) != '.')
		yfail_here(y, "while scanning a directive", start_mark,
			   sp_fmt("expected a digit or '.', but found %s", yrepr(ypeek(y, 0))));

	yforward(y, 1);
	yscan_yaml_directive_number(y, start_mark);
	if (!yin(ypeek(y, 0), YC_Z | YC_S | YC_B, NULL))
		yfail_here(y, "while scanning a directive", start_mark,
			   sp_fmt("expected a digit or ' ', but found %s", yrepr(ypeek(y, 0))));

	return major_one;
}

static const char *yscan_tag_handle(struct yaml_checker *y, const char *name,
				    const struct yaml_mark *start_mark);
static void yscan_tag_uri(struct yaml_checker *y, const char *name,
			  const struct yaml_mark *start_mark);

/**
 * @brief Reads a directive and the rest of its line.
 *
 * @param y  Checker.
 * @return The directive token.
 */

static struct yaml_token *yscan_directive(struct yaml_checker *y)
{
	struct yaml_mark start_mark = ymark(y), end_mark;
	struct yaml_token *t;
	const char *name;
	const char *handle = NULL;
	bool version_one = false;
	int64_t length = 0;
	uint32_t ch;

	yforward(y, 1);

	ch = ypeek(y, length);
	while (yword(ch)) {
		length++;
		ch = ypeek(y, length);
	}

	if (!length)
		yfail_here(y, "while scanning a directive", &start_mark,
			   sp_fmt("expected alphabetic or numeric character, but found %s",
				  yrepr(ch)));

	name = yprefix(y, length);
	yforward(y, length);
	ch = ypeek(y, 0);
	if (!yin(ch, YC_Z | YC_S | YC_B, NULL))
		yfail_here(y, "while scanning a directive", &start_mark,
			   sp_fmt("expected alphabetic or numeric character, but found %s",
				  yrepr(ch)));

	if (sp_streq(name, "YAML")) {
		version_one = yscan_yaml_directive_value(y, &start_mark);
		end_mark = ymark(y);
	} else if (sp_streq(name, "TAG")) {
		while (ypeek(y, 0) == ' ')
			yforward(y, 1);

		handle = yscan_tag_handle(y, "directive", &start_mark);
		if (ypeek(y, 0) != ' ')
			yfail_here(y, "while scanning a directive", &start_mark,
				   sp_fmt("expected ' ', but found %s", yrepr(ypeek(y, 0))));

		while (ypeek(y, 0) == ' ')
			yforward(y, 1);

		yscan_tag_uri(y, "directive", &start_mark);
		if (!yin(ypeek(y, 0), YC_Z | YC_S | YC_B, NULL))
			yfail_here(y, "while scanning a directive", &start_mark,
				   sp_fmt("expected ' ', but found %s", yrepr(ypeek(y, 0))));

		end_mark = ymark(y);
	} else {
		end_mark = ymark(y);
		while (!yin(ypeek(y, 0), YC_Z | YC_B, NULL))
			yforward(y, 1);
	}

	while (ypeek(y, 0) == ' ')
		yforward(y, 1);

	if (ypeek(y, 0) == '#') {
		while (!yin(ypeek(y, 0), YC_Z | YC_B, NULL))
			yforward(y, 1);
	}

	ch = ypeek(y, 0);
	if (!yin(ch, YC_Z | YC_B, NULL))
		yfail_here(y, "while scanning a directive", &start_mark,
			   sp_fmt("expected a comment or a line break, but found %s", yrepr(ch)));

	yscan_line_break(y);

	t = ytoken(YT_DIRECTIVE, start_mark, end_mark);
	t->name = name;
	t->version_one = version_one;
	t->handle = handle;

	return t;
}

/**
 * @brief Reads an anchor or an alias.
 *
 * @param y     Checker.
 * @param kind  YT_ANCHOR or YT_ALIAS.
 * @return The token.
 */

static struct yaml_token *yscan_anchor(struct yaml_checker *y, enum yaml_token_kind kind)
{
	struct yaml_mark start_mark = ymark(y);
	const char *context = ypeek(y, 0) == '*' ? "while scanning an alias"
						 : "while scanning an anchor";
	int64_t length = 0;
	uint32_t ch;

	yforward(y, 1);
	ch = ypeek(y, length);
	while (yword(ch)) {
		length++;
		ch = ypeek(y, length);
	}

	if (!length)
		yfail_here(y, context, &start_mark,
			   sp_fmt("expected alphabetic or numeric character, but found %s",
				  yrepr(ch)));

	yforward(y, length);
	ch = ypeek(y, 0);
	if (!yin(ch, YC_BLANKZ, "?:,]}%@`"))
		yfail_here(y, context, &start_mark,
			   sp_fmt("expected alphabetic or numeric character, but found %s",
				  yrepr(ch)));

	return ytoken(kind, start_mark, ymark(y));
}

/**
 * @brief Reads a tag: verbatim, a lone "!", or a handle and a suffix.
 *
 * @param y  Checker.
 * @return The token, with its handle (NULL for none).
 */

static struct yaml_token *yscan_tag(struct yaml_checker *y)
{
	struct yaml_mark start_mark = ymark(y);
	const char *handle;
	struct yaml_token *t;
	uint32_t ch = ypeek(y, 1);

	if (ch == '<') {
		handle = NULL;
		yforward(y, 2);
		yscan_tag_uri(y, "tag", &start_mark);
		if (ypeek(y, 0) != '>')
			yfail_here(y, "while parsing a tag", &start_mark,
				   sp_fmt("expected '>', but found %s", yrepr(ypeek(y, 0))));
		yforward(y, 1);
	} else if (yin(ch, YC_BLANKZ, NULL)) {
		handle = NULL;
		yforward(y, 1);
	} else {
		int64_t length = 1;
		bool use_handle = false;

		while (!yin(ch, YC_Z | YC_S | YC_B, NULL)) {
			if (ch == '!') {
				use_handle = true;
				break;
			}
			length++;
			ch = ypeek(y, length);
		}

		if (use_handle) {
			handle = yscan_tag_handle(y, "tag", &start_mark);
		} else {
			handle = "!";
			yforward(y, 1);
		}

		yscan_tag_uri(y, "tag", &start_mark);
	}

	ch = ypeek(y, 0);
	if (!yin(ch, YC_Z | YC_S | YC_B, NULL))
		yfail_here(y, "while scanning a tag", &start_mark,
			   sp_fmt("expected ' ', but found %s", yrepr(ch)));

	t = ytoken(YT_TAG, start_mark, ymark(y));
	t->handle = handle;

	return t;
}

/**
 * @brief Reads the chomping and indentation indicators of a block scalar.
 *
 * @param y           Checker.
 * @param start_mark  Start of the scalar.
 * @return The indentation increment, 0 when there is none.
 */

static int64_t yscan_block_scalar_indicators(struct yaml_checker *y,
					     const struct yaml_mark *start_mark)
{
	int64_t increment = 0;
	uint32_t ch = ypeek(y, 0);

	if (ch == '+' || ch == '-') {
		yforward(y, 1);
		ch = ypeek(y, 0);
		if (ch >= '0' && ch <= '9') {
			increment = ch - '0';
			if (!increment)
				yfail_here(y, "while scanning a block scalar", start_mark,
					   "expected indentation indicator in the range 1-9, "
					   "but found 0");
			yforward(y, 1);
		}
	} else if (ch >= '0' && ch <= '9') {
		increment = ch - '0';
		if (!increment)
			yfail_here(y, "while scanning a block scalar", start_mark,
				   "expected indentation indicator in the range 1-9, but found 0");
		yforward(y, 1);
		ch = ypeek(y, 0);
		if (ch == '+' || ch == '-')
			yforward(y, 1);
	}

	ch = ypeek(y, 0);
	if (!yin(ch, YC_Z | YC_S | YC_B, NULL))
		yfail_here(y, "while scanning a block scalar", start_mark,
			   sp_fmt("expected chomping or indentation indicators, but found %s",
				  yrepr(ch)));

	return increment;
}

/**
 * @brief Moves over the leading spaces and breaks of a block scalar body.
 *
 * @param y       Checker.
 * @param indent  Indentation of the body.
 */

static void yscan_block_scalar_breaks(struct yaml_checker *y, int64_t indent)
{
	while (y->column < indent && ypeek(y, 0) == ' ')
		yforward(y, 1);

	while (yin(ypeek(y, 0), YC_B, NULL)) {
		yscan_line_break(y);
		while (y->column < indent && ypeek(y, 0) == ' ')
			yforward(y, 1);
	}
}

/**
 * @brief Reads a literal or folded block scalar.
 *
 * @param y  Checker.
 * @return The scalar token.
 */

static struct yaml_token *yscan_block_scalar(struct yaml_checker *y)
{
	struct yaml_mark start_mark = ymark(y);
	int64_t increment, min_indent, indent;
	uint32_t ch;

	yforward(y, 1);
	increment = yscan_block_scalar_indicators(y, &start_mark);

	while (ypeek(y, 0) == ' ')
		yforward(y, 1);

	if (ypeek(y, 0) == '#') {
		while (!yin(ypeek(y, 0), YC_Z | YC_B, NULL))
			yforward(y, 1);
	}

	ch = ypeek(y, 0);
	if (!yin(ch, YC_Z | YC_B, NULL))
		yfail_here(y, "while scanning a block scalar", &start_mark,
			   sp_fmt("expected a comment or a line break, but found %s", yrepr(ch)));

	yscan_line_break(y);

	min_indent = y->indent + 1;
	if (min_indent < 1)
		min_indent = 1;

	if (!increment) {
		int64_t max_indent = 0;

		while (yin(ypeek(y, 0), YC_S | YC_B, NULL)) {
			if (ypeek(y, 0) != ' ') {
				yscan_line_break(y);
			} else {
				yforward(y, 1);
				if (y->column > max_indent)
					max_indent = y->column;
			}
		}
		indent = min_indent > max_indent ? min_indent : max_indent;
	} else {
		indent = min_indent + increment - 1;
		yscan_block_scalar_breaks(y, indent);
	}

	while (y->column == indent && ypeek(y, 0) != 0) {
		while (!yin(ypeek(y, 0), YC_Z | YC_B, NULL))
			yforward(y, 1);

		yscan_line_break(y);
		yscan_block_scalar_breaks(y, indent);
		if (!(y->column == indent && ypeek(y, 0) != 0))
			break;
	}

	return ytoken(YT_SCALAR, start_mark, ymark(y));
}

/**
 * @brief Moves over the line breaks inside a quoted scalar.
 *
 * @param y           Checker.
 * @param start_mark  Start of the scalar.
 */

static void yscan_flow_scalar_breaks(struct yaml_checker *y, const struct yaml_mark *start_mark)
{
	for (;;) {
		if ((yprefix_is(y, "---") || yprefix_is(y, "...")) &&
		    yin(ypeek(y, 3), YC_BLANKZ, NULL))
			yfail_here(y, "while scanning a quoted scalar", start_mark,
				   "found unexpected document separator");

		while (ypeek(y, 0) == ' ' || ypeek(y, 0) == '\t')
			yforward(y, 1);

		if (!yin(ypeek(y, 0), YC_B, NULL))
			return;

		yscan_line_break(y);
	}
}

/**
 * @brief Moves over a run of a quoted scalar without blanks, escapes included.
 *
 * @param y           Checker.
 * @param dbl         Double-quoted scalar.
 * @param start_mark  Start of the scalar.
 */

static void yscan_flow_scalar_non_spaces(struct yaml_checker *y, bool dbl,
					 const struct yaml_mark *start_mark)
{
	static const char escape_replacements[] = "0abt\tnvfre \"\\/N_LP";

	for (;;) {
		uint32_t ch;

		while (!yin(ypeek(y, 0), YC_BLANKZ, "'\"\\"))
			yforward(y, 1);

		ch = ypeek(y, 0);
		if (!dbl && ch == '\'' && ypeek(y, 1) == '\'') {
			yforward(y, 2);
		} else if ((dbl && ch == '\'') || (!dbl && (ch == '"' || ch == '\\'))) {
			yforward(y, 1);
		} else if (dbl && ch == '\\') {
			yforward(y, 1);
			ch = ypeek(y, 0);
			if (ch && ch < 0x80 && strchr(escape_replacements, (int)ch)) {
				yforward(y, 1);
			} else if (ch == 'x' || ch == 'u' || ch == 'U') {
				int64_t length = ch == 'x' ? 2 : ch == 'u' ? 4 : 8;
				uint64_t code;
				int64_t k;

				yforward(y, 1);
				for (k = 0; k < length; k++) {
					if (!yhex(ypeek(y, k)))
						yfail_here(y, "while scanning a double-quoted scalar",
							   start_mark,
							   sp_fmt("expected escape sequence of %lld "
								  "hexadecimal numbers, but found %s",
								  (long long)length,
								  yrepr(ypeek(y, k))));
				}

				code = strtoull(yprefix(y, length), NULL, 16);
				if (code > 0x10ffff)
					yfail_raw(y, "ValueError: chr() arg not in range(0x110000)");
				yforward(y, length);
			} else if (yin(ch, YC_B, NULL)) {
				yscan_line_break(y);
				yscan_flow_scalar_breaks(y, start_mark);
			} else {
				yfail_here(y, "while scanning a double-quoted scalar", start_mark,
					   sp_fmt("found unknown escape character %s", yrepr(ch)));
			}
		} else {
			return;
		}
	}
}

/**
 * @brief Moves over the blanks and breaks inside a quoted scalar.
 *
 * @param y           Checker.
 * @param start_mark  Start of the scalar.
 */

static void yscan_flow_scalar_spaces(struct yaml_checker *y, const struct yaml_mark *start_mark)
{
	uint32_t ch;

	while (ypeek(y, 0) == ' ' || ypeek(y, 0) == '\t')
		yforward(y, 1);

	ch = ypeek(y, 0);
	if (ch == 0)
		yfail_here(y, "while scanning a quoted scalar", start_mark,
			   "found unexpected end of stream");

	if (yin(ch, YC_B, NULL)) {
		yscan_line_break(y);
		yscan_flow_scalar_breaks(y, start_mark);
	}
}

/**
 * @brief Reads a single- or double-quoted scalar.
 *
 * @param y    Checker.
 * @param dbl  Double-quoted.
 * @return The scalar token.
 */

static struct yaml_token *yscan_flow_scalar(struct yaml_checker *y, bool dbl)
{
	struct yaml_mark start_mark = ymark(y);
	uint32_t quote = ypeek(y, 0);

	yforward(y, 1);
	yscan_flow_scalar_non_spaces(y, dbl, &start_mark);
	while (ypeek(y, 0) != quote) {
		yscan_flow_scalar_spaces(y, &start_mark);
		yscan_flow_scalar_non_spaces(y, dbl, &start_mark);
	}
	yforward(y, 1);

	return ytoken(YT_SCALAR, start_mark, ymark(y));
}

/**
 * @brief Moves over the blanks after a run of a plain scalar.
 *
 * @param y  Checker.
 * @return -1 when a document separator follows a line break, 0 when there was
 *         nothing to move over, 1 otherwise.
 */

static int yscan_plain_spaces(struct yaml_checker *y)
{
	int64_t length = 0;
	uint32_t ch;

	while (ypeek(y, length) == ' ')
		length++;
	yforward(y, length);

	ch = ypeek(y, 0);
	if (yin(ch, YC_B, NULL)) {
		yscan_line_break(y);
		y->allow_simple_key = true;
		if ((yprefix_is(y, "---") || yprefix_is(y, "...")) &&
		    yin(ypeek(y, 3), YC_BLANKZ, NULL))
			return -1;

		while (yin(ypeek(y, 0), YC_S | YC_B, NULL)) {
			if (ypeek(y, 0) == ' ') {
				yforward(y, 1);
			} else {
				yscan_line_break(y);
				if ((yprefix_is(y, "---") || yprefix_is(y, "...")) &&
				    yin(ypeek(y, 3), YC_BLANKZ, NULL))
					return -1;
			}
		}

		return 1;
	}

	return length ? 1 : 0;
}

/**
 * @brief Reads a plain scalar, possibly over several lines.
 *
 * @param y  Checker.
 * @return The scalar token.
 */

static struct yaml_token *yscan_plain(struct yaml_checker *y)
{
	struct yaml_mark start_mark = ymark(y), end_mark = start_mark;
	int64_t indent = y->indent + 1;

	for (;;) {
		int64_t length = 0;
		int spaces;

		if (ypeek(y, 0) == '#')
			break;

		for (;;) {
			uint32_t ch = ypeek(y, length);

			if (yin(ch, YC_BLANKZ, NULL) ||
			    (ch == ':' &&
			     yin(ypeek(y, length + 1), YC_BLANKZ, y->flow_level ? ",[]{}" : NULL)) ||
			    (y->flow_level && yin(ch, 0, ",?[]{}")))
				break;
			length++;
		}

		if (!length)
			break;

		y->allow_simple_key = false;
		yforward(y, length);
		end_mark = ymark(y);
		spaces = yscan_plain_spaces(y);
		if (spaces <= 0 || ypeek(y, 0) == '#' || (!y->flow_level && y->column < indent))
			break;
	}

	return ytoken(YT_SCALAR, start_mark, end_mark);
}

/**
 * @brief Reads a tag handle: "!", "!!" or "!word!".
 *
 * @param y           Checker.
 * @param name        "tag" or "directive", for messages.
 * @param start_mark  Start of the tag or directive.
 * @return The handle.
 */

static const char *yscan_tag_handle(struct yaml_checker *y, const char *name,
				    const struct yaml_mark *start_mark)
{
	uint32_t ch = ypeek(y, 0);
	int64_t length;
	const char *value;

	if (ch != '!')
		yfail_here(y, sp_fmt("while scanning a %s", name), start_mark,
			   sp_fmt("expected '!', but found %s", yrepr(ch)));

	length = 1;
	ch = ypeek(y, length);
	if (ch != ' ') {
		while (yword(ch)) {
			length++;
			ch = ypeek(y, length);
		}

		if (ch != '!') {
			yforward(y, length);
			yfail_here(y, sp_fmt("while scanning a %s", name), start_mark,
				   sp_fmt("expected '!', but found %s", yrepr(ch)));
		}
		length++;
	}

	value = yprefix(y, length);
	yforward(y, length);

	return value;
}

/**
 * @brief Checks a run of URI escapes (%XX...) and moves past it.
 *
 * The escaped bytes must form valid UTF-8.
 *
 * @param y           Checker.
 * @param name        "tag" or "directive", for messages.
 * @param start_mark  Start of the tag or directive.
 */

static void yscan_uri_escapes(struct yaml_checker *y, const char *name,
			      const struct yaml_mark *start_mark);

/**
 * @brief Reads the URI of a tag or of a TAG directive.
 *
 * @param y           Checker.
 * @param name        "tag" or "directive", for messages.
 * @param start_mark  Start of the tag or directive.
 */

static void yscan_tag_uri(struct yaml_checker *y, const char *name,
			  const struct yaml_mark *start_mark)
{
	bool chunks = false;
	int64_t length = 0;
	uint32_t ch = ypeek(y, length);

	while (yword(ch) || yin(ch, 0, ";/?:@&=+$,.!~*'()[]%")) {
		if (ch == '%') {
			yforward(y, length);
			length = 0;
			chunks = true;
			yscan_uri_escapes(y, name, start_mark);
		} else {
			length++;
		}
		ch = ypeek(y, length);
	}

	if (length) {
		yforward(y, length);
		chunks = true;
	}

	if (!chunks)
		yfail_here(y, sp_fmt("while parsing a %s", name), start_mark,
			   sp_fmt("expected URI, but found %s", yrepr(ch)));
}

/**
 * @brief Finds the first invalid sequence of UTF-8 bytes, as a strict decoder does.
 *
 * @param data    Bytes.
 * @param len     Number of bytes.
 * @param start   Receives the offset of the invalid sequence.
 * @param end     Receives the offset just past the bytes it covers.
 * @param reason  Receives the decoder's reason.
 * @return true when an invalid sequence was found.
 */

static bool utf8_first_error(const uint8_t *data, size_t len, size_t *start, size_t *end,
			     const char **reason)
{
	size_t i = 0;

	while (i < len) {
		uint8_t c = data[i];
		size_t need, k;
		uint8_t lo = 0x80, hi = 0xbf;

		if (c < 0x80) {
			i++;
			continue;
		}

		if (c >= 0xc2 && c <= 0xdf) {
			need = 1;
		} else if (c >= 0xe0 && c <= 0xef) {
			need = 2;
			if (c == 0xe0)
				lo = 0xa0;
			else if (c == 0xed)
				hi = 0x9f;
		} else if (c >= 0xf0 && c <= 0xf4) {
			need = 3;
			if (c == 0xf0)
				lo = 0x90;
			else if (c == 0xf4)
				hi = 0x8f;
		} else {
			*start = i;
			*end = i + 1;
			*reason = "invalid start byte";

			return true;
		}

		for (k = 1; k <= need; k++) {
			uint8_t b;
			uint8_t klo = k == 1 ? lo : 0x80, khi = k == 1 ? hi : 0xbf;

			if (i + k >= len) {
				*start = i;
				*end = len;
				*reason = "unexpected end of data";

				return true;
			}

			b = data[i + k];
			if (b < klo || b > khi) {
				*start = i;
				*end = i + k;
				*reason = "invalid continuation byte";

				return true;
			}
		}
		i += need + 1;
	}

	return false;
}

/**
 * @brief Consumes a run of %XX escapes in a URI and checks it is UTF-8.
 *
 * @param y           The checker, at the first '%'.
 * @param name        What is being scanned, for the error message.
 * @param start_mark  Where that token started.
 */

static void yscan_uri_escapes(struct yaml_checker *y, const char *name,
			      const struct yaml_mark *start_mark)
{
	struct yaml_mark mark = ymark(y);
	struct sp_buf *codes = sp_buf_new();
	const char *bytes;
	size_t n, start, end;
	const char *reason;
	int64_t k;

	while (ypeek(y, 0) == '%') {
		yforward(y, 1);
		for (k = 0; k < 2; k++) {
			if (!yhex(ypeek(y, k)))
				yfail_here(y, sp_fmt("while scanning a %s", name), start_mark,
					   sp_fmt("expected URI escape sequence of 2 hexadecimal "
						  "numbers, but found %s",
						  yrepr(ypeek(y, k))));
		}
		sp_buf_addc(codes, (char)strtoul(yprefix(y, 2), NULL, 16));
		yforward(y, 2);
	}

	n = codes->len;
	bytes = sp_buf_str(codes);
	if (utf8_first_error((const uint8_t *)bytes, n, &start, &end, &reason)) {
		const char *problem;

		if (end - start == 1)
			problem = sp_fmt("'utf-8' codec can't decode byte 0x%02x in position %zu: %s",
					 (unsigned char)bytes[start], start, reason);
		else
			problem = sp_fmt("'utf-8' codec can't decode bytes in position %zu-%zu: %s",
					 start, end - 1, reason);

		yfail(y, sp_fmt("while scanning a %s", name), start_mark, problem, &mark);
	}
}

/**
 * @brief Appends a document start or end indicator.
 *
 * @param y     Checker.
 * @param kind  YT_DOCUMENT_START or YT_DOCUMENT_END.
 */

static void yfetch_document_indicator(struct yaml_checker *y, enum yaml_token_kind kind)
{
	struct yaml_mark start_mark;

	yunwind_indent(y, -1);
	yremove_possible_simple_key(y);
	y->allow_simple_key = false;
	start_mark = ymark(y);
	yforward(y, 3);
	sp_vec_push(y->tokens, ytoken(kind, start_mark, ymark(y)));
}

/**
 * @brief Inserts a token into the queue.
 *
 * @param y      Checker.
 * @param index  Position in the queue, clamped to it.
 * @param t      Token.
 */

static void yinsert(struct yaml_checker *y, int64_t index, struct yaml_token *t)
{
	sp_vec_insert(y->tokens, index, t);
}

/**
 * @brief Appends a value indicator, turning a saved simple key into a key.
 *
 * @param y  Checker.
 */

static void yfetch_value(struct yaml_checker *y)
{
	size_t pos;
	struct yaml_simple_key *key = ykey_at(y, y->flow_level, &pos);

	if (key) {
		sp_vec_pop(y->simple_keys, (int64_t)pos);
		yinsert(y, key->token_number - y->tokens_taken,
			ytoken(YT_KEY, key->mark, key->mark));
		if (!y->flow_level && yadd_indent(y, key->column))
			yinsert(y, key->token_number - y->tokens_taken,
				ytoken(YT_BLOCK_MAPPING_START, key->mark, key->mark));
		y->allow_simple_key = false;
	} else {
		if (!y->flow_level && !y->allow_simple_key)
			yfail_here(y, NULL, NULL, "mapping values are not allowed here");

		if (!y->flow_level && yadd_indent(y, y->column))
			yadd_here(y, YT_BLOCK_MAPPING_START);

		y->allow_simple_key = !y->flow_level;
		yremove_possible_simple_key(y);
	}

	yadd_forward(y, YT_VALUE);
}

/**
 * @brief Whether a plain scalar can start at the current character.
 *
 * @param y  Checker.
 * @return true when it can.
 */

static bool ycheck_plain(const struct yaml_checker *y)
{
	uint32_t ch = ypeek(y, 0);

	return !yin(ch, YC_BLANKZ, "-?:,[]{}#&*!|>'\"%@`") ||
	       (!yin(ypeek(y, 1), YC_BLANKZ, NULL) &&
		(ch == '-' || (!y->flow_level && (ch == '?' || ch == ':'))));
}

/**
 * @brief Scans the next token or tokens into the queue.
 *
 * @param y  Checker.
 */

static void yfetch_more_tokens(struct yaml_checker *y)
{
	uint32_t ch;

	yscan_to_next_token(y);
	ystale_possible_simple_keys(y);
	yunwind_indent(y, y->column);

	ch = ypeek(y, 0);
	if (ch == 0) {
		yunwind_indent(y, -1);
		yremove_possible_simple_key(y);
		y->allow_simple_key = false;
		y->simple_keys = sp_vec_new();
		yadd_here(y, YT_STREAM_END);
		y->done = true;

		return;
	}

	if (ch == '%' && y->column == 0) {
		yunwind_indent(y, -1);
		yremove_possible_simple_key(y);
		y->allow_simple_key = false;
		sp_vec_push(y->tokens, yscan_directive(y));

		return;
	}

	if (ch == '-' && y->column == 0 && yprefix_is(y, "---") &&
	    yin(ypeek(y, 3), YC_BLANKZ, NULL)) {
		yfetch_document_indicator(y, YT_DOCUMENT_START);

		return;
	}

	if (ch == '.' && y->column == 0 && yprefix_is(y, "...") &&
	    yin(ypeek(y, 3), YC_BLANKZ, NULL)) {
		yfetch_document_indicator(y, YT_DOCUMENT_END);

		return;
	}

	if (ch == '[' || ch == '{') {
		ysave_possible_simple_key(y);
		y->flow_level++;
		y->allow_simple_key = true;
		yadd_forward(y, ch == '[' ? YT_FLOW_SEQUENCE_START : YT_FLOW_MAPPING_START);

		return;
	}

	if (ch == ']' || ch == '}') {
		yremove_possible_simple_key(y);
		y->flow_level--;
		y->allow_simple_key = false;
		yadd_forward(y, ch == ']' ? YT_FLOW_SEQUENCE_END : YT_FLOW_MAPPING_END);

		return;
	}

	if (ch == ',') {
		y->allow_simple_key = true;
		yremove_possible_simple_key(y);
		yadd_forward(y, YT_FLOW_ENTRY);

		return;
	}

	if (ch == '-' && yin(ypeek(y, 1), YC_BLANKZ, NULL)) {
		if (!y->flow_level) {
			if (!y->allow_simple_key)
				yfail_here(y, NULL, NULL, "sequence entries are not allowed here");

			if (yadd_indent(y, y->column))
				yadd_here(y, YT_BLOCK_SEQUENCE_START);
		}
		y->allow_simple_key = true;
		yremove_possible_simple_key(y);
		yadd_forward(y, YT_BLOCK_ENTRY);

		return;
	}

	if (ch == '?' && (y->flow_level || yin(ypeek(y, 1), YC_BLANKZ, NULL))) {
		if (!y->flow_level) {
			if (!y->allow_simple_key)
				yfail_here(y, NULL, NULL, "mapping keys are not allowed here");

			if (yadd_indent(y, y->column))
				yadd_here(y, YT_BLOCK_MAPPING_START);
		}
		y->allow_simple_key = !y->flow_level;
		yremove_possible_simple_key(y);
		yadd_forward(y, YT_KEY);

		return;
	}

	if (ch == ':' && (y->flow_level || yin(ypeek(y, 1), YC_BLANKZ, NULL))) {
		yfetch_value(y);

		return;
	}

	if (ch == '*' || ch == '&') {
		ysave_possible_simple_key(y);
		y->allow_simple_key = false;
		sp_vec_push(y->tokens, yscan_anchor(y, ch == '*' ? YT_ALIAS : YT_ANCHOR));

		return;
	}

	if (ch == '!') {
		ysave_possible_simple_key(y);
		y->allow_simple_key = false;
		sp_vec_push(y->tokens, yscan_tag(y));

		return;
	}

	if ((ch == '|' || ch == '>') && !y->flow_level) {
		y->allow_simple_key = true;
		yremove_possible_simple_key(y);
		sp_vec_push(y->tokens, yscan_block_scalar(y));

		return;
	}

	if (ch == '\'' || ch == '"') {
		ysave_possible_simple_key(y);
		y->allow_simple_key = false;
		sp_vec_push(y->tokens, yscan_flow_scalar(y, ch == '"'));

		return;
	}

	if (ycheck_plain(y)) {
		ysave_possible_simple_key(y);
		y->allow_simple_key = false;
		sp_vec_push(y->tokens, yscan_plain(y));

		return;
	}

	yfail_here(y, "while scanning for the next token", NULL,
		   sp_fmt("found character %s that cannot start any token", yrepr(ch)));
}

/**
 * @brief Whether more tokens must be scanned before the head can be used.
 *
 * A token that may still become a simple key waits for what follows it.
 *
 * @param y  Checker.
 * @return true when the queue must grow.
 */

static bool yneed_more_tokens(struct yaml_checker *y)
{
	bool found;
	int64_t next;

	if (y->done)
		return false;

	if (!y->tokens->len)
		return true;

	ystale_possible_simple_keys(y);
	next = ynext_possible_simple_key(y, &found);

	return found && next == y->tokens_taken;
}

/**
 * @brief The head of the token queue, scanning as needed.
 *
 * @param y  Checker.
 * @return The token, or NULL after the end of the stream.
 */

static struct yaml_token *ypeek_token(struct yaml_checker *y)
{
	while (yneed_more_tokens(y))
		yfetch_more_tokens(y);

	return static_cast<struct yaml_token*>(y->tokens->len ? y->tokens->items[0] : NULL);
}

/**
 * @brief Whether the head of the queue is of one kind.
 *
 * @param y     Checker.
 * @param kind  Kind.
 * @return true when it is.
 */

static bool ycheck(struct yaml_checker *y, enum yaml_token_kind kind)
{
	struct yaml_token *t = ypeek_token(y);

	return t && t->kind == kind;
}

/**
 * @brief Takes the head of the queue.
 *
 * @param y  Checker.
 * @return The token, or NULL after the end of the stream.
 */

static struct yaml_token *yget_token(struct yaml_checker *y)
{
	if (!ypeek_token(y))
		return NULL;

	y->tokens_taken++;

	return static_cast<struct yaml_token*>(sp_vec_pop(y->tokens, 0));
}

/**
 * @brief Pushes a parser state.
 *
 * @param y  Checker.
 * @param s  State to come back to.
 */

static void ypush_state(struct yaml_checker *y, enum yaml_state s)
{
	if (y->n_states == y->cap_states) {
		size_t cap = y->cap_states ? y->cap_states * 2 : 16;
		enum yaml_state *items = SP_NEW_N(enum yaml_state, cap);

		if (y->n_states)
			memcpy(items, y->states, y->n_states * sizeof(*items));
		y->states = items;
		y->cap_states = cap;
	}
	y->states[y->n_states++] = s;
}

/**
 * @brief Pops a parser state.
 *
 * @param y  Checker.
 * @return The state.
 */

static enum yaml_state ypop_state(struct yaml_checker *y)
{
	if (!y->n_states)
		yfail_raw(y, "IndexError: pop from empty list");

	return y->states[--y->n_states];
}

/**
 * @brief Pushes the start mark of a collection.
 *
 * @param y  Checker.
 * @param m  Mark.
 */

static void ypush_mark(struct yaml_checker *y, struct yaml_mark m)
{
	if (y->n_marks == y->cap_marks) {
		size_t cap = y->cap_marks ? y->cap_marks * 2 : 16;
		struct yaml_mark *items = SP_NEW_N(struct yaml_mark, cap);

		if (y->n_marks)
			memcpy(items, y->marks, y->n_marks * sizeof(*items));
		y->marks = items;
		y->cap_marks = cap;
	}
	y->marks[y->n_marks++] = m;
}

/**
 * @brief Stops the check on a parser error.
 *
 * @param y        Checker.
 * @param context  What was being parsed; may be NULL.
 * @param cmark    Where that started; may be NULL.
 * @param problem  What went wrong.
 * @param pmark    Where.
 */

static __attribute__((noreturn)) void yparser_fail(struct yaml_checker *y, const char *context,
						   const struct yaml_mark *cmark,
						   const char *problem, struct yaml_mark pmark)
{
	yfail(y, context, cmark, problem, &pmark);
}

/**
 * @brief Reads the directives in front of an explicit document.
 *
 * @param y  Checker.
 */

static void yprocess_directives(struct yaml_checker *y)
{
	y->have_version = false;
	y->tag_handles = sp_set_new();
	while (ycheck(y, YT_DIRECTIVE)) {
		struct yaml_token *t = yget_token(y);

		if (sp_streq(t->name, "YAML")) {
			if (y->have_version)
				yparser_fail(y, NULL, NULL, "found duplicate YAML directive",
					     t->start);

			if (!t->version_one)
				yparser_fail(y, NULL, NULL,
					     "found incompatible YAML document (version 1.* is "
					     "required)",
					     t->start);
			y->have_version = true;
		} else if (sp_streq(t->name, "TAG")) {
			if (sp_set_has(y->tag_handles, t->handle))
				yparser_fail(y, NULL, NULL,
					     sp_fmt("duplicate tag handle %s", sp_repr(t->handle)),
					     t->start);
			sp_set_add(y->tag_handles, t->handle);
		}
	}

	sp_set_add(y->tag_handles, "!");
	sp_set_add(y->tag_handles, "!!");
}

/**
 * @brief Parses a node: an alias, or properties and content.
 *
 * @param y                    Checker.
 * @param block                Block context.
 * @param indentless_sequence  A sequence may start without indentation.
 */

static void yparse_node(struct yaml_checker *y, bool block, bool indentless_sequence)
{
	struct yaml_mark start_mark = { 0 }, tag_mark = { 0 };
	bool have_start = false, have_anchor = false, have_tag = false;
	const char *handle = NULL;
	struct yaml_token *t;

	if (ycheck(y, YT_ALIAS)) {
		yget_token(y);
		y->state = ypop_state(y);

		return;
	}

	if (ycheck(y, YT_ANCHOR)) {
		t = yget_token(y);
		start_mark = t->start;
		have_start = true;
		have_anchor = true;
		if (ycheck(y, YT_TAG)) {
			t = yget_token(y);
			tag_mark = t->start;
			have_tag = true;
			handle = t->handle;
		}
	} else if (ycheck(y, YT_TAG)) {
		t = yget_token(y);
		start_mark = tag_mark = t->start;
		have_start = true;
		have_tag = true;
		handle = t->handle;
		if (ycheck(y, YT_ANCHOR)) {
			yget_token(y);
			have_anchor = true;
		}
	}

	if (have_tag && handle && !sp_set_has(y->tag_handles, handle))
		yparser_fail(y, "while parsing a node", &start_mark,
			     sp_fmt("found undefined tag handle %s", sp_repr(handle)), tag_mark);

	if (!have_start) {
		start_mark = ypeek_token(y)->start;
		have_start = true;
	}

	if (indentless_sequence && ycheck(y, YT_BLOCK_ENTRY)) {
		y->state = YS_INDENTLESS_SEQUENCE_ENTRY;

		return;
	}

	if (ycheck(y, YT_SCALAR)) {
		yget_token(y);
		y->state = ypop_state(y);
	} else if (ycheck(y, YT_FLOW_SEQUENCE_START)) {
		y->state = YS_FLOW_SEQUENCE_FIRST_ENTRY;
	} else if (ycheck(y, YT_FLOW_MAPPING_START)) {
		y->state = YS_FLOW_MAPPING_FIRST_KEY;
	} else if (block && ycheck(y, YT_BLOCK_SEQUENCE_START)) {
		y->state = YS_BLOCK_SEQUENCE_FIRST_ENTRY;
	} else if (block && ycheck(y, YT_BLOCK_MAPPING_START)) {
		y->state = YS_BLOCK_MAPPING_FIRST_KEY;
	} else if (have_anchor || have_tag) {
		y->state = ypop_state(y);
	} else {
		t = ypeek_token(y);
		yparser_fail(y, block ? "while parsing a block node" : "while parsing a flow node",
			     &start_mark,
			     sp_fmt("expected the node content, but found %s",
				    sp_repr(yaml_token_ids[t->kind])),
			     t->start);
	}
}

/**
 * @brief Whether the head of the queue is one of up to four kinds.
 *
 * @param y  Checker.
 * @param n  Number of kinds given.
 * @param a  First kind.
 * @param b  Second kind.
 * @param c  Third kind.
 * @param d  Fourth kind.
 * @return true when it is.
 */

static bool ycheck_any(struct yaml_checker *y, int n, enum yaml_token_kind a,
		       enum yaml_token_kind b, enum yaml_token_kind c, enum yaml_token_kind d)
{
	struct yaml_token *t = ypeek_token(y);

	if (!t)
		return false;

	return t->kind == a || (n > 1 && t->kind == b) || (n > 2 && t->kind == c) ||
	       (n > 3 && t->kind == d);
}

/**
 * @brief Fails on the token at the head of the queue inside a collection.
 *
 * @param y        Checker.
 * @param context  The collection being parsed.
 * @param format   Problem, a format with one %s for the token's quoted id.
 */

static __attribute__((noreturn)) void yfail_collection(struct yaml_checker *y,
						       const char *context, const char *format)
{
	struct yaml_token *t = ypeek_token(y);

	yparser_fail(y, context, &y->marks[y->n_marks - 1],
		     sp_fmt(format, sp_repr(yaml_token_ids[t->kind])), t->start);
}

/**
 * @brief Runs one step of the parser.
 *
 * @param y  Checker.
 */

static void yparse_step(struct yaml_checker *y)
{
	struct yaml_token *t;

	switch (y->state) {
	case YS_NONE:
		return;
	case YS_STREAM_START:
		yget_token(y);
		y->state = YS_IMPLICIT_DOCUMENT_START;
		return;
	case YS_IMPLICIT_DOCUMENT_START:
		if (!ycheck_any(y, 3, YT_DIRECTIVE, YT_DOCUMENT_START, YT_STREAM_END, static_cast<yaml_token_kind>(0))) {
			y->tag_handles = sp_set_of("!", "!!", NULL);
			ypeek_token(y);
			ypush_state(y, YS_DOCUMENT_END);
			y->state = YS_BLOCK_NODE;
			return;
		}
		/* fall through */
	case YS_DOCUMENT_START:
		while (ycheck(y, YT_DOCUMENT_END))
			yget_token(y);

		if (!ycheck(y, YT_STREAM_END)) {
			yprocess_directives(y);
			if (!ycheck(y, YT_DOCUMENT_START)) {
				t = ypeek_token(y);
				yparser_fail(y, NULL, NULL,
					     sp_fmt("expected '<document start>', but found %s",
						    sp_repr(yaml_token_ids[t->kind])),
					     t->start);
			}
			yget_token(y);
			ypush_state(y, YS_DOCUMENT_END);
			y->state = YS_DOCUMENT_CONTENT;
		} else {
			yget_token(y);
			y->state = YS_NONE;
		}
		return;
	case YS_DOCUMENT_END:
		ypeek_token(y);
		if (ycheck(y, YT_DOCUMENT_END))
			yget_token(y);
		y->state = YS_DOCUMENT_START;
		return;
	case YS_DOCUMENT_CONTENT:
		if (ycheck_any(y, 4, YT_DIRECTIVE, YT_DOCUMENT_START, YT_DOCUMENT_END,
			       YT_STREAM_END)) {
			ypeek_token(y);
			y->state = ypop_state(y);
			return;
		}
		yparse_node(y, true, false);
		return;
	case YS_BLOCK_NODE:
		yparse_node(y, true, false);
		return;
	case YS_BLOCK_SEQUENCE_FIRST_ENTRY:
		t = yget_token(y);
		ypush_mark(y, t->start);
		/* fall through */
	case YS_BLOCK_SEQUENCE_ENTRY:
		if (ycheck(y, YT_BLOCK_ENTRY)) {
			yget_token(y);
			if (!ycheck_any(y, 2, YT_BLOCK_ENTRY, YT_BLOCK_END, static_cast<yaml_token_kind>(0), static_cast<yaml_token_kind>(0))) {
				ypush_state(y, YS_BLOCK_SEQUENCE_ENTRY);
				yparse_node(y, true, false);
			} else {
				y->state = YS_BLOCK_SEQUENCE_ENTRY;
			}
			return;
		}
		if (!ycheck(y, YT_BLOCK_END))
			yfail_collection(y, "while parsing a block collection",
					 "expected <block end>, but found %s");
		yget_token(y);
		y->state = ypop_state(y);
		y->n_marks--;
		return;
	case YS_INDENTLESS_SEQUENCE_ENTRY:
		if (ycheck(y, YT_BLOCK_ENTRY)) {
			yget_token(y);
			if (!ycheck_any(y, 4, YT_BLOCK_ENTRY, YT_KEY, YT_VALUE, YT_BLOCK_END)) {
				ypush_state(y, YS_INDENTLESS_SEQUENCE_ENTRY);
				yparse_node(y, true, false);
			} else {
				y->state = YS_INDENTLESS_SEQUENCE_ENTRY;
			}
			return;
		}
		ypeek_token(y);
		y->state = ypop_state(y);
		return;
	case YS_BLOCK_MAPPING_FIRST_KEY:
		t = yget_token(y);
		ypush_mark(y, t->start);
		/* fall through */
	case YS_BLOCK_MAPPING_KEY:
		if (ycheck(y, YT_KEY)) {
			yget_token(y);
			if (!ycheck_any(y, 3, YT_KEY, YT_VALUE, YT_BLOCK_END, static_cast<yaml_token_kind>(0))) {
				ypush_state(y, YS_BLOCK_MAPPING_VALUE);
				yparse_node(y, true, true);
			} else {
				y->state = YS_BLOCK_MAPPING_VALUE;
			}
			return;
		}
		if (!ycheck(y, YT_BLOCK_END))
			yfail_collection(y, "while parsing a block mapping",
					 "expected <block end>, but found %s");
		yget_token(y);
		y->state = ypop_state(y);
		y->n_marks--;
		return;
	case YS_BLOCK_MAPPING_VALUE:
		if (ycheck(y, YT_VALUE)) {
			yget_token(y);
			if (!ycheck_any(y, 3, YT_KEY, YT_VALUE, YT_BLOCK_END, static_cast<yaml_token_kind>(0))) {
				ypush_state(y, YS_BLOCK_MAPPING_KEY);
				yparse_node(y, true, true);
			} else {
				y->state = YS_BLOCK_MAPPING_KEY;
			}
		} else {
			y->state = YS_BLOCK_MAPPING_KEY;
			ypeek_token(y);
		}
		return;
	case YS_FLOW_SEQUENCE_FIRST_ENTRY:
	case YS_FLOW_SEQUENCE_ENTRY:
		if (y->state == YS_FLOW_SEQUENCE_FIRST_ENTRY) {
			t = yget_token(y);
			ypush_mark(y, t->start);
		}

		if (!ycheck(y, YT_FLOW_SEQUENCE_END)) {
			if (y->state != YS_FLOW_SEQUENCE_FIRST_ENTRY) {
				if (ycheck(y, YT_FLOW_ENTRY))
					yget_token(y);
				else
					yfail_collection(y, "while parsing a flow sequence",
							 "expected ',' or ']', but got %s");
			}

			if (ycheck(y, YT_KEY)) {
				ypeek_token(y);
				y->state = YS_FLOW_SEQUENCE_ENTRY_MAPPING_KEY;
				return;
			}

			if (!ycheck(y, YT_FLOW_SEQUENCE_END)) {
				ypush_state(y, YS_FLOW_SEQUENCE_ENTRY);
				yparse_node(y, false, false);
				return;
			}
		}
		yget_token(y);
		y->state = ypop_state(y);
		y->n_marks--;
		return;
	case YS_FLOW_SEQUENCE_ENTRY_MAPPING_KEY:
		yget_token(y);
		if (!ycheck_any(y, 3, YT_VALUE, YT_FLOW_ENTRY, YT_FLOW_SEQUENCE_END, static_cast<yaml_token_kind>(0))) {
			ypush_state(y, YS_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE);
			yparse_node(y, false, false);
		} else {
			y->state = YS_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE;
		}
		return;
	case YS_FLOW_SEQUENCE_ENTRY_MAPPING_VALUE:
		if (ycheck(y, YT_VALUE)) {
			yget_token(y);
			if (!ycheck_any(y, 2, YT_FLOW_ENTRY, YT_FLOW_SEQUENCE_END, static_cast<yaml_token_kind>(0), static_cast<yaml_token_kind>(0))) {
				ypush_state(y, YS_FLOW_SEQUENCE_ENTRY_MAPPING_END);
				yparse_node(y, false, false);
			} else {
				y->state = YS_FLOW_SEQUENCE_ENTRY_MAPPING_END;
			}
		} else {
			y->state = YS_FLOW_SEQUENCE_ENTRY_MAPPING_END;
			ypeek_token(y);
		}
		return;
	case YS_FLOW_SEQUENCE_ENTRY_MAPPING_END:
		y->state = YS_FLOW_SEQUENCE_ENTRY;
		ypeek_token(y);
		return;
	case YS_FLOW_MAPPING_FIRST_KEY:
	case YS_FLOW_MAPPING_KEY:
		if (y->state == YS_FLOW_MAPPING_FIRST_KEY) {
			t = yget_token(y);
			ypush_mark(y, t->start);
		}

		if (!ycheck(y, YT_FLOW_MAPPING_END)) {
			if (y->state != YS_FLOW_MAPPING_FIRST_KEY) {
				if (ycheck(y, YT_FLOW_ENTRY))
					yget_token(y);
				else
					yfail_collection(y, "while parsing a flow mapping",
							 "expected ',' or '}', but got %s");
			}

			if (ycheck(y, YT_KEY)) {
				yget_token(y);
				if (!ycheck_any(y, 3, YT_VALUE, YT_FLOW_ENTRY, YT_FLOW_MAPPING_END,
						static_cast<yaml_token_kind>(0))) {
					ypush_state(y, YS_FLOW_MAPPING_VALUE);
					yparse_node(y, false, false);
				} else {
					y->state = YS_FLOW_MAPPING_VALUE;
				}
				return;
			}

			if (!ycheck(y, YT_FLOW_MAPPING_END)) {
				ypush_state(y, YS_FLOW_MAPPING_EMPTY_VALUE);
				yparse_node(y, false, false);
				return;
			}
		}
		yget_token(y);
		y->state = ypop_state(y);
		y->n_marks--;
		return;
	case YS_FLOW_MAPPING_VALUE:
		if (ycheck(y, YT_VALUE)) {
			yget_token(y);
			if (!ycheck_any(y, 2, YT_FLOW_ENTRY, YT_FLOW_MAPPING_END, static_cast<yaml_token_kind>(0), static_cast<yaml_token_kind>(0))) {
				ypush_state(y, YS_FLOW_MAPPING_KEY);
				yparse_node(y, false, false);
			} else {
				y->state = YS_FLOW_MAPPING_KEY;
			}
		} else {
			y->state = YS_FLOW_MAPPING_KEY;
			ypeek_token(y);
		}
		return;
	case YS_FLOW_MAPPING_EMPTY_VALUE:
		y->state = YS_FLOW_MAPPING_KEY;
		ypeek_token(y);
		return;
	}
}

/**
 * @brief Whether a character may appear in a YAML stream.
 *
 * @param ch  Character.
 * @return true for tab, line feed, carriage return, printable ASCII, U+0085
 *         and the printable ranges above U+00A0 (surrogates and U+FFFE,
 *         U+FFFF excluded).
 */

static bool yprintable(uint32_t ch)
{
	return ch == 0x09 || ch == 0x0a || ch == 0x0d || (ch >= 0x20 && ch <= 0x7e) ||
	       ch == 0x85 || (ch >= 0xa0 && ch <= 0xd7ff) || (ch >= 0xe000 && ch <= 0xfffd) ||
	       (ch >= 0x10000 && ch <= 0x10ffff);
}

/**
 * @brief Runs the reader, the scanner and the parser over a document.
 *
 * @param content  Text of the document.
 * @return NULL when it parses, the error message otherwise.
 */

static const char *yaml_check(const char *content)
{
	struct yaml_checker *y = SP_NEW(struct yaml_checker);
	size_t n = sp_cplen(content);
	const char *p = content;
	size_t i;

	y->buf = SP_NEW_N(uint32_t, n + 1 + YAML_PAD);
	for (i = 0; i < n; i++) {
		y->buf[i] = sp_utf8_next(&p);
		if (!yprintable(y->buf[i]))
			return sp_fmt("YAMLError: unacceptable character #x%04x: special characters "
				      "are not allowed\n  in \"<unicode string>\", position %zu",
				      (unsigned)y->buf[i], i);
	}
	y->len = (int64_t)n + 1;

	y->tokens = sp_vec_new();
	y->simple_keys = sp_vec_new();
	y->indent = -1;
	y->allow_simple_key = true;
	y->tag_handles = sp_set_new();
	y->state = YS_STREAM_START;
	yadd_here(y, YT_STREAM_START);

	if (setjmp(y->jmp))
		return y->error;

	while (y->state != YS_NONE)
		yparse_step(y);

	return NULL;
}

/**
 * @brief Checks the syntax of a YAML stream.
 *
 * Only the syntax: a stream of several documents and application tags are
 * valid, since the verdict gates writes and those are conventions of the
 * file's consumer, not errors.
 *
 * @param content  Text of the file.
 * @param error    Receives "" or the message.
 * @return true when the text parses.
 */

static bool lint_yaml_inproc(const char *content, const char **error)
{
	const char *problem = yaml_check(content);

	*error = problem ? problem : "";

	return !problem;
}

/*
 * TOML syntax check: a TOML 1.0 parser that builds only the shape of the
 * document (tables, arrays, and a placeholder for every other value), with
 * the namespace flags that reject redefinitions. Positions are bytes; error
 * coordinates count code points.
 */

/** Flags of a namespace. */

enum toml_flag {
	TOML_FROZEN,        /**< An inline array or table, immutable. */
	TOML_EXPLICIT_NEST, /**< Created explicitly: cannot be opened with [table] again. */
};

/** The flags of one key and of the keys below it. */

struct toml_flag_node {
	bool flags[2];
	bool recursive_flags[2];
	struct sp_map *nested; /**< Name to struct toml_flag_node *. */
};

/** A flag set on a key at the next table header. */

struct toml_pending {
	struct sp_strv *key;
	enum toml_flag flag;
};

/** The flags of a document or of an inline table. */

struct toml_flags {
	struct sp_map *root;   /**< Name to struct toml_flag_node *. */
	struct sp_vec *pending; /**< struct toml_pending *. */
};

/** The state of one TOML check. */

struct toml_parser {
	const char *src;
	size_t len;
	jmp_buf jmp;
	const char *error;
};

/**
 * @brief Stops the check on an error at a position.
 *
 * @param p    Parser.
 * @param pos  Byte offset.
 * @param msg  Problem.
 */

static __attribute__((noreturn)) void toml_fail(struct toml_parser *p, size_t pos,
						const char *msg)
{
	char *where;

	if (pos >= p->len) {
		where = (char*)"end of document";
	} else {
		char *before = sp_strndup(p->src, pos);
		int64_t line = (int64_t)sp_count(before, "\n") + 1;
		int64_t column;

		if (line == 1)
			column = (int64_t)sp_cplen(before) + 1;
		else
			column = (int64_t)sp_cplen(before + sp_rfind(before, "\n") + 1) + 1;

		where = sp_fmt("line %lld, column %lld", (long long)line, (long long)column);
	}

	p->error = sp_fmt("TOMLDecodeError: %s (at %s)", msg, where);
	longjmp(p->jmp, 1);
}

/**
 * @brief Stops the check on an error that is not a TOML one.
 *
 * @param p        Parser.
 * @param message  Full message, type name included.
 */

static __attribute__((noreturn)) void toml_fail_raw(struct toml_parser *p, const char *message)
{
	p->error = message;
	longjmp(p->jmp, 1);
}

/**
 * @brief The character at a position.
 *
 * @param p    Parser.
 * @param pos  Byte offset.
 * @return The byte, or -1 past the end.
 */

static int toml_at(const struct toml_parser *p, size_t pos)
{
	return pos < p->len ? (unsigned char)p->src[pos] : -1;
}

/**
 * @brief Whether the text continues with a string at a position.
 *
 * @param p    Parser.
 * @param pos  Byte offset.
 * @param s    String.
 * @return true when it does.
 */

static bool toml_startswith(const struct toml_parser *p, size_t pos, const char *s)
{
	size_t n = strlen(s);

	return pos <= p->len && p->len - pos >= n && memcmp(p->src + pos, s, n) == 0;
}

/**
 * @brief Whether a byte is an ASCII control character (DEL included).
 *
 * @param c  Byte, or -1.
 * @return true for a control.
 */

static bool toml_is_ctrl(int c)
{
	return (c >= 0 && c < 32) || c == 127;
}

/**
 * @brief Whether a byte is a letter, a digit, '-' or '_'.
 *
 * @param c  Byte, or -1.
 * @return true for a bare key character.
 */

static bool toml_is_bare(int c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       c == '-' || c == '_';
}

/**
 * @brief Skips spaces and tabs, and newlines too when asked.
 *
 * @param p         Parser.
 * @param pos       Byte offset.
 * @param newlines  Skip newlines too.
 * @return The offset of the first other character.
 */

static size_t toml_skip_ws(const struct toml_parser *p, size_t pos, bool newlines)
{
	for (;;) {
		int c = toml_at(p, pos);

		if (c == ' ' || c == '\t' || (newlines && c == '\n'))
			pos++;
		else
			return pos;
	}
}

/**
 * @brief The quoted form of one character, as error messages show it.
 *
 * @param p    Parser.
 * @param pos  Byte offset of the character.
 * @return The literal.
 */

static char *toml_char_repr(const struct toml_parser *p, size_t pos)
{
	const char *s = p->src + pos;
	const char *e = s;

	sp_utf8_next(&e);

	return sp_repr(sp_strndup(s, (size_t)(e - s)));
}

/**
 * @brief Finds a delimiter, refusing some characters before it.
 *
 * @param p             Parser.
 * @param pos           Byte offset where the search starts.
 * @param expect        Delimiter.
 * @param allow_nl      Newlines are allowed before it.
 * @param error_on_eof  A missing delimiter is an error.
 * @return The offset of the delimiter, or the end of the text.
 */

static size_t toml_skip_until(struct toml_parser *p, size_t pos, const char *expect,
			      bool allow_nl, bool error_on_eof)
{
	ssize_t found = sp_find_from(p->src, expect, pos);
	size_t new_pos, i;

	if (found < 0) {
		new_pos = p->len;
		if (error_on_eof)
			toml_fail(p, new_pos, sp_fmt("Expected %s", sp_repr(expect)));
	} else {
		new_pos = (size_t)found;
	}

	for (i = pos; i < new_pos; i++) {
		int c = toml_at(p, i);

		if (toml_is_ctrl(c) && c != '\t' && !(allow_nl && c == '\n'))
			toml_fail(p, i, sp_fmt("Found invalid character %s", toml_char_repr(p, i)));
	}

	return new_pos;
}

/**
 * @brief Skips a comment.
 *
 * @param p    Parser.
 * @param pos  Byte offset.
 * @return The offset of the end of the line, or pos when there is no comment.
 */

static size_t toml_skip_comment(struct toml_parser *p, size_t pos)
{
	if (toml_at(p, pos) == '#')
		return toml_skip_until(p, pos + 1, "\n", false, false);

	return pos;
}

/**
 * @brief Skips whitespace, newlines and comments inside an array.
 *
 * @param p    Parser.
 * @param pos  Byte offset.
 * @return The offset of the next item.
 */

static size_t toml_skip_comments_and_array_ws(struct toml_parser *p, size_t pos)
{
	for (;;) {
		size_t before = pos;

		pos = toml_skip_ws(p, pos, true);
		pos = toml_skip_comment(p, pos);
		if (pos == before)
			return pos;
	}
}

/**
 * @brief A key as a tuple literal: ('a', 'b') or ('a',).
 *
 * @param key  Key parts.
 * @return The text.
 */

static char *toml_key_repr(const struct sp_strv *key)
{
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	for (i = 0; i < key->len; i++)
		sp_strv_push(parts, sp_repr(key->items[i]));

	return sp_fmt("(%s%s)", sp_join(", ", parts), key->len == 1 ? "," : "");
}

/**
 * @brief A key followed by more parts.
 *
 * @param a  First key.
 * @param b  Parts to add.
 * @param n  Number of parts of b to add.
 * @return The concatenation.
 */

static struct sp_strv *toml_key_cat(const struct sp_strv *a, const struct sp_strv *b, size_t n)
{
	struct sp_strv *out = sp_strv_copy(a);
	size_t i;

	for (i = 0; i < n && i < b->len; i++)
		sp_strv_push(out, b->items[i]);

	return out;
}

/**
 * @brief Empty flags.
 *
 * @return The flags.
 */

static struct toml_flags *toml_flags_new(void)
{
	struct toml_flags *f = SP_NEW(struct toml_flags);

	f->root = sp_map_new();
	f->pending = sp_vec_new();

	return f;
}

/**
 * @brief Sets a flag on a key, creating its parents.
 *
 * @param f          Flags.
 * @param key        Key.
 * @param flag       Flag.
 * @param recursive  Applies to every key below it too.
 */

static void toml_flags_set(struct toml_flags *f, const struct sp_strv *key, enum toml_flag flag,
			   bool recursive)
{
	struct sp_map *cont = f->root;
	struct toml_flag_node *node = NULL;
	size_t i;

	for (i = 0; i < key->len; i++) {
		node = static_cast<struct toml_flag_node*>(sp_map_get(cont, key->items[i]));
		if (!node) {
			node = SP_NEW(struct toml_flag_node);
			node->nested = sp_map_new();
			sp_map_set(cont, key->items[i], node);
		}
		if (i + 1 < key->len)
			cont = node->nested;
	}

	if (!node)
		return;

	if (recursive)
		node->recursive_flags[flag] = true;
	else
		node->flags[flag] = true;
}

/**
 * @brief Records a flag to set at the next table header.
 *
 * @param f     Flags.
 * @param key   Key.
 * @param flag  Flag.
 */

static void toml_flags_add_pending(struct toml_flags *f, const struct sp_strv *key,
				   enum toml_flag flag)
{
	struct toml_pending *pend = SP_NEW(struct toml_pending);

	pend->key = sp_strv_copy(key);
	pend->flag = flag;
	sp_vec_push(f->pending, pend);
}

/**
 * @brief Sets the pending flags.
 *
 * @param f  Flags.
 */

static void toml_flags_finalize_pending(struct toml_flags *f)
{
	size_t i;

	for (i = 0; i < f->pending->len; i++) {
		struct toml_pending *pend = static_cast<struct toml_pending*>(f->pending->items[i]);

		toml_flags_set(f, pend->key, pend->flag, false);
	}
	sp_vec_clear(f->pending);
}

/**
 * @brief Removes the flags of a key and of every key below it.
 *
 * @param f    Flags.
 * @param key  Key.
 */

static void toml_flags_unset_all(struct toml_flags *f, const struct sp_strv *key)
{
	struct sp_map *cont = f->root;
	size_t i;

	for (i = 0; i + 1 < key->len; i++) {
		struct toml_flag_node *node = static_cast<struct toml_flag_node*>(sp_map_get(cont, key->items[i]));

		if (!node)
			return;
		cont = node->nested;
	}

	if (key->len)
		sp_map_del(cont, key->items[key->len - 1]);
}

/**
 * @brief Whether a key has a flag, directly or from a parent's recursive one.
 *
 * @param f     Flags.
 * @param key   Key; the root has no flags.
 * @param flag  Flag.
 * @return true when it has it.
 */

static bool toml_flags_is(const struct toml_flags *f, const struct sp_strv *key,
			  enum toml_flag flag)
{
	struct sp_map *cont = f->root;
	struct toml_flag_node *node;
	size_t i;

	if (!key->len)
		return false;

	for (i = 0; i + 1 < key->len; i++) {
		node = static_cast<struct toml_flag_node*>(sp_map_get(cont, key->items[i]));
		if (!node)
			return false;

		if (node->recursive_flags[flag])
			return true;
		cont = node->nested;
	}

	node = static_cast<struct toml_flag_node*>(sp_map_get(cont, key->items[key->len - 1]));
	if (node)
		return node->flags[flag] || node->recursive_flags[flag];

	return false;
}

/**
 * @brief The table behind a key, creating the missing ones.
 *
 * @param p             Parser, for errors other than a missing table.
 * @param root          Table the key starts from.
 * @param key           Key.
 * @param access_lists  An array of tables gives its last table.
 * @return The table, or NULL when a value other than a table is in the way.
 */

static sp_val *toml_get_or_create_nest(struct toml_parser *p, sp_val *root,
				       const struct sp_strv *key, bool access_lists)
{
	sp_val *cont = root;
	size_t i;

	for (i = 0; i < key->len; i++) {
		if (!spv_has(cont, key->items[i]))
			spv_set(cont, key->items[i], spv_dict());
		cont = spv_get(cont, key->items[i]);
		if (access_lists && spv_is_list(cont)) {
			if (!spv_len(cont))
				toml_fail_raw(p, "IndexError: list index out of range");
			cont = spv_at(cont, -1);
		}
		if (!spv_is_dict(cont))
			return NULL;
	}

	return cont;
}

static size_t toml_parse_value(struct toml_parser *p, size_t pos, sp_val **value);

/**
 * @brief Reads a hexadecimal escape of a basic string.
 *
 * @param p        Parser.
 * @param pos      Offset of the digits.
 * @param hex_len  Number of digits.
 * @return The offset after them.
 */

static size_t toml_parse_hex_char(struct toml_parser *p, size_t pos, size_t hex_len)
{
	uint64_t code = 0;
	size_t i;

	for (i = 0; i < hex_len; i++) {
		int c = toml_at(p, pos + i);

		if (!isxdigit(c < 0 ? 0 : c) || c < 0)
			toml_fail(p, pos, "Invalid hex value");
		code = code * 16 + (uint64_t)(isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10));
	}
	pos += hex_len;

	if (!(code <= 55295 || (code >= 57344 && code <= 1114111)))
		toml_fail(p, pos, "Escaped character is not a Unicode scalar value");

	return pos;
}

/**
 * @brief Reads one escape of a basic string.
 *
 * In a multi-line string a backslash before the end of the line removes the
 * line break and the whitespace after it.
 *
 * @param p          Parser.
 * @param pos        Offset of the backslash.
 * @param multiline  Inside a multi-line string.
 * @return The offset after the escape.
 */

static size_t toml_parse_basic_str_escape(struct toml_parser *p, size_t pos, bool multiline)
{
	int second = toml_at(p, pos + 1);

	pos += 2;
	if (multiline && (second == ' ' || second == '\t' || second == '\n')) {
		if (second != '\n') {
			pos = toml_skip_ws(p, pos, false);
			if (toml_at(p, pos) < 0)
				return pos;

			if (toml_at(p, pos) != '\n')
				toml_fail(p, pos, "Unescaped '\\' in a string");
			pos++;
		}

		return toml_skip_ws(p, pos, true);
	}

	if (second == 'u')
		return toml_parse_hex_char(p, pos, 4);

	if (second == 'U')
		return toml_parse_hex_char(p, pos, 8);

	if (second >= 0 && strchr("btnfr\"\\", second) && second != 0)
		return pos;

	toml_fail(p, pos, "Unescaped '\\' in a string");
}

/**
 * @brief Reads the body of a basic string, up to its closing quote(s).
 *
 * @param p          Parser.
 * @param pos        Offset after the opening quote(s).
 * @param multiline  A multi-line string.
 * @return The offset after the closing quote(s).
 */

static size_t toml_parse_basic_str(struct toml_parser *p, size_t pos, bool multiline)
{
	for (;;) {
		int c = toml_at(p, pos);

		if (c < 0)
			toml_fail(p, pos, "Unterminated string");

		if (c == '"') {
			if (!multiline)
				return pos + 1;

			if (toml_startswith(p, pos, "\"\"\""))
				return pos + 3;

			pos++;
			continue;
		}

		if (c == '\\') {
			pos = toml_parse_basic_str_escape(p, pos, multiline);
			continue;
		}

		if (toml_is_ctrl(c) && c != '\t' && !(multiline && c == '\n'))
			toml_fail(p, pos, sp_fmt("Illegal character %s", toml_char_repr(p, pos)));
		pos++;
	}
}

/**
 * @brief Reads a literal string.
 *
 * @param p    Parser.
 * @param pos  Offset of the opening apostrophe.
 * @param out  Receives the text; may be NULL.
 * @return The offset after the closing apostrophe.
 */

static size_t toml_parse_literal_str(struct toml_parser *p, size_t pos, char **out)
{
	size_t start, end;

	pos++;
	start = pos;
	end = toml_skip_until(p, pos, "'", false, true);
	if (out)
		*out = sp_strndup(p->src + start, end - start);

	return end + 1;
}

/**
 * @brief Reads a multi-line string, basic or literal.
 *
 * Up to two quotes right before the closing delimiter belong to the string.
 *
 * @param p        Parser.
 * @param pos      Offset of the opening delimiter.
 * @param literal  A literal string.
 * @return The offset after the string.
 */

static size_t toml_parse_multiline_str(struct toml_parser *p, size_t pos, bool literal)
{
	const char *delim = literal ? "'" : "\"";

	pos += 3;
	if (toml_startswith(p, pos, "\n"))
		pos++;

	if (literal)
		pos = toml_skip_until(p, pos, "'''", true, true) + 3;
	else
		pos = toml_parse_basic_str(p, pos, true);

	if (!toml_startswith(p, pos, delim))
		return pos;
	pos++;
	if (!toml_startswith(p, pos, delim))
		return pos;

	return pos + 1;
}

/**
 * @brief Reads a basic string key part, decoding nothing but checking it.
 *
 * @param p    Parser.
 * @param pos  Offset of the opening quote.
 * @param out  Receives the raw body, which identifies the key.
 * @return The offset after the closing quote.
 */

static size_t toml_parse_one_line_basic_str(struct toml_parser *p, size_t pos, char **out)
{
	size_t start = pos + 1;
	size_t end = toml_parse_basic_str(p, start, false);

	if (out)
		*out = sp_strndup(p->src + start, end - 1 - start);

	return end;
}

/**
 * @brief Decodes the escapes of a basic string body already checked.
 *
 * @param s  Body between the quotes.
 * @return The decoded text.
 */

static char *toml_decode_basic(const char *s)
{
	struct sp_buf *b = sp_buf_new();

	while (*s) {
		if (*s != '\\') {
			sp_buf_addc(b, *s++);
			continue;
		}

		s++;
		switch (*s) {
		case 'b':
			sp_buf_addc(b, '\b');
			s++;
			break;
		case 't':
			sp_buf_addc(b, '\t');
			s++;
			break;
		case 'n':
			sp_buf_addc(b, '\n');
			s++;
			break;
		case 'f':
			sp_buf_addc(b, '\f');
			s++;
			break;
		case 'r':
			sp_buf_addc(b, '\r');
			s++;
			break;
		case 'u':
		case 'U': {
			size_t n = *s == 'u' ? 4 : 8;
			char *hex = sp_strndup(s + 1, n);

			sp_buf_addcp(b, (uint32_t)strtoul(hex, NULL, 16));
			s += 1 + n;
			break;
		}
		default:
			sp_buf_addc(b, *s++);
			break;
		}
	}

	return sp_buf_str(b);
}

/**
 * @brief Reads one part of a key: bare, literal or basic.
 *
 * @param p    Parser.
 * @param pos  Offset.
 * @param out  Receives the part.
 * @return The offset after it.
 */

static size_t toml_parse_key_part(struct toml_parser *p, size_t pos, char **out)
{
	int c = toml_at(p, pos);

	if (toml_is_bare(c)) {
		size_t start = pos;

		while (toml_is_bare(toml_at(p, pos)))
			pos++;
		*out = sp_strndup(p->src + start, pos - start);

		return pos;
	}

	if (c == '\'')
		return toml_parse_literal_str(p, pos, out);

	if (c == '"') {
		pos = toml_parse_one_line_basic_str(p, pos, out);
		*out = toml_decode_basic(*out);

		return pos;
	}

	toml_fail(p, pos, "Invalid initial character for a key part");
}

/**
 * @brief Reads a key, dotted or not.
 *
 * @param p    Parser.
 * @param pos  Offset.
 * @param key  Receives the parts.
 * @return The offset after the key and the whitespace that follows it.
 */

static size_t toml_parse_key(struct toml_parser *p, size_t pos, struct sp_strv **key)
{
	char *part;

	*key = sp_strv_new();
	pos = toml_parse_key_part(p, pos, &part);
	sp_strv_push(*key, part);
	pos = toml_skip_ws(p, pos, false);

	while (toml_at(p, pos) == '.') {
		pos = toml_skip_ws(p, pos + 1, false);
		pos = toml_parse_key_part(p, pos, &part);
		sp_strv_push(*key, part);
		pos = toml_skip_ws(p, pos, false);
	}

	return pos;
}

/**
 * @brief Reads "key = value".
 *
 * @param p      Parser.
 * @param pos    Offset.
 * @param key    Receives the key.
 * @param value  Receives the shape of the value.
 * @return The offset after the value.
 */

static size_t toml_parse_key_value_pair(struct toml_parser *p, size_t pos, struct sp_strv **key,
					sp_val **value)
{
	pos = toml_parse_key(p, pos, key);
	if (toml_at(p, pos) != '=')
		toml_fail(p, pos, "Expected '=' after a key in a key/value pair");

	pos = toml_skip_ws(p, pos + 1, false);

	return toml_parse_value(p, pos, value);
}

/**
 * @brief Reads an array.
 *
 * @param p      Parser.
 * @param pos    Offset of '['.
 * @param value  Receives the list.
 * @return The offset after ']'.
 */

static size_t toml_parse_array(struct toml_parser *p, size_t pos, sp_val **value)
{
	sp_val *array = spv_list();

	*value = array;
	pos = toml_skip_comments_and_array_ws(p, pos + 1);
	if (toml_startswith(p, pos, "]"))
		return pos + 1;

	for (;;) {
		sp_val *val;
		int c;

		pos = toml_parse_value(p, pos, &val);
		spv_append(array, val);
		pos = toml_skip_comments_and_array_ws(p, pos);

		c = toml_at(p, pos);
		if (c == ']')
			return pos + 1;

		if (c != ',')
			toml_fail(p, pos, "Unclosed array");

		pos = toml_skip_comments_and_array_ws(p, pos + 1);
		if (toml_startswith(p, pos, "]"))
			return pos + 1;
	}
}

/**
 * @brief Reads an inline table.
 *
 * @param p      Parser.
 * @param pos    Offset of '{'.
 * @param value  Receives the table.
 * @return The offset after '}'.
 */

static size_t toml_parse_inline_table(struct toml_parser *p, size_t pos, sp_val **value)
{
	sp_val *nested = spv_dict();
	struct toml_flags *flags = toml_flags_new();

	*value = nested;
	pos = toml_skip_ws(p, pos + 1, false);
	if (toml_startswith(p, pos, "}"))
		return pos + 1;

	for (;;) {
		struct sp_strv *key, *key_parent;
		const char *key_stem;
		sp_val *val, *nest;
		int c;

		pos = toml_parse_key_value_pair(p, pos, &key, &val);
		key_parent = sp_strv_slice(key, 0, -1);
		key_stem = sp_strv_at(key, -1);
		if (toml_flags_is(flags, key, TOML_FROZEN))
			toml_fail(p, pos, sp_fmt("Cannot mutate immutable namespace %s",
						 toml_key_repr(key)));

		nest = toml_get_or_create_nest(p, nested, key_parent, false);
		if (!nest)
			toml_fail(p, pos, "Cannot overwrite a value");

		if (spv_has(nest, key_stem))
			toml_fail(p, pos, sp_fmt("Duplicate inline table key %s", sp_repr(key_stem)));
		spv_set(nest, key_stem, val);

		pos = toml_skip_ws(p, pos, false);
		c = toml_at(p, pos);
		if (c == '}')
			return pos + 1;

		if (c != ',')
			toml_fail(p, pos, "Unclosed inline table");

		if (spv_is_dict(val) || spv_is_list(val))
			toml_flags_set(flags, key, TOML_FROZEN, true);
		pos = toml_skip_ws(p, pos + 1, false);
	}
}

/**
 * @brief Whether a date exists.
 *
 * @param year   Year.
 * @param month  Month, 1 to 12.
 * @param day    Day, 1 to 31.
 * @return true for a valid calendar date of year 1 or later.
 */

static bool toml_valid_date(int64_t year, int64_t month, int64_t day)
{
	static const int days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	int64_t max_day = days[month - 1] + (month == 2 && leap ? 1 : 0);

	return year >= 1 && day <= max_day;
}

#define TOML_TIME_RE "([01][0-9]|2[0-3]):([0-5][0-9]):([0-5][0-9])(?:\\.([0-9]{1,6})[0-9]*)?"

#define TOML_DATETIME_RE                                                \
	"([0-9]{4})-(0[1-9]|1[0-2])-(0[1-9]|[12][0-9]|3[01])"           \
	"(?:[Tt ]" TOML_TIME_RE                                         \
	"(?:([Zz])|([+-])([01][0-9]|2[0-3]):([0-5][0-9]))?)?"

#define TOML_NUMBER_RE                                                  \
	"0(?:x[0-9A-Fa-f](?:_?[0-9A-Fa-f])*|b[01](?:_?[01])*|o[0-7](?:_?[0-7])*)" \
	"|[+-]?(?:0|[1-9](?:_?[0-9])*)"                                 \
	"(?P<floatpart>(?:\\.[0-9](?:_?[0-9])*)?(?:[eE][+-]?[0-9](?:_?[0-9])*)?)"

/**
 * @brief Reads a value, keeping only its shape.
 *
 * @param p      Parser.
 * @param pos    Offset.
 * @param value  Receives a list, a dict, or a placeholder for a scalar.
 * @return The offset after the value.
 */

static size_t toml_parse_value(struct toml_parser *p, size_t pos, sp_val **value)
{
	int c = toml_at(p, pos);
	struct sp_match *m;

	*value = spv_bool(true);

	if (c == '"') {
		if (toml_startswith(p, pos, "\"\"\""))
			return toml_parse_multiline_str(p, pos, false);

		return toml_parse_one_line_basic_str(p, pos, NULL);
	}

	if (c == '\'') {
		if (toml_startswith(p, pos, "'''"))
			return toml_parse_multiline_str(p, pos, true);

		return toml_parse_literal_str(p, pos, NULL);
	}

	if (c == 't' && toml_startswith(p, pos, "true"))
		return pos + 4;

	if (c == 'f' && toml_startswith(p, pos, "false"))
		return pos + 5;

	if (c == '[')
		return toml_parse_array(p, pos, value);

	if (c == '{')
		return toml_parse_inline_table(p, pos, value);

	m = sp_re_match_at(sp_re_compile(TOML_DATETIME_RE, 0), p->src, pos);
	if (m) {
		if (!toml_valid_date(sp_to_int(sp_match_group(m, 1)), sp_to_int(sp_match_group(m, 2)),
				     sp_to_int(sp_match_group(m, 3))))
			toml_fail(p, pos, "Invalid date or datetime");

		return (size_t)sp_match_end(m, 0);
	}

	m = sp_re_match_at(sp_re_compile(TOML_TIME_RE, 0), p->src, pos);
	if (m)
		return (size_t)sp_match_end(m, 0);

	m = sp_re_match_at(sp_re_compile(TOML_NUMBER_RE, 0), p->src, pos);
	if (m)
		return (size_t)sp_match_end(m, 0);

	if (toml_startswith(p, pos, "inf") || toml_startswith(p, pos, "nan"))
		return pos + 3;

	if (toml_startswith(p, pos, "-inf") || toml_startswith(p, pos, "+inf") ||
	    toml_startswith(p, pos, "-nan") || toml_startswith(p, pos, "+nan"))
		return pos + 4;

	toml_fail(p, pos, "Invalid value");
}

/**
 * @brief Reads a "[table]" header.
 *
 * @param p       Parser.
 * @param pos     Offset of '['.
 * @param data    Document.
 * @param flags   Its flags.
 * @param header  Receives the key of the table.
 * @return The offset after ']'.
 */

static size_t toml_create_dict_rule(struct toml_parser *p, size_t pos, sp_val *data,
				    struct toml_flags *flags, struct sp_strv **header)
{
	struct sp_strv *key;

	pos = toml_skip_ws(p, pos + 1, false);
	pos = toml_parse_key(p, pos, &key);

	if (toml_flags_is(flags, key, TOML_EXPLICIT_NEST) || toml_flags_is(flags, key, TOML_FROZEN))
		toml_fail(p, pos, sp_fmt("Cannot declare %s twice", toml_key_repr(key)));

	toml_flags_set(flags, key, TOML_EXPLICIT_NEST, false);
	if (!toml_get_or_create_nest(p, data, key, true))
		toml_fail(p, pos, "Cannot overwrite a value");

	if (!toml_startswith(p, pos, "]"))
		toml_fail(p, pos, "Expected ']' at the end of a table declaration");

	*header = key;

	return pos + 1;
}

/**
 * @brief Reads a "[[array of tables]]" header.
 *
 * @param p       Parser.
 * @param pos     Offset of "[[".
 * @param data    Document.
 * @param flags   Its flags.
 * @param header  Receives the key of the array.
 * @return The offset after "]]".
 */

static size_t toml_create_list_rule(struct toml_parser *p, size_t pos, sp_val *data,
				    struct toml_flags *flags, struct sp_strv **header)
{
	struct sp_strv *key;
	sp_val *cont;
	const char *last_key;

	pos = toml_skip_ws(p, pos + 2, false);
	pos = toml_parse_key(p, pos, &key);

	if (toml_flags_is(flags, key, TOML_FROZEN))
		toml_fail(p, pos, sp_fmt("Cannot mutate immutable namespace %s", toml_key_repr(key)));

	/* A fresh table of the array frees the namespace, not the key itself. */

	toml_flags_unset_all(flags, key);
	toml_flags_set(flags, key, TOML_EXPLICIT_NEST, false);

	cont = toml_get_or_create_nest(p, data, sp_strv_slice(key, 0, -1), true);
	if (!cont)
		toml_fail(p, pos, "Cannot overwrite a value");

	last_key = sp_strv_at(key, -1);
	if (spv_has(cont, last_key)) {
		sp_val *list = spv_get(cont, last_key);

		if (!spv_is_list(list))
			toml_fail(p, pos, "Cannot overwrite a value");
		spv_append(list, spv_dict());
	} else {
		spv_set(cont, last_key, spv_list_of(1, spv_dict()));
	}

	if (!toml_startswith(p, pos, "]]"))
		toml_fail(p, pos, "Expected ']]' at the end of an array declaration");

	*header = key;

	return pos + 2;
}

/**
 * @brief Reads a "key = value" statement into the current table.
 *
 * @param p       Parser.
 * @param pos     Offset.
 * @param data    Document.
 * @param flags   Its flags.
 * @param header  Key of the current table.
 * @return The offset after the value.
 */

static size_t toml_key_value_rule(struct toml_parser *p, size_t pos, sp_val *data,
				  struct toml_flags *flags, const struct sp_strv *header)
{
	struct sp_strv *key, *abs_key_parent;
	const char *key_stem;
	sp_val *value, *nest;
	size_t i;

	pos = toml_parse_key_value_pair(p, pos, &key, &value);
	key_stem = sp_strv_at(key, -1);
	abs_key_parent = toml_key_cat(header, key, key->len - 1);

	for (i = 1; i < key->len; i++) {
		struct sp_strv *cont_key = toml_key_cat(header, key, i);

		/* A dotted key cannot redefine an existing table. */

		if (toml_flags_is(flags, cont_key, TOML_EXPLICIT_NEST))
			toml_fail(p, pos, sp_fmt("Cannot redefine namespace %s",
						 toml_key_repr(cont_key)));
		toml_flags_add_pending(flags, cont_key, TOML_EXPLICIT_NEST);
	}

	if (toml_flags_is(flags, abs_key_parent, TOML_FROZEN))
		toml_fail(p, pos, sp_fmt("Cannot mutate immutable namespace %s",
					 toml_key_repr(abs_key_parent)));

	nest = toml_get_or_create_nest(p, data, abs_key_parent, true);
	if (!nest || spv_has(nest, key_stem))
		toml_fail(p, pos, "Cannot overwrite a value");

	if (spv_is_dict(value) || spv_is_list(value))
		toml_flags_set(flags, toml_key_cat(header, key, key->len), TOML_FROZEN, true);
	spv_set(nest, key_stem, value);

	return pos;
}

/**
 * @brief Parses a TOML document.
 *
 * @param content  Text of the document.
 * @return NULL when it parses, the error message otherwise.
 */

static const char *toml_check(const char *content)
{
	struct toml_parser *p = SP_NEW(struct toml_parser);
	struct toml_flags *flags = toml_flags_new();
	sp_val *data = spv_dict();
	struct sp_strv *header = sp_strv_new();
	volatile size_t pos = 0;

	/* CRLF may be read as LF, even inside strings. */

	p->src = sp_replace(content, "\r\n", "\n");
	p->len = strlen(p->src);

	if (setjmp(p->jmp))
		return p->error;

	for (;;) {
		int c;

		pos = toml_skip_ws(p, pos, false);
		c = toml_at(p, pos);
		if (c < 0)
			break;

		if (c == '\n') {
			pos++;
			continue;
		}

		if (toml_is_bare(c) || c == '"' || c == '\'') {
			pos = toml_key_value_rule(p, pos, data, flags, header);
			pos = toml_skip_ws(p, pos, false);
		} else if (c == '[') {
			toml_flags_finalize_pending(flags);
			if (toml_at(p, pos + 1) == '[')
				pos = toml_create_list_rule(p, pos, data, flags, &header);
			else
				pos = toml_create_dict_rule(p, pos, data, flags, &header);
			pos = toml_skip_ws(p, pos, false);
		} else if (c != '#') {
			toml_fail(p, pos, "Invalid statement");
		}

		pos = toml_skip_comment(p, pos);

		c = toml_at(p, pos);
		if (c < 0)
			break;

		if (c != '\n')
			toml_fail(p, pos, "Expected newline or end of document after a statement");
		pos++;
	}

	return NULL;
}

/**
 * @brief Checks the syntax of a TOML document.
 *
 * @param content  Text of the file.
 * @param error    Receives "" or the message.
 * @return true when the text parses.
 */

static bool lint_toml_inproc(const char *content, const char **error)
{
	const char *problem = toml_check(content);

	*error = problem ? problem : "";

	return !problem;
}

/* The interpreter the script sources are checked with. */

#define SCRIPT_INTERPRETER "python3"

/*
 * Parses the source read on stdin and prints the first syntax error, as
 * "Type: message (line L, column C)", exiting with 1.
 */

#define SCRIPT_SYNTAX_CHECK                                                     \
	"import ast, sys\n"                                                     \
	"src = sys.stdin.buffer.read().decode('utf-8', 'surrogateescape')\n"     \
	"try:\n"                                                                \
	"    ast.parse(src)\n"                                                  \
	"except SyntaxError as e:\n"                                            \
	"    loc = f' (line {e.lineno}, column {e.offset})' if e.lineno else ''\n" \
	"    sys.stdout.write(f'{type(e).__name__}: {e.msg}{loc}')\n"            \
	"    sys.exit(1)\n"                                                     \
	"except Exception as e:\n"                                              \
	"    sys.stdout.write(f'{type(e).__name__}: {e}')\n"                     \
	"    sys.exit(1)\n"

/**
 * @brief Checks the syntax of a script source with the language's interpreter.
 *
 * Counts as "no linter" when the interpreter is not on PATH or does not
 * answer.
 *
 * @param content  Text of the file.
 * @param error    Receives "", the syntax error, or "__SKIP__".
 * @return true when the text parses or cannot be checked.
 */

static bool lint_script_inproc(const char *content, const char **error)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *r;

	if (!sp_fs_which(SCRIPT_INTERPRETER, NULL)) {
		*error = "__SKIP__";

		return true;
	}

	opts.input = content;
	opts.input_len = strlen(content);
	opts.capture_output = true;
	opts.text = true;
	opts.errors = SP_PROC_ERRORS_REPLACE;
	opts.timeout = 30;

	r = sp_proc_run(sp_strv_of(SCRIPT_INTERPRETER, "-I", "-c", SCRIPT_SYNTAX_CHECK, NULL),
			&opts);
	if (!r) {
		sp_err_clear();
		*error = "__SKIP__";

		return true;
	}

	if (!r->timed_out && r->returncode == 0) {
		*error = "";

		return true;
	}

	if (r->timed_out || r->returncode != 1 || sp_empty(r->out)) {
		*error = "__SKIP__";

		return true;
	}

	*error = r->out;

	return false;
}

/**
 * @brief The in-process linter of a file extension.
 *
 * Covers JSON, YAML and TOML files and the sources of one scripting language.
 *
 * @param ext  Extension, lower case, with its dot.
 * @return The linter; NULL when the extension has none.
 */

file_helpers_lint_fn file_helpers_linters_inproc(const char *ext)
{
	if (sp_streq(ext, ".py"))
		return lint_script_inproc;

	if (sp_streq(ext, ".json"))
		return lint_json_inproc;

	if (sp_streq(ext, ".yaml") || sp_streq(ext, ".yml"))
		return lint_yaml_inproc;

	if (sp_streq(ext, ".toml"))
		return lint_toml_inproc;

	return NULL;
}

/**
 * @brief The extensions whose linter refuses a write instead of reporting.
 *
 * ".json", ".yaml", ".yml" and ".toml": structured data for which "does not
 * parse" always means corrupt. Each one has a linter in
 * file_helpers_linters_inproc().
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *file_helpers_fail_closed_inproc_exts(void)
{
	static struct sp_set *exts;

	if (!exts)
		exts = sp_set_of(".json", ".yaml", ".yml", ".toml", NULL);

	return exts;
}

/**
 * @brief Whether a sample of a file is binary, judged on its bytes.
 *
 * Text is valid UTF-8, one multibyte sequence cut by the end of the sample
 * being allowed. A NUL byte or an invalid sequence elsewhere means binary: an
 * edit must never rewrite undecodable bytes as replacement characters. A
 * stored U+FFFD is valid UTF-8 and reads as text.
 *
 * @param sample      First bytes of the file; may be NULL.
 * @param sample_len  Number of bytes in sample.
 * @return true for binary content; false for text and for an empty sample.
 */

bool file_helpers_is_likely_binary_bytes(const uint8_t *sample, size_t sample_len)
{
	size_t start, end;
	const char *reason;

	if (!sample || !sample_len)
		return false;

	if (memchr(sample, 0, sample_len))
		return true;

	if (!utf8_first_error(sample, sample_len, &start, &end, &reason))
		return false;

	/*
	 * A sequence is at most 4 bytes: an error starting in the last 3
	 * bytes, after a clean prefix, is the cut of the sample.
	 */

	return start + 3 < sample_len;
}

/**
 * @brief Trims line-numbered read_file content to a character budget.
 *
 * Keeps the complete lines that fit, so that the caller can offer a
 * continuation offset. When not even the first line fits, that line is cut
 * on a code point boundary: the read never returns nothing.
 *
 * @param content     Rendered lines joined by "\n".
 * @param max_chars   Budget, in code points.
 * @param lines_kept  Receives the number of lines returned; may be NULL.
 * @param truncated   Receives whether content was cut; may be NULL.
 * @return The kept text; content itself when it already fits.
 */

const char *file_helpers_truncate_to_char_budget(const char *content, int64_t max_chars,
						 int64_t *lines_kept, bool *truncated)
{
	struct sp_strv *lines, *kept;
	int64_t running = 0;
	size_t i;

	if ((int64_t)sp_cplen(content) <= max_chars) {
		if (lines_kept)
			*lines_kept = sp_empty(content) ? 0 : (int64_t)sp_count(content, "\n") + 1;
		if (truncated)
			*truncated = false;

		return content;
	}

	lines = sp_split(content, "\n");
	kept = sp_strv_new();
	for (i = 0; i < lines->len; i++) {
		int64_t addition = (int64_t)sp_cplen(lines->items[i]) + (kept->len ? 1 : 0);

		if (running + addition > max_chars)
			break;

		sp_strv_push(kept, lines->items[i]);
		running += addition;
	}

	/* Not even the first line fits: cut it rather than return nothing. */

	if (!kept->len)
		sp_strv_push(kept, sp_cpslice(lines->items[0], 0, max_chars));

	if (lines_kept)
		*lines_kept = (int64_t)kept->len;
	if (truncated)
		*truncated = true;

	return sp_join("\n", kept);
}

/**
 * @brief Whether content is the read_file "unchanged" status, maybe framed.
 *
 * The status exactly, or a text holding it that is at most twice as long:
 * a real file quoting the status is always much longer.
 *
 * @param content  Content a write was asked to store; may be NULL.
 * @return true for the status.
 */

static bool is_internal_file_status_text(const char *content)
{
	char *stripped;

	if (!content)
		return false;

	stripped = sp_strip(content);
	if (sp_empty(stripped))
		return false;

	if (sp_streq(stripped, FILE_HELPERS_READ_DEDUP_STATUS_MESSAGE))
		return true;

	if (sp_contains(stripped, FILE_HELPERS_READ_DEDUP_STATUS_MESSAGE) &&
	    sp_cplen(stripped) <= 2 * sp_cplen(FILE_HELPERS_READ_DEDUP_STATUS_MESSAGE))
		return true;

	return false;
}

/**
 * @brief Whether content is dominated by read_file's "LINE_NUM|CONTENT" lines.
 *
 * At least 60% of the non-blank lines (two or more) must carry a number
 * prefix, and those numbers must be consecutive. A lone literal "1|value"
 * line stays acceptable.
 *
 * @param content  Content a write was asked to store; may be NULL.
 * @return true for echoed read_file output.
 */

static bool looks_like_read_file_line_numbered_content(const char *content)
{
	struct sp_strv *all, *lines;
	struct sp_vec *numbered;
	int64_t consecutive_pairs = 0;
	size_t i;

	if (!content)
		return false;

	all = sp_splitlines(content, false);
	lines = sp_strv_new();
	for (i = 0; i < all->len; i++) {
		if (!sp_empty(sp_strip(all->items[i])))
			sp_strv_push(lines, all->items[i]);
	}

	if (lines->len < 2)
		return false;

	numbered = sp_vec_new();
	for (i = 0; i < lines->len; i++) {
		char *prefix, *rest;
		int64_t *n;

		if (!sp_partition(sp_lstrip(lines->items[i]), "|", &prefix, &rest))
			continue;

		if (!sp_isdigit(prefix))
			continue;

		/*
		 * Digits that are not decimal (superscripts) are no line
		 * number: reading them as one must not fail.
		 */

		n = SP_NEW(int64_t);
		if (!sp_parse_int(prefix, n))
			continue;

		sp_vec_push(numbered, n);
	}

	if (numbered->len < 2)
		return false;

	if ((double)numbered->len / (double)lines->len < 0.6)
		return false;

	for (i = 1; i < numbered->len; i++) {
		if (*(int64_t *)numbered->items[i] == *(int64_t *)numbered->items[i - 1] + 1)
			consecutive_pairs++;
	}

	return consecutive_pairs >= (int64_t)numbered->len - 1;
}

/**
 * @brief Whether content is file-tool display text rather than file bytes.
 *
 * True for the read_file "unchanged" status, alone or with a little framing
 * around it, and for text dominated by read_file's consecutive
 * "LINE_NUM|CONTENT" lines. Writing either would corrupt the file.
 *
 * @param content  Content a write was asked to store; NULL gives false.
 * @return true when the write must be refused.
 */

bool file_helpers_is_internal_file_tool_content(const char *content)
{
	return is_internal_file_status_text(content) ||
	       looks_like_read_file_line_numbered_content(content);
}
