/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Encodes one short text through an embedding worker launcher, end to end:
 * the real launcher, the real wire protocol, and the shape of the answer.
 *
 * The runtime bootstrap uses it to prove a worker rather than assume one:
 * that the programs are installed proves nothing about what they answer.
 */

#ifndef DEPLOY_EMBED_PROBE_H
#define DEPLOY_EMBED_PROBE_H

#include <common/sp.h>

/**
 * @brief Entry point of spear-embed-probe.
 *
 *     spear-embed-probe MODEL LAUNCHER
 *
 * Sends LAUNCHER one request for MODEL (no prefix, 1024 tokens at most,
 * normalised, a batch of one) and prints "dim <D> count <N>" for the vectors
 * it answers. A failure is one line too: "worker exit <status>: <stderr>" or
 * "worker error: <message>". The launcher is given 900 seconds, which covers
 * loading the model on a cold cache.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 when vectors came back, 1 otherwise, 2 on a usage error.
 */

int embed_probe_main(int argc, char **argv);

#endif
