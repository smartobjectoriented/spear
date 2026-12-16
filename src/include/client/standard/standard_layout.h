/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Derived page geometry for a standard, kept beside the canonical corpus.
 *
 * Canonical text stays on the layout-preserving text extraction; geometry is
 * recorded as a separate derived artifact instead of rebuilding canonical
 * units around coordinates. Citation identity therefore stays a property of
 * the text corpus, while a later geometry-aware pass can reconstruct table
 * structure from the same locally extracted PDF. The artifact carries no
 * semantics: no cells, no fields, no bit positions.
 */

#ifndef STANDARD_STANDARD_LAYOUT_H
#define STANDARD_STANDARD_LAYOUT_H

#include <common/sp.h>

#define STANDARD_LAYOUT_LAYOUT_ARTIFACT_VERSION 1
#define STANDARD_LAYOUT_LAYOUT_EXTRACTOR_VERSION "poppler-tsv-v1"

/** Raised on a PDF or a layout artifact that cannot be used. Derives from RuntimeError. */

SP_EXC_DECLARE(StandardLayoutError);

/**
 * @brief Extracts word-level geometry for every page, from a local Poppler run.
 *
 * @param pdf_path    PDF to read; a leading "~" is expanded.
 * @param pdf_sha256  Hash of that PDF, recorded in the artifact.
 * @return The artifact, a dict: schema_version, artifact_version,
 *         layout_extractor_version, source_pdf_sha256, page_count, word_count,
 *         pages, layout_fingerprint. Each page holds its number, its size
 *         box and its blocks of lines of words. NULL with a pending error on
 *         failure.
 * @exception StandardLayoutError when the path is not a regular local file,
 *            the extractor is unavailable or fails, or its output is
 *            malformed or holds no page.
 */

sp_val *standard_layout_extract_layout(const char *pdf_path, const char *pdf_sha256);

/**
 * @brief Fails closed on an artifact that is malformed or from another PDF.
 *
 * @param artifact    Value read back from a stored artifact.
 * @param pdf_sha256  Hash the artifact must belong to; NULL skips that check.
 * @return The artifact itself; NULL with a pending error on failure.
 * @exception StandardLayoutError when the artifact is not a dict, its version
 *            is unsupported, a page, block, line, word or box is malformed,
 *            it belongs to another PDF or its fingerprint does not match.
 */

sp_val *standard_layout_validate_layout(sp_val *artifact, const char *pdf_sha256);

/**
 * @brief Serializes an artifact the way it is stored.
 *
 * @param artifact  Artifact to serialize.
 * @return Its canonical JSON bytes; data is NULL with a pending error on
 *         failure.
 * @exception ValueError when the artifact holds a NaN or an infinity.
 */

struct sp_bytes standard_layout_layout_bytes(const sp_val *artifact);

#endif
