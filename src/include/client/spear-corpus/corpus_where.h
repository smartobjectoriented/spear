/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Names the registered corpus the current directory is in, for the shell
 * scripts of the container image.
 */

#ifndef SPEAR_CORPUS_CORPUS_WHERE_H
#define SPEAR_CORPUS_CORPUS_WHERE_H

#include <common/sp.h>

class CorpusWhere;

/**
 * @brief Names the registered corpus the current directory is in.
 */

class CorpusWhere {
public:
	/**
	 * @brief Entry point of spear-corpus where.
	 *
	 * Prints the corpus name, or an empty line when the directory is in none.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector; no argument is read.
	 * @return 0, or 1 when the registry cannot be read.
	 */

	static int main(int argc, char **argv);
};

#endif
