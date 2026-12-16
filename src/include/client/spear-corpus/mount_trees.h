/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Lists the host trees a workstation container binds at their own paths:
 * every registered corpus, the repository, and the working tree.
 *
 * The working tree is not the same list as the corpora. Corpora are
 * components, while the build system that drives them sits in the umbrella
 * above; mounting only the corpora leaves the model unable to see the build
 * scripts at all. Toolchains are bound read-only, separately.
 */

#ifndef SPEAR_CORPUS_MOUNT_TREES_H
#define SPEAR_CORPUS_MOUNT_TREES_H

#include <common/sp.h>

class MountTrees;

/**
 * @brief Lists the host trees a workstation container binds at their own paths.
 */

class MountTrees {
public:
	/**
	 * @brief Entry point of spear-corpus mount.
	 *
	 *     spear-corpus mount CWD
	 *
	 * Prints one directory per line, in code-point order: the real paths of the
	 * corpora, of the repository and of CWD that exist, a tree lying inside
	 * another being left out since binding it twice buys nothing.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector.
	 * @return 0; 1 when the registry cannot be read; 2 on a usage error.
	 */

	static int main(int argc, char **argv);
};

#endif
