/* SPDX-License-Identifier: Apache-2.0 */
/* The expected strings are what the reference interpreter gives for the same input. */

#include <common/sp_test.h>
#include <common/sp_url.h>

/**
 * @brief A URL and the rendering of everything that is derived from it.
 */

struct url_case {
	const char *url;
	const char *want;
};

/**
 * @brief A base, a reference and the absolute URL they resolve to.
 */

struct join_case {
	const char *base;
	const char *ref;
	const char *want;
};

/**
 * @brief A text, the characters left unencoded (NULL for the default) and
 *        its encoding.
 */

struct quote_case {
	const char *text;
	const char *safe;
	const char *want;
};

/**
 * @brief An encoded text and its two decodings.
 */

struct unquote_case {
	const char *text;
	const char *want;
	const char *want_plus;
};

/**
 * @brief A query string and the JSON of its four parsings.
 */

struct qs_case {
	const char *qs;
	const char *dict;
	const char *dict_blank;
	const char *pairs;
	const char *pairs_blank;
};

static const struct url_case url_cases[] = {
	{ "http://www.example.com/a/b;p?q=1#frag",
	  "http | www.example.com | /a/b;p | q=1 | frag | /a/b | p | <None> | <None> | "
	  "www.example.com | <None> | http://www.example.com/a/b;p?q=1#frag | http://ww"
	  "w.example.com/a/b;p?q=1#frag" },
	{ "HTTP://User:Pw@Example.COM:8080/Path?x#y",
	  "http | User:Pw@Example.COM:8080 | /Path | x | y | /Path |  | User | Pw | exa"
	  "mple.com | 8080 | http://User:Pw@Example.COM:8080/Path?x#y | http://User:Pw@"
	  "Example.COM:8080/Path?x#y" },
	{ "//example.com/path",
	  " | example.com | /path |  |  | /path |  | <None> | <None> | example.com | <N"
	  "one> | //example.com/path | //example.com/path" },
	{ "example.com/path",
	  " |  | example.com/path |  |  | example.com/path |  | <None> | <None> | <None"
	  "> | <None> | example.com/path | example.com/path" },
	{ "mailto:someone@example.com",
	  "mailto |  | someone@example.com |  |  | someone@example.com |  | <None> | <N"
	  "one> | <None> | <None> | mailto:someone@example.com | mailto:someone@example"
	  ".com" },
	{ "http://[::1]:8080/x",
	  "http | [::1]:8080 | /x |  |  | /x |  | <None> | <None> | ::1 | 8080 | http:/"
	  "/[::1]:8080/x | http://[::1]:8080/x" },
	{ "http://[fe80::1%25eth0]/x",
	  "http | [fe80::1%25eth0] | /x |  |  | /x |  | <None> | <None> | fe80::1%25eth"
	  "0 | <None> | http://[fe80::1%25eth0]/x | http://[fe80::1%25eth0]/x" },
	{ "http://[FE80::1%EtH0]:99/",
	  "http | [FE80::1%EtH0]:99 | / |  |  | / |  | <None> | <None> | fe80::1%EtH0 |"
	  " 99 | http://[FE80::1%EtH0]:99/ | http://[FE80::1%EtH0]:99/" },
	{ "http://[::ffff:1.2.3.4]/",
	  "http | [::ffff:1.2.3.4] | / |  |  | / |  | <None> | <None> | ::ffff:1.2.3.4 "
	  "| <None> | http://[::ffff:1.2.3.4]/ | http://[::ffff:1.2.3.4]/" },
	{ "http://[1.2.3.4]/",
	  "ValueError: An IPv4 address cannot be in brackets" },
	{ "http://[v1.fe]/",
	  "http | [v1.fe] | / |  |  | / |  | <None> | <None> | v1.fe | <None> | http://"
	  "[v1.fe]/ | http://[v1.fe]/" },
	{ "http://[vz.x]/",
	  "ValueError: IPvFuture address is invalid" },
	{ "http://[v1f.]/",
	  "ValueError: IPvFuture address is invalid" },
	{ "http://[::1/",
	  "ValueError: Invalid IPv6 URL" },
	{ "http://::1]/",
	  "ValueError: Invalid IPv6 URL" },
	{ "http://a[::1]/",
	  "ValueError: Invalid IPv6 URL" },
	{ "http://[::1]x/",
	  "ValueError: Invalid IPv6 URL" },
	{ "http://[zz]/",
	  "ValueError: 'zz' does not appear to be an IPv4 or IPv6 address" },
	{ "http://u@[::1]:5/",
	  "http | u@[::1]:5 | / |  |  | / |  | u | <None> | ::1 | 5 | http://u@[::1]:5/"
	  " | http://u@[::1]:5/" },
	{ "http://[u]@host/",
	  "ValueError: 'host' does not appear to be an IPv4 or IPv6 address" },
	{ "  http://example.com/ a b ",
	  "http | example.com | / a b  |  |  | / a b  |  | <None> | <None> | example.co"
	  "m | <None> | http://example.com/ a b  | http://example.com/ a b " },
	{ "ht\011tp://exa\012mple.com/pa\015th",
	  "http | example.com | /path |  |  | /path |  | <None> | <None> | example.com "
	  "| <None> | http://example.com/path | http://example.com/path" },
	{ "http://example.com:abc/",
	  "http | example.com:abc | / |  |  | / |  | <None> | <None> | example.com | Va"
	  "lueError: Port could not be cast to integer value as 'abc' | http://example."
	  "com:abc/ | http://example.com:abc/" },
	{ "http://example.com:99999/",
	  "http | example.com:99999 | / |  |  | / |  | <None> | <None> | example.com | "
	  "ValueError: Port out of range 0-65535 | http://example.com:99999/ | http://e"
	  "xample.com:99999/" },
	{ "http://example.com:/",
	  "http | example.com: | / |  |  | / |  | <None> | <None> | example.com | <None"
	  "> | http://example.com:/ | http://example.com:/" },
	{ "http://example.com:65535/",
	  "http | example.com:65535 | / |  |  | / |  | <None> | <None> | example.com | "
	  "65535 | http://example.com:65535/ | http://example.com:65535/" },
	{ "http://example.com:0080/",
	  "http | example.com:0080 | / |  |  | / |  | <None> | <None> | example.com | 8"
	  "0 | http://example.com:0080/ | http://example.com:0080/" },
	{ "http://user@example.com",
	  "http | user@example.com |  |  |  |  |  | user | <None> | example.com | <None"
	  "> | http://user@example.com | http://user@example.com" },
	{ "http://user:@example.com",
	  "http | user:@example.com |  |  |  |  |  | user |  | example.com | <None> | h"
	  "ttp://user:@example.com | http://user:@example.com" },
	{ "http://:pw@example.com",
	  "http | :pw@example.com |  |  |  |  |  |  | pw | example.com | <None> | http:"
	  "//:pw@example.com | http://:pw@example.com" },
	{ "http://a:b:c@host:1/",
	  "http | a:b:c@host:1 | / |  |  | / |  | a | b:c | host | 1 | http://a:b:c@hos"
	  "t:1/ | http://a:b:c@host:1/" },
	{ "http://u@v@host/",
	  "http | u@v@host | / |  |  | / |  | u@v | <None> | host | <None> | http://u@v"
	  "@host/ | http://u@v@host/" },
	{ "1http://example.com",
	  " |  | 1http://example.com |  |  | 1http://example.com |  | <None> | <None> |"
	  " <None> | <None> | 1http://example.com | 1http://example.com" },
	{ "a+b-c.d://x/y",
	  "a+b-c.d | x | /y |  |  | /y |  | <None> | <None> | x | <None> | a+b-c.d://x/"
	  "y | a+b-c.d://x/y" },
	{ "http:path/only",
	  "http |  | path/only |  |  | path/only |  | <None> | <None> | <None> | <None>"
	  " | http:///path/only | http:///path/only" },
	{ "http:///path",
	  "http |  | /path |  |  | /path |  | <None> | <None> | <None> | <None> | http:"
	  "///path | http:///path" },
	{ "?query#frag",
	  " |  |  | query | frag |  |  | <None> | <None> | <None> | <None> | ?query#fra"
	  "g | ?query#frag" },
	{ "#frag?notquery",
	  " |  |  |  | frag?notquery |  |  | <None> | <None> | <None> | <None> | #frag?"
	  "notquery | #frag?notquery" },
	{ "http://example.com?q#f",
	  "http | example.com |  | q | f |  |  | <None> | <None> | example.com | <None>"
	  " | http://example.com?q#f | http://example.com?q#f" },
	{ "http://example.com#f?q",
	  "http | example.com |  |  | f?q |  |  | <None> | <None> | example.com | <None"
	  "> | http://example.com#f?q | http://example.com#f?q" },
	{ "path;params?x",
	  " |  | path;params | x |  | path | params | <None> | <None> | <None> | <None>"
	  " | path;params?x | path;params?x" },
	{ "file:///etc/passwd",
	  "file |  | /etc/passwd |  |  | /etc/passwd |  | <None> | <None> | <None> | <N"
	  "one> | file:///etc/passwd | file:///etc/passwd" },
	{ "git+ssh://git@github.com:org/repo.git",
	  "git+ssh | git@github.com:org | /repo.git |  |  | /repo.git |  | git | <None>"
	  " | github.com | ValueError: Port could not be cast to integer value as 'org'"
	  " | git+ssh://git@github.com:org/repo.git | git+ssh://git@github.com:org/repo"
	  ".git" },
	{ "http://ex\357\274\217ample.com/",
	  "ValueError: netloc 'ex\357\274\217ample.com' contains invalid characters und"
	  "er NFKC normalization" },
	{ "http://ex\342\204\200mple.com/",
	  "ValueError: netloc 'ex\342\204\200mple.com' contains invalid characters unde"
	  "r NFKC normalization" },
	{ "http://ex\303\244mple.com/\303\274?\303\266#\303\244",
	  "http | ex\303\244mple.com | /\303\274 | \303\266 | \303\244 | /\303\274 |  |"
	  " <None> | <None> | ex\303\244mple.com | <None> | http://ex\303\244mple.com/"
	  "\303\274?\303\266#\303\244 | http://ex\303\244mple.com/\303\274?\303\266#"
	  "\303\244" },
	{ "http://EX\303\204MPLE.com/",
	  "http | EX\303\204MPLE.com | / |  |  | / |  | <None> | <None> | ex\303\244mpl"
	  "e.com | <None> | http://EX\303\204MPLE.com/ | http://EX\303\204MPLE.com/" },
	{ "x:",
	  "x |  |  |  |  |  |  | <None> | <None> | <None> | <None> | x: | x:" },
	{ ":x",
	  " |  | :x |  |  | :x |  | <None> | <None> | <None> | <None> | :x | :x" },
	{ "",
	  " |  |  |  |  |  |  | <None> | <None> | <None> | <None> |  | " },
	{ "//",
	  " |  |  |  |  |  |  | <None> | <None> | <None> | <None> |  | " },
	{ "///",
	  " |  | / |  |  | / |  | <None> | <None> | <None> | <None> | / | /" },
	{ "http://",
	  "http |  |  |  |  |  |  | <None> | <None> | <None> | <None> | http:// | http:"
	  "//" },
	{ "http:",
	  "http |  |  |  |  |  |  | <None> | <None> | <None> | <None> | http:// | http:"
	  "//" },
	{ "http://host/a%20b?c=%41",
	  "http | host | /a%20b | c=%41 |  | /a%20b |  | <None> | <None> | host | <None"
	  "> | http://host/a%20b?c=%41 | http://host/a%20b?c=%41" },
	{ "javascript:alert(1)",
	  "javascript |  | alert(1) |  |  | alert(1) |  | <None> | <None> | <None> | <N"
	  "one> | javascript:alert(1) | javascript:alert(1)" },
	{ "C:\134dir\134file",
	  "c |  | \134dir\134file |  |  | \134dir\134file |  | <None> | <None> | <None>"
	  " | <None> | c:\134dir\134file | c:\134dir\134file" },
	{ "http://exa mple.com/",
	  "http | exa mple.com | / |  |  | / |  | <None> | <None> | exa mple.com | <Non"
	  "e> | http://exa mple.com/ | http://exa mple.com/" },
	{ "http://host:\357\274\220/",
	  "http | host:\357\274\220 | / |  |  | / |  | <None> | <None> | host | ValueEr"
	  "ror: Port could not be cast to integer value as '\357\274\220' | http://host"
	  ":\357\274\220/ | http://host:\357\274\220/" },
	{ "\001\037http://x/",
	  "http | x | / |  |  | / |  | <None> | <None> | x | <None> | http://x/ | http:"
	  "//x/" },
	{ "http://www.example.com/a;p0/b;p1;p2/c;p3?q",
	  "http | www.example.com | /a;p0/b;p1;p2/c;p3 | q |  | /a;p0/b;p1;p2/c | p3 | "
	  "<None> | <None> | www.example.com | <None> | http://www.example.com/a;p0/b;p"
	  "1;p2/c;p3?q | http://www.example.com/a;p0/b;p1;p2/c;p3?q" },
	{ "ftp://h/a;type=a",
	  "ftp | h | /a;type=a |  |  | /a | type=a | <None> | <None> | h | <None> | ftp"
	  "://h/a;type=a | ftp://h/a;type=a" },
	{ "data:text/plain;x,y",
	  "data |  | text/plain;x,y |  |  | text/plain;x,y |  | <None> | <None> | <None"
	  "> | <None> | data:text/plain;x,y | data:text/plain;x,y" },
	{ "sip:u@h;transport=tcp",
	  "sip |  | u@h;transport=tcp |  |  | u@h | transport=tcp | <None> | <None> | <"
	  "None> | <None> | sip:u@h;transport=tcp | sip:u@h;transport=tcp" },
	{ "http://h/a/b/;",
	  "http | h | /a/b/; |  |  | /a/b/ |  | <None> | <None> | h | <None> | http://h"
	  "/a/b/; | http://h/a/b/" },
	{ "http://h;x/a",
	  "http | h;x | /a |  |  | /a |  | <None> | <None> | h;x | <None> | http://h;x/"
	  "a | http://h;x/a" },
	{ "tel:+1-201;ext=5",
	  "tel |  | +1-201;ext=5 |  |  | +1-201 | ext=5 | <None> | <None> | <None> | <N"
	  "one> | tel:+1-201;ext=5 | tel:+1-201;ext=5" },
	{ "HtTp://H/#",
	  "http | H | / |  |  | / |  | <None> | <None> | h | <None> | http://H/ | http:"
	  "//H/" },
	{ "http://h/?",
	  "http | h | / |  |  | / |  | <None> | <None> | h | <None> | http://h/ | http:"
	  "//h/" },
	{ "http://h/?\077#?#",
	  "http | h | / | ? | ?# | / |  | <None> | <None> | h | <None> | http://h/?\077"
	  "#?# | http://h/?\077#?#" },
	{ "//h:8/p?q#f",
	  " | h:8 | /p | q | f | /p |  | <None> | <None> | h | 8 | //h:8/p?q#f | //h:8/"
	  "p?q#f" },
	{ "s3://bucket/key?x=1",
	  "s3 | bucket | /key | x=1 |  | /key |  | <None> | <None> | bucket | <None> | "
	  "s3://bucket/key?x=1 | s3://bucket/key?x=1" },
	{ "http://h/p#a#b",
	  "http | h | /p |  | a#b | /p |  | <None> | <None> | h | <None> | http://h/p#a"
	  "#b | http://h/p#a#b" },
	{ "a:b:c",
	  "a |  | b:c |  |  | b:c |  | <None> | <None> | <None> | <None> | a:b:c | a:b:"
	  "c" },
	{ "/abs/path",
	  " |  | /abs/path |  |  | /abs/path |  | <None> | <None> | <None> | <None> | /"
	  "abs/path | /abs/path" },
	{ "rel/path?x=1&y=2",
	  " |  | rel/path | x=1&y=2 |  | rel/path |  | <None> | <None> | <None> | <None"
	  "> | rel/path?x=1&y=2 | rel/path?x=1&y=2" },
	{ "http://h:8080",
	  "http | h:8080 |  |  |  |  |  | <None> | <None> | h | 8080 | http://h:8080 | "
	  "http://h:8080" },
};

static const struct join_case join_cases[] = {
	{ "http://a/b/c/d;p?q",
	  "g:h",
	  "g:h" },
	{ "http://a/b/c/d;p?q",
	  "g",
	  "http://a/b/c/g" },
	{ "http://a/b/c/d;p?q",
	  "./g",
	  "http://a/b/c/g" },
	{ "http://a/b/c/d;p?q",
	  "g/",
	  "http://a/b/c/g/" },
	{ "http://a/b/c/d;p?q",
	  "/g",
	  "http://a/g" },
	{ "http://a/b/c/d;p?q",
	  "//g",
	  "http://g" },
	{ "http://a/b/c/d;p?q",
	  "?y",
	  "http://a/b/c/d;p?y" },
	{ "http://a/b/c/d;p?q",
	  "g?y",
	  "http://a/b/c/g?y" },
	{ "http://a/b/c/d;p?q",
	  "#s",
	  "http://a/b/c/d;p?q#s" },
	{ "http://a/b/c/d;p?q",
	  "g#s",
	  "http://a/b/c/g#s" },
	{ "http://a/b/c/d;p?q",
	  "g?y#s",
	  "http://a/b/c/g?y#s" },
	{ "http://a/b/c/d;p?q",
	  ";x",
	  "http://a/b/c/;x" },
	{ "http://a/b/c/d;p?q",
	  "g;x",
	  "http://a/b/c/g;x" },
	{ "http://a/b/c/d;p?q",
	  "g;x?y#s",
	  "http://a/b/c/g;x?y#s" },
	{ "http://a/b/c/d;p?q",
	  "",
	  "http://a/b/c/d;p?q" },
	{ "http://a/b/c/d;p?q",
	  ".",
	  "http://a/b/c/" },
	{ "http://a/b/c/d;p?q",
	  "./",
	  "http://a/b/c/" },
	{ "http://a/b/c/d;p?q",
	  "..",
	  "http://a/b/" },
	{ "http://a/b/c/d;p?q",
	  "../",
	  "http://a/b/" },
	{ "http://a/b/c/d;p?q",
	  "../g",
	  "http://a/b/g" },
	{ "http://a/b/c/d;p?q",
	  "../..",
	  "http://a/" },
	{ "http://a/b/c/d;p?q",
	  "../../",
	  "http://a/" },
	{ "http://a/b/c/d;p?q",
	  "../../g",
	  "http://a/g" },
	{ "http://a/b/c/d;p?q",
	  "../../../g",
	  "http://a/g" },
	{ "http://a/b/c/d;p?q",
	  "../../../../g",
	  "http://a/g" },
	{ "http://a/b/c/d;p?q",
	  "/./g",
	  "http://a/g" },
	{ "http://a/b/c/d;p?q",
	  "/../g",
	  "http://a/g" },
	{ "http://a/b/c/d;p?q",
	  "g.",
	  "http://a/b/c/g." },
	{ "http://a/b/c/d;p?q",
	  ".g",
	  "http://a/b/c/.g" },
	{ "http://a/b/c/d;p?q",
	  "g..",
	  "http://a/b/c/g.." },
	{ "http://a/b/c/d;p?q",
	  "..g",
	  "http://a/b/c/..g" },
	{ "http://a/b/c/d;p?q",
	  "./../g",
	  "http://a/b/g" },
	{ "http://a/b/c/d;p?q",
	  "./g/.",
	  "http://a/b/c/g/" },
	{ "http://a/b/c/d;p?q",
	  "g/./h",
	  "http://a/b/c/g/h" },
	{ "http://a/b/c/d;p?q",
	  "g/../h",
	  "http://a/b/c/h" },
	{ "http://a/b/c/d;p?q",
	  "g;x=1/./y",
	  "http://a/b/c/g;x=1/y" },
	{ "http://a/b/c/d;p?q",
	  "g;x=1/../y",
	  "http://a/b/c/y" },
	{ "http://a/b/c/d;p?q",
	  "g?y/./x",
	  "http://a/b/c/g?y/./x" },
	{ "http://a/b/c/d;p?q",
	  "g?y/../x",
	  "http://a/b/c/g?y/../x" },
	{ "http://a/b/c/d;p?q",
	  "g#s/./x",
	  "http://a/b/c/g#s/./x" },
	{ "http://a/b/c/d;p?q",
	  "g#s/../x",
	  "http://a/b/c/g#s/../x" },
	{ "http://a/b/c/d;p?q",
	  "http:g",
	  "http://a/b/c/g" },
	{ "http://a/b/c/d",
	  "//other/x",
	  "http://other/x" },
	{ "",
	  "x",
	  "x" },
	{ "http://a",
	  "x",
	  "http://a/x" },
	{ "http://a/",
	  "x y",
	  "http://a/x y" },
	{ "http://a/b?q#f",
	  "",
	  "http://a/b?q#f" },
	{ "mailto:x@y",
	  "z",
	  "z" },
	{ "http://a/b/",
	  "../../../c",
	  "http://a/c" },
	{ "https://example.com/a/b/c.html",
	  "https://other.org/z",
	  "https://other.org/z" },
	{ "http://a/b//c/d",
	  "e//f",
	  "http://a/b/c/e/f" },
	{ "http://a/b",
	  "?",
	  "http://a/b" },
	{ "http://a/b?x",
	  "#",
	  "http://a/b?x" },
	{ "file:///a/b",
	  "c",
	  "file:///a/c" },
	{ "http://a/b/c",
	  "  ./d  ",
	  "http://a/b/d  " },
	{ "svn+ssh://h/a/b",
	  "../c",
	  "svn+ssh://h/c" },
	{ "unknown://h/a/b",
	  "../c",
	  "../c" },
	{ "http://a/b/c;p",
	  ";q",
	  "http://a/b/;q" },
	{ "http://a/b/c",
	  "HTTP://B/x",
	  "http://B/x" },
	{ "http://a/b",
	  "http:c",
	  "http://a/c" },
	{ "http://a/b/c",
	  "/x/../y/./z/",
	  "http://a/y/z/" },
	{ "http://a/b/c?q=1",
	  "?r=2",
	  "http://a/b/c?r=2" },
	{ "http://a/b/c#f",
	  "d#g",
	  "http://a/b/d#g" },
	{ "https://h/dir/page",
	  "//cdn.example/x.js",
	  "https://cdn.example/x.js" },
	{ "http://h",
	  "/",
	  "http://h/" },
	{ "http://h/a/b/c",
	  "...",
	  "http://h/a/b/..." },
	{ "http://h/a/b/c",
	  "x/..",
	  "http://h/a/b/" },
	{ "http://h/a/b/c",
	  "x/../",
	  "http://h/a/b/" },
	{ "//h/a",
	  "b",
	  "//h/b" },
	{ "a/b",
	  "c",
	  "a/c" },
	{ "/a/b",
	  "../../c",
	  "c" },
	{ "http://h/a b/c",
	  "d e",
	  "http://h/a b/d e" },
	{ "http://10.0.0.5:8010/x",
	  "http://[::1]/y",
	  "http://[::1]/y" },
	{ "https://example.com/login?next=/a",
	  "/a?token=1#top",
	  "https://example.com/a?token=1#top" },
};

static const struct quote_case quote_cases[] = {
	{ "abc def/ghi",
	  NULL,
	  "abc%20def/ghi" },
	{ "abc def/ghi",
	  "",
	  "abc%20def%2Fghi" },
	{ "a&b=c+d~e_f-g.h",
	  NULL,
	  "a%26b%3Dc%2Bd~e_f-g.h" },
	{ "\303\274/\342\202\254/\360\235\204\236",
	  NULL,
	  "%C3%BC/%E2%82%AC/%F0%9D%84%9E" },
	{ "\303\274/\342\202\254",
	  "/\303\274",
	  "%C3%BC/%E2%82%AC" },
	{ "a:b@c",
	  ":@",
	  "a:b@c" },
	{ "",
	  NULL,
	  "" },
	{ "%41%zz",
	  NULL,
	  "%2541%25zz" },
	{ "\177\001\011",
	  NULL,
	  "%7F%01%09" },
	{ "group/sub group/proj",
	  "",
	  "group%2Fsub%20group%2Fproj" },
	{ "!*'();:@&=+$,/?#[]",
	  NULL,
	  "%21%2A%27%28%29%3B%3A%40%26%3D%2B%24%2C/%3F%23%5B%5D" },
	{ "!*'();:@&=+$,/?#[]",
	  "!*'();:@&=+$,/?#[]",
	  "!*'();:@&=+$,/?#[]" },
};

static const struct quote_case plus_cases[] = {
	{ "a b+c",
	  NULL,
	  "a+b%2Bc" },
	{ "/~user/a b",
	  NULL,
	  "%2F~user%2Fa+b" },
	{ "a b/c d",
	  "/",
	  "a+b/c+d" },
	{ "no-space",
	  NULL,
	  "no-space" },
	{ "  ",
	  NULL,
	  "++" },
	{ "\303\251 \303\250",
	  NULL,
	  "%C3%A9+%C3%A8" },
	{ "a+b",
	  "+",
	  "a+b" },
};

static const struct unquote_case unquote_cases[] = {
	{ "abc%20def",
	  "abc def",
	  "abc def" },
	{ "%E2%82%AC",
	  "\342\202\254",
	  "\342\202\254" },
	{ "%e2%82%ac",
	  "\342\202\254",
	  "\342\202\254" },
	{ "%E2%82",
	  "\357\277\275",
	  "\357\277\275" },
	{ "%zz%4",
	  "%zz%4",
	  "%zz%4" },
	{ "a+b%2Bc",
	  "a+b+c",
	  "a b+c" },
	{ "%C3%BC%FF",
	  "\303\274\357\277\275",
	  "\303\274\357\277\275" },
	{ "\303\274%41",
	  "\303\274A",
	  "\303\274A" },
	{ "100%",
	  "100%",
	  "100%" },
	{ "%",
	  "%",
	  "%" },
	{ "%%41",
	  "%A",
	  "%A" },
	{ "%4",
	  "%4",
	  "%4" },
	{ "%F0%9D%84%9E",
	  "\360\235\204\236",
	  "\360\235\204\236" },
	{ "%ED%A0%80",
	  "\357\277\275\357\277\275\357\277\275",
	  "\357\277\275\357\277\275\357\277\275" },
	{ "%C0%AF",
	  "\357\277\275\357\277\275",
	  "\357\277\275\357\277\275" },
	{ "%E2%82\302\254",
	  "\357\277\275\302\254",
	  "\357\277\275\302\254" },
	{ "plain",
	  "plain",
	  "plain" },
	{ "%2f%2F",
	  "//",
	  "//" },
	{ "%41%",
	  "A%",
	  "A%" },
	{ "a%C3b",
	  "a\357\277\275b",
	  "a\357\277\275b" },
};

static const struct qs_case qs_cases[] = {
	{ "a=1&b=2&a=3",
	  "{\042a\042: [\0421\042, \0423\042], \042b\042: [\0422\042]}",
	  "{\042a\042: [\0421\042, \0423\042], \042b\042: [\0422\042]}",
	  "[[\042a\042, \0421\042], [\042b\042, \0422\042], [\042a\042, \0423\042]]",
	  "[[\042a\042, \0421\042], [\042b\042, \0422\042], [\042a\042, \0423\042]]" },
	{ "a=&b=1&&c",
	  "{\042b\042: [\0421\042]}",
	  "{\042a\042: [\042\042], \042b\042: [\0421\042], \042c\042: [\042\042]}",
	  "[[\042b\042, \0421\042]]",
	  "[[\042a\042, \042\042], [\042b\042, \0421\042], [\042c\042, \042\042]]" },
	{ "a=b=c&d",
	  "{\042a\042: [\042b=c\042]}",
	  "{\042a\042: [\042b=c\042], \042d\042: [\042\042]}",
	  "[[\042a\042, \042b=c\042]]",
	  "[[\042a\042, \042b=c\042], [\042d\042, \042\042]]" },
	{ "x=%E2%82%AC+y&z=%zz",
	  "{\042x\042: [\042\134u20ac y\042], \042z\042: [\042%zz\042]}",
	  "{\042x\042: [\042\134u20ac y\042], \042z\042: [\042%zz\042]}",
	  "[[\042x\042, \042\134u20ac y\042], [\042z\042, \042%zz\042]]",
	  "[[\042x\042, \042\134u20ac y\042], [\042z\042, \042%zz\042]]" },
	{ "",
	  "{}",
	  "{}",
	  "[]",
	  "[]" },
	{ "a",
	  "{}",
	  "{\042a\042: [\042\042]}",
	  "[]",
	  "[[\042a\042, \042\042]]" },
	{ "a;b=1",
	  "{\042a;b\042: [\0421\042]}",
	  "{\042a;b\042: [\0421\042]}",
	  "[[\042a;b\042, \0421\042]]",
	  "[[\042a;b\042, \0421\042]]" },
	{ "=v&k==",
	  "{\042\042: [\042v\042], \042k\042: [\042=\042]}",
	  "{\042\042: [\042v\042], \042k\042: [\042=\042]}",
	  "[[\042\042, \042v\042], [\042k\042, \042=\042]]",
	  "[[\042\042, \042v\042], [\042k\042, \042=\042]]" },
	{ "q=a+b%2Bc&q=",
	  "{\042q\042: [\042a b+c\042]}",
	  "{\042q\042: [\042a b+c\042, \042\042]}",
	  "[[\042q\042, \042a b+c\042]]",
	  "[[\042q\042, \042a b+c\042], [\042q\042, \042\042]]" },
	{ "%3D=%26",
	  "{\042=\042: [\042&\042]}",
	  "{\042=\042: [\042&\042]}",
	  "[[\042=\042, \042&\042]]",
	  "[[\042=\042, \042&\042]]" },
};

/**
 * @brief Shows an optional string the way the expected values do.
 *
 * @param s  String or NULL.
 * @return s, or "<None>".
 */

static const char *show(const char *s)
{
	return s ? s : "<None>";
}

/**
 * @brief Renders both splittings of a URL, its accessors and its rebuilding.
 *
 * @param url  The URL.
 * @return The fields joined by " | ", or the error of the split.
 */

static const char *render(const char *url)
{
	struct sp_url *s = sp_url_split(url), *p;
	const char *port_text;
	int port;

	if (!s) {
		port_text = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();

		return port_text;
	}

	p = sp_url_parse(url);
	port = sp_url_port(s);

	if (sp_err()) {
		port_text = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();
	} else {
		port_text = port < 0 ? "<None>" : sp_fmt("%d", port);
	}

	return sp_join(" | ", sp_strv_of(s->scheme, s->netloc, s->path, s->query, s->fragment,
					 p->path, p->params, show(sp_url_username(s)),
					 show(sp_url_password(s)), show(sp_url_hostname(s)),
					 port_text, sp_url_unsplit(s), sp_url_unparse(p), NULL));
}

/**
 * @brief Splitting, the netloc accessors and the rebuilding, on odd URLs.
 */

static void test_split(void)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(url_cases); i++)
		SP_EXPECT_STR(render(url_cases[i].url), url_cases[i].want);
}

/**
 * @brief Reference resolution: the RFC 3986 examples and the irregular ones.
 */

static void test_join(void)
{
	char *fragment;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(join_cases); i++)
		SP_EXPECT_STR(sp_url_join(join_cases[i].base, join_cases[i].ref),
			      join_cases[i].want);

	SP_EXPECT_STR(sp_url_defrag("http://h/p;x?q#frag", &fragment), "http://h/p;x?q");
	SP_EXPECT_STR(fragment, "frag");
	SP_EXPECT_STR(sp_url_defrag("http://h/p", &fragment), "http://h/p");
	SP_EXPECT_STR(fragment, "");
	SP_EXPECT_STR(sp_url_unsplit(sp_url_split_ex("//h/p#f", "https", false)), "https://h/p#f");
	SP_EXPECT_STR(sp_url_split_ex("h/p#f", " ht\ttps ", false)->path, "h/p#f");
	SP_EXPECT_STR(sp_url_split_ex("h/p#f", " ht\ttps ", false)->scheme, "https");
}

/**
 * @brief Percent-encoding with its safe sets, and both decodings.
 */

static void test_quote(void)
{
	struct sp_bytes raw;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(quote_cases); i++)
		SP_EXPECT_STR(sp_url_quote(quote_cases[i].text, quote_cases[i].safe),
			      quote_cases[i].want);

	for (i = 0; i < SP_ARRAY_LEN(plus_cases); i++)
		SP_EXPECT_STR(sp_url_quote_plus(plus_cases[i].text, plus_cases[i].safe),
			      plus_cases[i].want);

	for (i = 0; i < SP_ARRAY_LEN(unquote_cases); i++) {
		SP_EXPECT_STR(sp_url_unquote(unquote_cases[i].text), unquote_cases[i].want);
		SP_EXPECT_STR(sp_url_unquote_plus(unquote_cases[i].text),
			      unquote_cases[i].want_plus);
	}

	raw = sp_url_unquote_to_bytes("a%00%ffb%4");
	SP_EXPECT_INT(raw.len, 6);
	SP_EXPECT(!memcmp(raw.data, "a\0\377b%4", 6));
	SP_EXPECT_STR(sp_url_quote_bytes((const uint8_t *)"\0\377 /", 4, NULL), "%00%FF%20/");
}

/**
 * @brief Query strings: built from dicts, lists and pairs, parsed with and
 *        without their blank values.
 */

static void test_query(void)
{
	sp_val *mixed = spv_dict_of("q", spv_str("a b&c"), "n", spv_int(5), "f", spv_float(1.5),
				    "t", spv_bool(true), "none", NULL, "u", spv_str("\303\274"),
				    NULL);
	sp_val *lists = spv_dict_of("k", spv_list_of(3, spv_str("a"), spv_str("b c"), spv_int(3)),
				    "e", spv_list(), "s", spv_str("x"), NULL);
	sp_val *pairs = spv_list_of(3, spv_list_of(2, spv_str("a"), spv_str("1")),
				    spv_list_of(2, spv_str("a"), spv_str("2")),
				    spv_list_of(2, spv_str("b c"), spv_str("d/e")));
	size_t i;

	SP_EXPECT_STR(sp_url_encode(mixed, false), "q=a+b%26c&n=5&f=1.5&t=True&none=None&u=%C3%BC");
	SP_EXPECT_STR(sp_url_encode(lists, true), "k=a&k=b+c&k=3&s=x");
	SP_EXPECT_STR(sp_url_encode(lists, false),
		      "k=%5B%27a%27%2C+%27b+c%27%2C+3%5D&e=%5B%5D&s=x");
	SP_EXPECT_STR(sp_url_encode(pairs, false), "a=1&a=2&b+c=d%2Fe");
	SP_EXPECT_STR(sp_url_encode(spv_dict(), true), "");
	SP_EXPECT_STR(sp_url_encode_of("q", "x y", "count", "20", NULL), "q=x+y&count=20");
	SP_EXPECT(!sp_url_encode(spv_str("a=1"), false) && sp_err_is(&TypeError));
	sp_err_clear();

	for (i = 0; i < SP_ARRAY_LEN(qs_cases); i++) {
		SP_EXPECT_STR(sp_json_dumps(sp_url_parse_qs(qs_cases[i].qs, false)),
			      qs_cases[i].dict);
		SP_EXPECT_STR(sp_json_dumps(sp_url_parse_qs(qs_cases[i].qs, true)),
			      qs_cases[i].dict_blank);
		SP_EXPECT_STR(sp_json_dumps(sp_url_parse_qsl(qs_cases[i].qs, false)),
			      qs_cases[i].pairs);
		SP_EXPECT_STR(sp_json_dumps(sp_url_parse_qsl(qs_cases[i].qs, true)),
			      qs_cases[i].pairs_blank);
	}
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_split);
	SP_RUN(test_join);
	SP_RUN(test_quote);
	SP_RUN(test_query);

	return sp_test_report();
}
