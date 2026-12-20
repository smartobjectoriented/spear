/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Selects the normative documents an image may carry, from what they declare.
 *
 * The store already records, per document, what a build needs to know:
 *
 *     source_origin      PUBLIC | LICENSED_STANDARD
 *     raw_pdf_retained   whether the original document itself is kept beside
 *                        the extracted corpus
 *
 * So the choice is read, never hand-maintained. A list of "the public ones"
 * kept in this repository would have to name a customer's standard in order
 * to exclude it, would go stale the first time a document is ingested, and
 * would put the whole decision one forgotten edit away from shipping a
 * licensed PDF.
 *
 *     spearka-tools stage-standards --profile public   OUT
 *     spearka-tools stage-standards --profile reds     OUT
 *     spearka-tools stage-standards --profile private  OUT
 *
 * `public` and `reds` take only what declares itself PUBLIC. `private` takes
 * everything, and says plainly what that means.
 *
 * The active binding travels only if the document it names travelled: a
 * binding pointing at an absent store is worse than none, because the
 * session opens looking bound and answers from nothing. Its fingerprints are
 * not rewritten -- a fabricated binding is exactly the kind of thing that
 * fails quietly later.
 */

#ifndef SCRIPTS_DOCKER_STAGE_STANDARDS_H
#define SCRIPTS_DOCKER_STAGE_STANDARDS_H

#include <common/sp.h>

/**
 * @brief Origin of a document anyone may redistribute.
 */

#define STAGE_STANDARDS_PUBLIC "PUBLIC"

/**
 * @brief Origin of a licensed standard; also assumed when none is declared.
 */

#define STAGE_STANDARDS_LICENSED "LICENSED_STANDARD"

/**
 * @brief One ingested document of the store.
 */

struct stage_standards_document {
	const char *path; /**< Its directory, <store>/<standard_id>/<revision>. */
	sp_val *body;     /**< Its parsed manifest.json. */
};

/**
 * @brief Every ingested document, in path order.
 *
 * A manifest that cannot be read or parsed is reported on stderr and skipped.
 *
 * @param root  The normative store.
 * @return Vector of struct stage_standards_document *; NULL with a pending
 *         error when the store cannot be listed.
 * @exception OSError when the store cannot be listed.
 */

Vec *stage_standards_documents(const char *root);

/**
 * @brief Program entry: stages the documents a profile admits into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: --profile public|reds|private [--store DIR] OUT.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_standards_main(int argc, char **argv);

#endif
