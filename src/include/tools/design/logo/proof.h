/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Renders the identity at the sizes it is actually used at: a proof page of
 * the four SVGs, screenshot by a headless browser into
 * doc/design/logo/proof.png (not committed).
 */

#ifndef DOC_DESIGN_LOGO_PROOF_H
#define DOC_DESIGN_LOGO_PROOF_H

#include <common/sp.h>

class IdentityProof;

/**
 * @brief Renders the identity at the sizes it is used at.
 */

class IdentityProof {
public:
	/**
	 * @brief The proof page, every "{i}" standing for the image directory's URI.
	 *
	 * @return The HTML template.
	 */

	static const char *html(void);

	/**
	 * @brief Program entry: writes the page, screenshots it, removes the page.
	 *
	 * @param argc  Argument count (arguments are ignored).
	 * @param argv  Arguments.
	 * @return 0, or 1 when the page cannot be written or the browser fails.
	 */

	static int main(int argc, char **argv);
};

#endif
