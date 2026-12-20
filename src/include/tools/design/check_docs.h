/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Offline documentation preflight; not a substitute for sphinx-build -W.
 *
 * Checks doc/source: labels defined once, every :ref: and :doc: resolving,
 * figures present and well-formed, toctree entries existing and every page
 * reachable from index.rst, heading underlines long enough, every technical
 * figure used. It then holds the package map of diagrams.json and the
 * overview SVG to the checkout, and runs spearka-tools generate-diagrams --check.
 */

#ifndef DOC_DESIGN_CHECK_DOCS_H
#define DOC_DESIGN_CHECK_DOCS_H

#include <common/sp.h>

class CheckDocs;

/**
 * @brief Offline documentation preflight.
 */

class CheckDocs {
public:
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

	static char *target_path(const char *root, const char *page, const char *target,
				 const char *suffix);

	/**
	 * @brief Program entry: runs every check and prints the summary.
	 *
	 * @param argc  Argument count (arguments are ignored).
	 * @param argv  Arguments.
	 * @return 0 when everything resolves; 1 with the problems on stderr, or
	 *         when spearka-tools generate-diagrams --check fails.
	 */

	static int main(int argc, char **argv);
};

#endif
