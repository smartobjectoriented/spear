/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Reproducible SPEARKA real-model benchmark and ablation harness. */

#ifndef BENCHMARKS_BENCHMARKS_H
#define BENCHMARKS_BENCHMARKS_H

#include <common/sp.h>

/**
 * @brief Version of the benchmark suite, recorded in every manifest row.
 *
 * It changes when the oracles change, not only the fixtures: manifests scored
 * against different oracles are not comparable.
 */

#define BENCHMARKS_SUITE_VERSION "2026-12-13.1"

#endif
