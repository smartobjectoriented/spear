/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the binary_extensions module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/binary_extensions.h>
#include <common/sp_test.h>

/**
 * @brief Extension tests of binary, opaque document and PDF paths.
 */

static void test_binary_extensions(void)
{
	SP_EXPECT(binary_extensions_has_binary_extension("a/b.PNG"));
	SP_EXPECT(!binary_extensions_has_opaque_document_extension("a/b.PNG"));
	SP_EXPECT(!binary_extensions_is_pdf_path("a/b.PNG"));
	SP_EXPECT(!binary_extensions_has_binary_extension("noext"));
	SP_EXPECT(!binary_extensions_has_opaque_document_extension("noext"));
	SP_EXPECT(!binary_extensions_is_pdf_path("noext"));
	SP_EXPECT(binary_extensions_has_binary_extension("x.tar.gz"));
	SP_EXPECT(!binary_extensions_has_opaque_document_extension("x.tar.gz"));
	SP_EXPECT(!binary_extensions_is_pdf_path("x.tar.gz"));
	SP_EXPECT(binary_extensions_has_binary_extension("doc.DOCX"));
	SP_EXPECT(binary_extensions_has_opaque_document_extension("doc.DOCX"));
	SP_EXPECT(!binary_extensions_is_pdf_path("doc.DOCX"));
	SP_EXPECT(!binary_extensions_has_binary_extension("f.pdf"));
	SP_EXPECT(!binary_extensions_has_opaque_document_extension("f.pdf"));
	SP_EXPECT(binary_extensions_is_pdf_path("f.pdf"));
	SP_EXPECT(!binary_extensions_has_binary_extension("f.Pdf.txt"));
	SP_EXPECT(!binary_extensions_has_opaque_document_extension("f.Pdf.txt"));
	SP_EXPECT(!binary_extensions_is_pdf_path("f.Pdf.txt"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_binary_extensions);

	return sp_test_report();
}
