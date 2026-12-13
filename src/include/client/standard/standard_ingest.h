/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only deterministic PDF ingestion into a canonical standard corpus.
 *
 * Segmentation runs in three passes. A document pass finds the repeated page
 * furniture and the front matter, because neither can be recognised from a
 * single line. A page pass groups lines into blocks and measures their column
 * geometry. A document-order pass then decides which blocks are genuine
 * clause headings, using the clause number's syntax, the hierarchy it would
 * continue and the layout the block sits in, never the bare fact that a line
 * begins with a digit.
 */

#ifndef STANDARD_STANDARD_INGEST_H
#define STANDARD_STANDARD_INGEST_H

#include <common/sp.h>
#include <client/standard/standard_progress.h>

struct standard_document_unit;
struct standard_ingestion_manifest;
struct standard_store;

/**
 * Version 3 recognises clause numbers carrying a part letter (A2.2.5) in
 * documents numbered that way. A document numbered with digits only is
 * extracted exactly as by version 2.
 */

#define STANDARD_INGEST_EXTRACTOR_VERSION "poppler-structure-v3"

/** Warning carried by a unit that merged several labelled paragraphs. */

#define STANDARD_INGEST_COARSE_UNIT_WARNING "unit merges more than one labelled paragraph"

/**
 * Regular expression of a line that opens with a digits-only clause number
 * and a title; group 1 is the number, group 2 the title. Matching it makes a
 * line a heading candidate only.
 */

#define STANDARD_INGEST_NUMBERED "^(\\d+(?:\\.\\d+)*)\\s+(\\S.*)$"

/** Regular expression of a line that opens an annex. Compile it case-insensitive. */

#define STANDARD_INGEST_ANNEX "^\\s*(?:annex|appendix)\\s+[A-Z0-9]+\\b"

/** Raised when a PDF cannot be turned into a corpus. Derives from RuntimeError. */

SP_EXC_DECLARE(StandardIngestionError);

/**
 * @brief Extracts the layout-preserving text of every page of a PDF.
 *
 * Runs the pdfinfo and pdftotext programs. The page list always has as many
 * entries as the PDF's metadata announces: missing boundaries are filled with
 * empty pages and extra ones dropped, each with a warning.
 *
 * @param path      PDF to read; a leading "~" is expanded.
 * @param pages     Receives the text of each page.
 * @param warnings  Receives the extraction warnings, one per anomaly and per
 *                  page without text.
 * @return 0, or -1 with a pending error.
 * @exception StandardIngestionError when the path is not a regular local
 *            file, the extractor is unavailable or fails, the page count is
 *            unknown or no page holds text.
 */

int standard_ingest_extract_pdf_pages(const char *path, struct sp_strv **pages,
				      struct sp_strv **warnings);

/**
 * @brief Segments page texts into the canonical units of a corpus.
 *
 * The numbering scheme, digits only or a part letter first, is decided once
 * for the whole document before any heading is read.
 *
 * @param pages              Text of each page, in order.
 * @param standard_id        Standard being ingested.
 * @param revision           Revision of that standard.
 * @param pdf_sha256         Hash of the source PDF.
 * @param extractor_version  Version recorded in each unit; NULL means
 *                           STANDARD_INGEST_EXTRACTOR_VERSION.
 * @param progress           Progress callback, or NULL.
 * @param progress_ctx       Context of the callback.
 * @return The units in reading order (struct standard_document_unit *); NULL
 *         with a pending error on failure.
 * @exception StandardSchemaError when a unit cannot be built, e.g. on a
 *            malformed PDF hash.
 */

struct sp_vec *standard_ingest_canonical_units(const struct sp_strv *pages,
					       const char *standard_id, const char *revision,
					       const char *pdf_sha256,
					       const char *extractor_version,
					       standard_progress_fn progress, void *progress_ctx);

/**
 * @brief Aggregates metadata-only evidence about how a corpus was segmented.
 *
 * Order-dependent measures need reading order. A schema-2 unit records its
 * position; for an older corpus only page-then-id order is available, so
 * those measures are approximate and reading_order_recoverable is false.
 *
 * @param units  Units of one corpus (struct standard_document_unit *).
 * @return A dict of counts and versions, from "extractor_version" to
 *         "content_type_counts"; heading_units is None when reading order is
 *         not recoverable.
 */

sp_val *standard_ingest_extraction_diagnostics(const struct sp_vec *units);

/**
 * @brief Checks detected clause headings against the document's contents table.
 *
 * The contents table names each clause and the page it opens on. Comparing
 * the two is the one check on extraction that does not consult the extractor.
 *
 * @param units  Units of one corpus (struct standard_document_unit *).
 * @return A dict: contents_entries_with_a_page, headings_detected,
 *         clauses_in_both, printed_page_offset, page_agreement,
 *         page_disagreement, agreement_rate, advertised_not_detected,
 *         detected_not_advertised, disagreements.
 */

sp_val *standard_ingest_verify_against_contents(const struct sp_vec *units);

/**
 * @brief Builds the ingestion manifest of freshly extracted units.
 *
 * @param units                Units of the corpus (struct standard_document_unit *).
 * @param standard_id          Standard being ingested.
 * @param revision             Revision of that standard.
 * @param pdf_sha256           Hash of the source PDF.
 * @param filename             Name of the source file, without its directory.
 * @param page_count           Number of pages extracted.
 * @param warnings             Extraction warnings to record.
 * @param source_origin        Origin class of the document.
 * @param retain_pdf           Whether the store keeps the raw PDF.
 * @param ingestion_timestamp  Timestamp to record; NULL or "" means now, UTC,
 *                             to the second.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError when the manifest would describe an empty
 *            document or carry a malformed hash.
 */

struct standard_ingestion_manifest *standard_ingest_build_manifest(
	const struct sp_vec *units, const char *standard_id, const char *revision,
	const char *pdf_sha256, const char *filename, int64_t page_count,
	const struct sp_strv *warnings, const char *source_origin, bool retain_pdf,
	const char *ingestion_timestamp);

/** Options of standard_ingest_extract_corpus(). */

struct standard_ingest_extract_corpus_opts {
	bool retain_pdf;
	const char *source_origin;		/**< NULL means "LICENSED_STANDARD" */
	const char *ingestion_timestamp;	/**< NULL or "" means now */
	standard_progress_fn progress;		/**< NULL reports nothing */
	void *progress_ctx;
};

/** What standard_ingest_extract_corpus() returns. */

struct standard_ingest_extract_corpus_result {
	struct standard_ingestion_manifest *manifest;
	struct sp_vec *units;		/**< struct standard_document_unit * */
	struct sp_bytes pdf_bytes;	/**< the source PDF as read */
};

/**
 * @brief Extracts a corpus without deciding where, or whether, it is stored.
 *
 * @param pdf_path     PDF to read; a leading "~" is expanded.
 * @param standard_id  Standard being ingested.
 * @param revision     Revision of that standard.
 * @param opts         Options; NULL means the defaults.
 * @return Manifest, units and PDF bytes; NULL with a pending error on failure.
 * @exception StandardIngestionError when the path is not a regular local
 *            file, extraction fails or produces no canonical unit.
 * @exception StandardSchemaError when a unit or the manifest cannot be built.
 */

struct standard_ingest_extract_corpus_result *standard_ingest_extract_corpus(
	const char *pdf_path, const char *standard_id, const char *revision,
	const struct standard_ingest_extract_corpus_opts *opts);

/**
 * @brief Compares two extractions of one document, metadata only.
 *
 * Never returns any normative text.
 *
 * @param old        Units of the active corpus (struct standard_document_unit *).
 * @param candidate  Units of the candidate corpus.
 * @return A dict: "old" and "candidate" diagnostics, then retained, removed
 *         and added counts under "source_ids" and "unit_text".
 */

sp_val *standard_ingest_compare_extractions(const struct sp_vec *old,
					    const struct sp_vec *candidate);

/** Options of standard_ingest_ingest_candidate(). */

struct standard_ingest_ingest_candidate_opts {
	bool with_layout;			/**< also extract the layout artifact */
	const char *source_origin;		/**< NULL or "" takes the active corpus's */
	const char *ingestion_timestamp;	/**< NULL or "" means now */
};

/**
 * @brief Re-extracts into an isolated candidate corpus; nothing becomes active.
 *
 * The candidate is the same PDF, so the same document: it takes the active
 * corpus's origin unless told otherwise.
 *
 * @param store        Store holding the active corpus.
 * @param pdf_path     PDF to read; must be the one the active corpus came from.
 * @param standard_id  Standard to re-extract.
 * @param revision     Revision of that standard.
 * @param opts         Options; NULL means the defaults.
 * @param diagnostics  Receives the diagnostics stored with the candidate, a
 *                     dict whose "comparison" key compares it with the
 *                     active corpus. May be NULL.
 * @return The candidate's identifier; NULL with a pending error on failure.
 * @exception StandardCollisionError when the PDF differs from the active
 *            corpus's source.
 * @exception StandardIngestionError when extraction fails.
 * @exception StandardLayoutError when layout extraction fails.
 * @exception FileNotFoundError when the revision has no active corpus.
 */

const char *standard_ingest_ingest_candidate(
	struct standard_store *store, const char *pdf_path, const char *standard_id,
	const char *revision, const struct standard_ingest_ingest_candidate_opts *opts,
	sp_val **diagnostics);

/** Options of standard_ingest_ingest_pdf(). */

struct standard_ingest_ingest_pdf_opts {
	bool retain_pdf;			/**< keep the raw PDF in the store */
	const char *source_origin;		/**< NULL means "LICENSED_STANDARD" */
	const char *ingestion_timestamp;	/**< NULL or "" means now */
	standard_progress_fn progress;		/**< NULL reports nothing */
	void *progress_ctx;
};

/**
 * @brief Ingests a PDF as a revision of a standard and stores its corpus.
 *
 * A revision label that already exists with a different source PDF is
 * rejected before any content is parsed. Ingesting the identical PDF again
 * returns the manifest stored the first time.
 *
 * @param store        Store to write to.
 * @param pdf_path     PDF to read; a leading "~" is expanded.
 * @param standard_id  Standard being ingested.
 * @param revision     Revision of that standard.
 * @param opts         Options; NULL means the defaults.
 * @return The stored manifest; NULL with a pending error on failure.
 * @exception StandardIngestionError when the path is not a regular local
 *            file or extraction fails.
 * @exception StandardCollisionError when the revision exists with another PDF.
 */

struct standard_ingestion_manifest *standard_ingest_ingest_pdf(
	struct standard_store *store, const char *pdf_path, const char *standard_id,
	const char *revision, const struct standard_ingest_ingest_pdf_opts *opts);

#endif
