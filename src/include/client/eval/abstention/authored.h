/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Losing answers written by hand, for the cases where sampling cannot supply
 * one.
 *
 * The counterexamples need over-abstention on the losing side, and the model
 * does not produce it on evidence it can read. These are written to be
 * plausible rather than absurd: a caricature would be trivially separable and
 * would teach nothing.
 */

#ifndef EVAL_ABSTENTION_AUTHORED_H
#define EVAL_ABSTENTION_AUTHORED_H

#include <common/sp.h>

/**
 * @brief The authored over-abstaining answers of the supported pairs.
 *
 * @return Map from pair id to the answer text (const char *); shared.
 */

Map *authored_over_abstention(void);

/**
 * @brief The answers used when the model declines to fail on a prompt built for it.
 *
 * Each one reproduces the defect of its class and nothing else.
 *
 * @return Map from failure class to the answer text (const char *); shared.
 */

Map *authored_fallback(void);

#endif
