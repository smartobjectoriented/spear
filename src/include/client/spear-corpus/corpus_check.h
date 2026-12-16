/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Reports, when a container starts, which corpora resolved and which of them
 * have a collection in the index.
 *
 * A missing tree is then visible at startup and not three questions later as
 * an empty retrieval. The image ships its index, so a corpus of the image
 * without a collection is a packaging fault; a corpus the user registered
 * without one is a tree nobody has indexed yet. The two are reported apart.
 */

#ifndef SPEAR_CORPUS_CORPUS_CHECK_H
#define SPEAR_CORPUS_CORPUS_CHECK_H

#include <common/sp.h>

class CorpusCheck;

/**
 * @brief The spear-setup corpus-check command: which corpora resolved when a container starts.
 */

class CorpusCheck {
public:
	/**
	 * @brief Entry point of spear-corpus check.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector; no argument is read.
	 * @return 0 once the report is printed, 1 when the registry or the index
	 *         cannot be read.
	 */

	static int main(int argc, char **argv);
};

#endif
