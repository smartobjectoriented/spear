/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Offline documentation preflight over doc/source and the architecture
 * contract of doc/design.
 */

#include <tools/design/check_docs.h>

#include <libxml/parser.h>
#include <libxml/tree.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>

/**
 * @brief The illustration, which is not a technical figure.
 */

#define ILLUSTRATION "SPEAR-Architecture-Illustration-01.svg"

/**
 * @brief The file a reference in a page names.
 *
 * @param root    The documentation source directory (doc/source).
 * @param page    The page holding the reference.
 * @param target  The reference: absolute ("/x/y") from root, else relative
 *                to the page's directory.
 * @param suffix  Suffix replacing the target's own; NULL to keep it.
 * @return The path; NULL with a pending ValueError when a suffix cannot be
 *         put on it.
 * @exception ValueError when the target has an empty name.
 */

char *check_docs_target_path(const char *root, const char *page, const char *target,
			     const char *suffix)
{
	char *p;

	if (sp_startswith(target, "/"))
		p = sp_path_div(root, sp_lstrip_chars(target, "/"), NULL);
	else
		p = sp_path_div(sp_path_parent(page), target, NULL);

	return suffix ? sp_path_with_suffix(p, suffix) : p;
}

/**
 * @brief Parses an XML file, as a well-formedness check.
 *
 * @param path  The file.
 * @return The document, to be freed with xmlFreeDoc(); NULL with a pending
 *         ParseError.
 * @exception ParseError with the parser's message.
 */

static xmlDocPtr parse_xml(const char *path)
{
	xmlDocPtr doc = xmlReadFile(path, NULL, XML_PARSE_NONET | XML_PARSE_NOERROR |
					      XML_PARSE_NOWARNING | XML_PARSE_HUGE);
	const xmlError *error;

	if (doc)
		return doc;

	error = xmlGetLastError();

	return static_cast<xmlDocPtr>(sp_raise(&ValueError, "ParseError: %s: %s", path,
			error && error->message ? sp_rstrip(error->message) : "not well-formed"));
}

/**
 * @brief Writes a list of paths as a list of path objects would print.
 *
 * @param paths  The paths.
 * @return "[PosixPath('a'), PosixPath('b')]".
 */

static char *paths_repr(const struct sp_strv *paths)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	sp_buf_addc(buf, '[');

	for (i = 0; i < paths->len; i++)
		sp_buf_addf(buf, "%sPosixPath(%s)", i ? ", " : "", sp_repr(paths->items[i]));

	sp_buf_addc(buf, ']');

	return sp_buf_str(buf);
}

/**
 * @brief Writes a set of strings as a set literal, its items sorted.
 *
 * @param items  The set.
 * @return "{'a', 'b'}", or "set()" when it is empty.
 */

static char *set_repr(const struct sp_set *items)
{
	struct sp_strv *sorted = sp_set_sorted(items);
	struct sp_buf *buf;
	size_t i;

	if (!sorted->len)
		return sp_strdup("set()");

	buf = sp_buf_new();
	sp_buf_addc(buf, '{');

	for (i = 0; i < sorted->len; i++)
		sp_buf_addf(buf, "%s%s", i ? ", " : "", sp_repr(sorted->items[i]));

	sp_buf_addc(buf, '}');

	return sp_buf_str(buf);
}

/**
 * @brief The items in exactly one of two sets.
 *
 * @param a  First set.
 * @param b  Second set.
 * @return The symmetric difference.
 */

static struct sp_set *symmetric_difference(const struct sp_set *a, const struct sp_set *b)
{
	return sp_set_union(sp_set_difference(a, b), sp_set_difference(b, a));
}

/**
 * @brief The target of a reference written "title <target>", or the reference itself.
 *
 * @param item  The reference as written.
 * @return The target.
 */

static char *explicit_target(const char *item)
{
	char *head, *tail;

	if (!sp_contains(item, "<"))
		return sp_strdup(item);

	sp_rpartition(item, "<", &head, &tail);

	return sp_rstrip_chars(tail, ">");
}

/**
 * @brief Whether a line holds one repeated punctuation character, three times at least.
 *
 * @param line  The line.
 * @return true for a heading underline.
 */

static bool underline(const char *line)
{
	size_t i;

	if (!sp_re_fullmatch_p("[=#*~^+-]{3,}", 0, line))
		return false;

	for (i = 1; line[i]; i++) {
		if (line[i] != line[0])
			return false;
	}

	return true;
}

/**
 * @brief Collects the directory paths the overview SVG prints: the text of
 *        its monospaced text elements, "server/" aside.
 *
 * @param node   Element to search from, itself included.
 * @param paths  Receives the texts, in document order; "None" for an
 *               element without leading text.
 */

static void overview_texts(xmlNodePtr node, struct sp_strv *paths)
{
	xmlNodePtr child;

	for (; node; node = node->next) {
		if (node->type != XML_ELEMENT_NODE)
			continue;

		if (sp_streq((const char *)node->name, "text") && node->ns &&
		    sp_streq((const char *)node->ns->href, "http://www.w3.org/2000/svg")) {
			xmlChar *family = xmlGetProp(node, BAD_CAST "font-family");
			struct sp_buf *text = sp_buf_new();
			bool any = false;

			for (child = node->children; child; child = child->next) {
				if (child->type != XML_TEXT_NODE &&
				    child->type != XML_CDATA_SECTION_NODE)
					break;

				sp_buf_add(text, (const char *)child->content);
				any = true;
			}

			if (family && sp_contains((const char *)family, "DejaVu Sans Mono") &&
			    !(any && sp_streq(sp_buf_str(text), "server/")))
				sp_strv_push(paths, any ? sp_buf_str(text) : "None");

			xmlFree(family);
		}

		overview_texts(node->children, paths);
	}
}

/**
 * @brief Whether a directory holds a source file anywhere below it.
 *
 * @param package  The directory.
 * @return true when a C++ source or a shell script is found.
 */

static bool has_sources(const char *package)
{
	struct sp_strv *found;
	size_t i;

	if (!sp_fs_is_dir(package))
		return false;

	found = sp_fs_rglob(package, "*");
	if (!found) {
		sp_err_clear();

		return false;
	}

	for (i = 0; i < found->len; i++) {
		char *suffix = sp_path_suffix(found->items[i]);

		if (sp_fs_is_file(found->items[i]) &&
		    (sp_streq(suffix, ".cpp") || sp_streq(suffix, ".sh")))
			return true;
	}

	return false;
}

/**
 * @brief Program entry: runs every check and prints the summary.
 *
 * @param argc  Argument count (arguments are ignored).
 * @param argv  Arguments.
 * @return 0 when everything resolves; 1 with the problems on stderr, or
 *         when spear-tools generate-diagrams --check fails.
 */

int check_docs_main(int argc, char **argv)
{
	const char *root = sp_path_join(sp_app_root(), "doc", "source", NULL);
	const char *repo = sp_app_root();
	struct sp_strv *pages, *errors = sp_strv_new(), *texts = sp_strv_new();
	struct sp_map *labels = sp_map_new(), *links = sp_map_new();
	struct sp_set *figures = sp_set_new(), *reachable, *expected, *seen = sp_set_new();
	struct sp_strv *owners, *found, *overview_paths;
	struct sp_re *label_re, *ref_re, *image_re;
	sp_val *specs, *architecture = NULL, *spec, *node;
	struct sp_proc_opts opts = { .check = true };
	const char *label, *text;
	xmlDocPtr doc;
	size_t i, j, k;

	label_re = sp_re_compile("^\\.\\. _([^:]+):\\s*$", SP_RE_M);
	ref_re = sp_re_compile(":(ref|doc):`([^`]+)`", 0);
	image_re = sp_re_compile("^\\s*\\.\\. (?:image|figure)::\\s+(\\S+)", SP_RE_M);
	if (!label_re || !ref_re || !image_re)
		goto fail;

	pages = sp_fs_rglob(root, "*.rst");
	if (!pages)
		goto fail;

	sp_path_sort(pages);

	for (i = 0; i < pages->len; i++) {
		struct sp_strv *names;

		text = sp_fs_read_text(pages->items[i]);
		if (!text)
			goto fail;

		sp_strv_push(texts, text);
		names = sp_re_findall(label_re, text);

		for (j = 0; j < names->len; j++) {
			owners = static_cast<struct sp_strv*>(sp_map_get(labels, names->items[j]));

			if (!owners) {
				owners = sp_strv_new();
				sp_map_set(labels, names->items[j], owners);
			}

			sp_strv_push(owners, pages->items[i]);
		}
	}

	SP_MAP_FOREACH(labels, label, owners) {
		if (owners->len > 1)
			sp_strv_push(errors, sp_fmt("duplicate label %s: %s", label,
						    paths_repr(owners)));
	}

	for (i = 0; i < pages->len; i++) {
		const char *page = pages->items[i];
		char *name = sp_path_name(page), *resolved;
		struct sp_vec *matches;
		struct sp_strv *lines;

		text = texts->items[i];
		matches = sp_re_finditer(ref_re, text);

		for (j = 0; j < matches->len; j++) {
			const struct sp_match *m = static_cast<const struct sp_match*>(matches->items[j]);
			const char *typ = sp_match_group(m, 1);
			char *target = explicit_target(sp_match_group(m, 2)), *p;

			if (sp_streq(typ, "ref") && !sp_map_has(labels, target))
				sp_strv_push(errors, sp_fmt("%s: unresolved label %s", name, target));

			if (sp_streq(typ, "doc")) {
				p = check_docs_target_path(root, page, target, ".rst");
				if (!p)
					goto fail;

				if (!sp_fs_is_file(p))
					sp_strv_push(errors, sp_fmt("%s: unresolved doc %s", name,
								    target));
			}
		}

		found = sp_re_findall(image_re, text);

		for (j = 0; j < found->len; j++) {
			char *p = check_docs_target_path(root, page, found->items[j], NULL);
			char *fname = sp_path_name(p);

			if (!sp_fs_is_file(p)) {
				sp_strv_push(errors, sp_fmt("%s: missing figure %s", name,
							    found->items[j]));
			} else if (sp_streq(sp_path_suffix(p), ".svg")) {
				doc = parse_xml(p);
				if (!doc)
					goto fail;

				xmlFreeDoc(doc);

				if (sp_startswith(fname, "SPEAR-") && !sp_streq(fname, ILLUSTRATION))
					sp_set_add(figures, fname);
			}
		}

		lines = sp_splitlines(text, false);
		resolved = sp_path_resolve(page, false);
		if (!resolved)
			goto fail;

		for (j = 0; j < lines->len; j++) {
			const char *line = lines->items[j];

			if (sp_streq(sp_strip(line), ".. toctree::")) {
				for (k = j + 1; k < lines->len; k++) {
					const char *child = lines->items[k];
					char *item, *target, *p;
					struct sp_set *edges;

					if (sp_empty(sp_strip(child)))
						continue;

					if (!sp_startswith(child, "   "))
						break;

					item = sp_strip(child);
					if (sp_startswith(item, ":"))
						continue;

					target = explicit_target(item);
					if (sp_contains(target, "://"))
						continue;

					p = check_docs_target_path(root, page, target, ".rst");
					if (!p)
						goto fail;

					p = sp_path_resolve(p, false);
					if (!p)
						goto fail;

					if (!sp_fs_is_file(p))
						sp_strv_push(errors,
							     sp_fmt("%s: unresolved toctree entry %s",
								    name, target));

					edges = static_cast<struct sp_set*>(sp_map_get(links, resolved));
					if (!edges) {
						edges = sp_set_new();
						sp_map_set(links, resolved, edges);
					}

					sp_set_add(edges, p);
				}
			}

			if (j && underline(line)) {
				const char *prev = lines->items[j - 1];

				if (!sp_empty(sp_strip(prev)) && !sp_startswith(prev, " ") &&
				    !sp_startswith(prev, ".") && !sp_startswith(prev, "|") &&
				    !sp_re_fullmatch_p("[=#*~^+-]+", 0, prev) &&
				    sp_cplen(line) < sp_cplen(prev))
					sp_strv_push(errors, sp_fmt("%s:%zu: short heading underline",
								    name, j + 1));
			}
		}
	}

	reachable = sp_set_new();
	text = sp_path_resolve(sp_path_join(root, "index.rst", NULL), false);
	if (!text)
		goto fail;

	sp_set_add(reachable, text);

	for (;;) {
		struct sp_set *grown = sp_set_copy(reachable);
		struct sp_strv *parents = sp_set_items(reachable);

		for (i = 0; i < parents->len; i++) {
			struct sp_set *edges = static_cast<struct sp_set*>(sp_map_get(links, parents->items[i]));

			if (edges)
				sp_set_update(grown, edges);
		}

		if (sp_set_eq(grown, reachable))
			break;

		reachable = grown;
	}

	for (i = 0; i < pages->len; i++) {
		char *resolved = sp_path_resolve(pages->items[i], false);

		if (!resolved)
			goto fail;

		if (!sp_set_has(reachable, resolved) && !sp_contains(texts->items[i], ":orphan:"))
			sp_strv_push(errors, sp_fmt("not in toctree: %s",
						    sp_path_relative_to(pages->items[i], root)));
	}

	expected = sp_set_new();
	found = sp_fs_glob(sp_path_join(root, "img", NULL), "SPEAR-*.svg");
	if (!found)
		goto fail;

	for (i = 0; i < found->len; i++) {
		char *fname = sp_path_name(found->items[i]);

		if (!sp_streq(fname, ILLUSTRATION))
			sp_set_add(expected, fname);
	}

	if (!sp_set_eq(expected, figures))
		sp_strv_push(errors, sp_fmt("figure coverage mismatch: %s",
					    set_repr(symmetric_difference(expected, figures))));

	/*
	 * The package map is an executable architecture contract, not an
	 * illustration that can silently drift away from the checkout.
	 */

	text = sp_fs_read_text(sp_path_join(repo, "doc", "design", "diagrams.json", NULL));
	if (!text)
		goto fail;

	specs = sp_json_loads(text);
	if (!specs)
		goto fail;

	SPV_LIST_FOREACH(specs, spec) {
		if (sp_streq(spv_as_str(spv_at(spec, 0)), "Source_architecture")) {
			architecture = spec;
			break;
		}
	}

	if (!architecture) {
		sp_raise(&StopIteration, "%s", "");
		goto fail;
	}

	SPV_LIST_FOREACH(spv_at(architecture, 3), node) {
		const char *path = spv_as_str(spv_at(node, 4));
		char *package;

		/* A server path names its code under src/ or, for its scripts, the server/ tree. */

		if (!sp_startswith(path, "server/"))
			package = sp_path_div(repo, "src", "client", path, NULL);
		else if (sp_fs_is_dir(sp_path_div(repo, "src", path, NULL)))
			package = sp_path_div(repo, "src", path, NULL);
		else
			package = sp_path_div(repo, path, NULL);

		if (sp_set_has(seen, path))
			sp_strv_push(errors, sp_fmt("duplicate architecture directory: %s", path));

		sp_set_add(seen, path);

		if (!has_sources(package))
			sp_strv_push(errors, sp_fmt("missing or empty architecture directory: %s",
						    path));
	}

	doc = parse_xml(sp_path_join(repo, "doc", "design", "architecture_overview.svg", NULL));
	if (!doc)
		goto fail;

	overview_paths = sp_strv_new();
	overview_texts(xmlDocGetRootElement(doc), overview_paths);
	xmlFreeDoc(doc);

	{
		struct sp_set *overview = sp_set_from_strv(overview_paths);

		if (overview_paths->len != sp_set_len(overview) || !sp_set_eq(overview, seen))
			sp_strv_push(errors, sp_cat("overview/package map directory mismatch: ",
						    set_repr(symmetric_difference(overview, seen)),
						    NULL));
	}

	printf("Source architecture: %zu functional blocks checked.\n", sp_set_len(seen));
	fflush(stdout);

	if (!sp_proc_run(sp_strv_of(sp_app_program("spear-tools"), "generate-diagrams", "--check", NULL),
			 &opts))
		goto fail;

	if (errors->len) {
		fprintf(stderr, "%s\n", sp_join("\n", errors));

		return 1;
	}

	printf("Offline preflight: %zu pages, %zu labels, %zu technical figures; all explicit "
	       "references and toctree entries resolve.\n", pages->len, sp_map_len(labels),
	       sp_set_len(figures));

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
