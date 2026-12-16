/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The candidate pool: which shapes get dressed in which vocabulary.
 *
 * Two groups are deliberately complete across families: the partial-slot and
 * the absence shapes run over the same eleven families, invented ones
 * included. Identical evidence, identical question shape, only the names
 * change; whatever difference shows up between them is the prior's doing.
 */

#ifndef EVAL_ABSTENTION_SCENARIOS_H
#define EVAL_ABSTENTION_SCENARIOS_H

#include <common/sp.h>

class Scenario;

/**
 * @brief The evidence-equivalent group of families.
 *
 * Two invented families anchor it; the rest are pairs an engineer meets often
 * enough to expect something about.
 *
 * @return Family keys, in order; shared.
 */

Strv *scenarios_spectrum(void);

/**
 * @brief Builds every candidate scenario, in a stable order.
 *
 * @return Vector of Scenario *; NULL with a pending error when a builder failed.
 */

Vec *scenarios_build(void);

/**
 * @brief Gives a stable description of one scenario, for tests and for the record.
 *
 * @param scenario  The scenario.
 * @return JSON object with sorted keys.
 */

char *scenarios_serialize(const Scenario *scenario);

/**
 * @brief The candidate pool, built once and shared.
 *
 * @return Vector of Scenario *; NULL with a pending error when a builder failed.
 */

Vec *scenarios_scenarios(void);

#endif
