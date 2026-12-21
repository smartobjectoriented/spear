/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Offline documentation preflight over doc/source and the architecture
 * contract of doc/design.
 */

#include <tools/design/check_docs.h>
#include <tools/design/generate_diagrams.h>

#include <libxml/parser.h>
#include <libxml/tree.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>

/**
 * @brief The illustration, which is not a technical figure.
 */

#define ILLUSTRATION "SPEARKA-Architecture-Illustration-01.svg"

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

char *CheckDocs::target_path(const char *root, const char *page, const char *target,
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

static char *paths_repr(const Strv *paths)
{
	Buf *buf = Buf::create();
	size_t i;

	buf->addc('[');

	for (i = 0; i < paths->len; i++)
		buf->addf("%sPosixPath(%s)", i ? ", " : "", sp_repr(paths->items[i]));

	buf->addc(']');

	return buf->str();
}

/**
 * @brief Writes a set of strings as a set literal, its items sorted.
 *
 * @param items  The set.
 * @return "{'a', 'b'}", or "set()" when it is empty.
 */

static char *set_repr(const Set *items)
{
	Strv *sorted = items->sorted();
	Buf *buf;
	size_t i;

	if (!sorted->len)
		return sp_strdup("set()");

	buf = Buf::create();
	buf->addc('{');

	for (i = 0; i < sorted->len; i++)
		buf->addf("%s%s", i ? ", " : "", sp_repr(sorted->items[i]));

	buf->addc('}');

	return buf->str();
}

/**
 * @brief The items in exactly one of two sets.
 *
 * @param a  First set.
 * @param b  Second set.
 * @return The symmetric difference.
 */

static Set *symmetric_difference(const Set *a, const Set *b)
{
	return a->difference(b)->union_(b->difference(a));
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

	if (!Re::fullmatch_p("[=#*~^+-]{3,}", 0, line))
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

static void overview_texts(xmlNodePtr node, Strv *paths)
{
	xmlNodePtr child;

	for (; node; node = node->next) {
		if (node->type != XML_ELEMENT_NODE)
			continue;

		if (sp_streq((const char *)node->name, "text") && node->ns &&
		    sp_streq((const char *)node->ns->href, "http://www.w3.org/2000/svg")) {
			xmlChar *family = xmlGetProp(node, BAD_CAST "font-family");
			Buf *text = Buf::create();
			bool any = false;

			for (child = node->children; child; child = child->next) {
				if (child->type != XML_TEXT_NODE &&
				    child->type != XML_CDATA_SECTION_NODE)
					break;

				text->add((const char *)child->content);
				any = true;
			}

			if (family && sp_contains((const char *)family, "DejaVu Sans Mono") &&
			    !(any && sp_streq(text->str(), "server/")))
				paths->push(any ? text->str() : "None");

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
	Strv *found;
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
 *         when spearka-tools generate-diagrams --check fails.
 */

int CheckDocs::main(int argc, char **argv)
{
	const char *root = sp_path_join(sp_app_root(), "doc", "source", NULL);
	const char *repo = sp_app_root();
	Strv *pages, *errors = Strv::create(), *texts = Strv::create();
	Map *labels = Map::create(), *links = Map::create();
	Set *figures = Set::create(), *reachable, *expected, *seen = Set::create();
	Strv *owners, *found, *overview_paths;
	Re *label_re, *ref_re, *image_re;
	sp_val *specs, *architecture = NULL, *spec, *node;
	const char *label, *text;
	xmlDocPtr doc;
	size_t i, j, k;

	if (sp_app_help(argc, argv,
			"\n"
			"Offline documentation preflight: references, toctrees, figures, the\n"
			"source architecture and the diagrams."))
		return 0;

	label_re = Re::compile("^\\.\\. _([^:]+):\\s*$", SP_RE_M);
	ref_re = Re::compile(":(ref|doc):`([^`]+)`", 0);
	image_re = Re::compile("^\\s*\\.\\. (?:image|figure)::\\s+(\\S+)", SP_RE_M);
	if (!label_re || !ref_re || !image_re)
		goto fail;

	pages = sp_fs_rglob(root, "*.rst");
	if (!pages)
		goto fail;

	sp_path_sort(pages);

	for (i = 0; i < pages->len; i++) {
		Strv *names;

		text = sp_fs_read_text(pages->items[i]);
		if (!text)
			goto fail;

		texts->push(text);
		names = Re::findall(label_re, text);

		for (j = 0; j < names->len; j++) {
			owners = static_cast<Strv*>(labels->get(names->items[j]));

			if (!owners) {
				owners = Strv::create();
				labels->set(names->items[j], owners);
			}

			owners->push(pages->items[i]);
		}
	}

	SP_MAP_FOREACH(labels, label, owners) {
		if (owners->len > 1)
			errors->push(sp_fmt("duplicate label %s: %s", label,
						    paths_repr(owners)));
	}

	for (i = 0; i < pages->len; i++) {
		const char *page = pages->items[i];
		char *name = sp_path_name(page), *resolved;
		Vec *matches;
		Strv *lines;

		text = texts->items[i];
		matches = Re::finditer(ref_re, text);

		for (j = 0; j < matches->len; j++) {
			const Match *m = static_cast<const Match*>(matches->items[j]);
			const char *typ = Match::group(m, 1);
			char *target = explicit_target(Match::group(m, 2)), *p;

			if (sp_streq(typ, "ref") && !labels->has(target))
				errors->push(sp_fmt("%s: unresolved label %s", name, target));

			if (sp_streq(typ, "doc")) {
				p = CheckDocs::target_path(root, page, target, ".rst");
				if (!p)
					goto fail;

				if (!sp_fs_is_file(p))
					errors->push(sp_fmt("%s: unresolved doc %s", name,
								    target));
			}
		}

		found = Re::findall(image_re, text);

		for (j = 0; j < found->len; j++) {
			char *p = CheckDocs::target_path(root, page, found->items[j], NULL);
			char *fname = sp_path_name(p);

			if (!sp_fs_is_file(p)) {
				errors->push(sp_fmt("%s: missing figure %s", name,
							    found->items[j]));
			} else if (sp_streq(sp_path_suffix(p), ".svg")) {
				doc = parse_xml(p);
				if (!doc)
					goto fail;

				xmlFreeDoc(doc);

				if (sp_startswith(fname, "SPEARKA-") && !sp_streq(fname, ILLUSTRATION))
					Set::add(figures, fname);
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
					Set *edges;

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

					p = CheckDocs::target_path(root, page, target, ".rst");
					if (!p)
						goto fail;

					p = sp_path_resolve(p, false);
					if (!p)
						goto fail;

					if (!sp_fs_is_file(p))
						errors->push(
							     sp_fmt("%s: unresolved toctree entry %s",
								    name, target));

					edges = static_cast<Set*>(links->get(resolved));
					if (!edges) {
						edges = Set::create();
						links->set(resolved, edges);
					}

					Set::add(edges, p);
				}
			}

			if (j && underline(line)) {
				const char *prev = lines->items[j - 1];

				if (!sp_empty(sp_strip(prev)) && !sp_startswith(prev, " ") &&
				    !sp_startswith(prev, ".") && !sp_startswith(prev, "|") &&
				    !Re::fullmatch_p("[=#*~^+-]+", 0, prev) &&
				    sp_cplen(line) < sp_cplen(prev))
					errors->push(sp_fmt("%s:%zu: short heading underline",
								    name, j + 1));
			}
		}
	}

	reachable = Set::create();
	text = sp_path_resolve(sp_path_join(root, "index.rst", NULL), false);
	if (!text)
		goto fail;

	Set::add(reachable, text);

	for (;;) {
		Set *grown = reachable->copy();
		Strv *parents = Set::items(reachable);

		for (i = 0; i < parents->len; i++) {
			Set *edges = static_cast<Set*>(links->get(parents->items[i]));

			if (edges)
				grown->update(edges);
		}

		if (grown->eq(reachable))
			break;

		reachable = grown;
	}

	for (i = 0; i < pages->len; i++) {
		char *resolved = sp_path_resolve(pages->items[i], false);

		if (!resolved)
			goto fail;

		if (!Set::has(reachable, resolved) && !sp_contains(texts->items[i], ":orphan:"))
			errors->push(sp_fmt("not in toctree: %s",
						    sp_path_relative_to(pages->items[i], root)));
	}

	expected = Set::create();
	found = sp_fs_glob(sp_path_join(root, "img", NULL), "SPEARKA-*.svg");
	if (!found)
		goto fail;

	for (i = 0; i < found->len; i++) {
		char *fname = sp_path_name(found->items[i]);

		if (!sp_streq(fname, ILLUSTRATION))
			Set::add(expected, fname);
	}

	if (!expected->eq(figures))
		errors->push(sp_fmt("figure coverage mismatch: %s",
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

		if (Set::has(seen, path))
			errors->push(sp_fmt("duplicate architecture directory: %s", path));

		Set::add(seen, path);

		if (!has_sources(package))
			errors->push(sp_fmt("missing or empty architecture directory: %s",
						    path));
	}

	doc = parse_xml(sp_path_join(repo, "doc", "design", "architecture_overview.svg", NULL));
	if (!doc)
		goto fail;

	overview_paths = Strv::create();
	overview_texts(xmlDocGetRootElement(doc), overview_paths);
	xmlFreeDoc(doc);

	{
		Set *overview = Set::from_strv(overview_paths);

		if (overview_paths->len != Set::len(overview) || !overview->eq(seen))
			errors->push(sp_cat("overview/package map directory mismatch: ",
						    set_repr(symmetric_difference(overview, seen)),
						    NULL));
	}

	printf("Source architecture: %zu functional blocks checked.\n", Set::len(seen));
	fflush(stdout);

	{
		const char *check[] = { "spearka-tools generate-diagrams", "--check", NULL };

		/* It reports its own findings. */

		if (GenerateDiagrams::main(2, const_cast<char **>(check)) != 0) {
			sp_err_clear();

			return 1;
		}
	}

	if (errors->len) {
		fprintf(stderr, "%s\n", sp_join("\n", errors));

		return 1;
	}

	printf("Offline preflight: %zu pages, %zu labels, %zu technical figures; all explicit "
	       "references and toctree entries resolve.\n", pages->len, Map::get_len(labels),
	       Set::len(figures));

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
