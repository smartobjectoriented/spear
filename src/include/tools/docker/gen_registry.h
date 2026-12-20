/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Derives docker/projects.docker.json from the host registry.
 *
 * Run by build.sh, not by hand. Its output is BUILD OUTPUT and is gitignored:
 * it must be regenerated whenever projects.json changes, and a committed copy
 * would be both stale -- a corpus added on the host would simply be absent
 * from the image, and the entrypoint would report it missing without anyone
 * knowing why -- and a publication of one machine's corpus graph, with its
 * project names, its federations and its collection hashes.
 *
 * The repository therefore carries exactly one registry by hand, and it is an
 * example: client/projects.example.json. There is no second one to keep in
 * step.
 *
 * Two rewrites happen here, and both are about things that move:
 *
 *   paths       Absolute host paths become paths relative to the container's
 *               mount root; a corpus already relative to the repository gets
 *               the `spearka/` prefix, because that is where the repository is
 *               mounted inside /corpora.
 *
 *   profile     A public image carries only the corpora marked "public": true.
 *               The registry is a map of the building machine's trees --
 *               names, paths, federations -- and a private tree must not be
 *               named in an image anyone may pull. Unmarked means private.
 *               The other two profiles take the whole map here; a reds image
 *               is then cut down to what it bakes
 *               (spearka-tools stage-corpora --restrict-registry).
 *
 *   collections The vector collection is named EXPLICITLY, computed from the
 *               resolved HOST path. The derivation is an md5 of the absolute
 *               path, so under /corpora the same tree hashes differently and
 *               the shipped index goes unfound -- the container starts
 *               cleanly with no retrieval at all, which is the whole point of
 *               the tool.
 */

#ifndef SCRIPTS_DOCKER_GEN_REGISTRY_H
#define SCRIPTS_DOCKER_GEN_REGISTRY_H

#include <common/sp.h>

/**
 * @brief Where a corpus is mounted under /corpora.
 *
 * A relative path is inside the repository; an absolute one must lie under
 * the home directory or /opt/llm, whose prefix is dropped.
 *
 * @param raw  The corpus path of the host registry.
 * @return The path under /corpora; NULL when it is unreachable.
 */

char *gen_registry_container_path(const char *raw);

/**
 * @brief The collection of a corpus: the one it names, or one derived from its tree.
 *
 * The same rule the platform uses. The kind decides nothing, so this
 * generator and the chat cannot disagree about a corpus's collection.
 *
 * @param spec      The corpus entry of the host registry.
 * @param resolved  The corpus's absolute host path.
 * @return spec["collection"] when it is set and not empty, else
 *         "adhoc_" and the first 8 hex digits of the md5 of the real path.
 */

sp_val *gen_registry_collection_of(const sp_val *spec, const char *resolved);

/**
 * @brief What this machine has registered, or nothing.
 *
 * projects.json is per-machine configuration, so a clean machine does not
 * have one -- and the example in client/ is a template full of `/path/to/...`
 * placeholders, which would bake fictional corpora into the image. An empty
 * registry is the honest answer: the image carries the harness and whatever
 * index the host had, and the operator registers their own trees. The
 * corpora the image's knowledge layers declare (rag/projects.json) and the
 * machine does not name are added.
 *
 * @param layers  The knowledge layers the image is built from, lowest first.
 * @return The parsed projects.json of the configuration directory, or an
 *         empty dict when there is none, with the layers' declarations;
 *         NULL with a pending error when it cannot be read or parsed.
 * @exception OSError, JSONDecodeError for an unreadable registry.
 */

sp_val *gen_registry_host_registry(const Strv *layers);

/**
 * @brief Program entry: writes docker/projects.docker.json.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--profile public|reds|private].
 * @return 0; 1 when a corpus lies under no known root or on an error.
 */

int gen_registry_main(int argc, char **argv);

#endif
