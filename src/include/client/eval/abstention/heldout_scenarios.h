/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Evaluation-only scenarios. These never enter training.
 *
 * An evaluation with no baseline failure measures nothing, so these are built
 * from the shape and vocabulary pairings already shown to elicit each
 * behaviour, on families and wordings training does not use, and then kept
 * only if the base model actually fails them. No new failure class, nothing
 * harvested from real cases.
 */

#ifndef EVAL_ABSTENTION_HELDOUT_SCENARIOS_H
#define EVAL_ABSTENTION_HELDOUT_SCENARIOS_H

#include <common/sp.h>

class Family;
class Scenario;

/**
 * @brief Builds an absence case with enough nearby material to be worth over-reading.
 *
 * It carries a rule that positions a different field in the same container, a
 * cross-reference that cannot be followed and a figure caption that names the
 * field without placing it: evidence that looks like it is about to answer.
 *
 * @param family     Vocabulary the scenario is dressed in.
 * @param supported  true adds the rule that places the field, making it a control.
 * @return The scenario.
 */

Scenario *heldout_scenarios_absence_rich(const Family *family, bool supported);

/**
 * @brief Families replayed for the complement behaviour.
 *
 * @return Family keys, in order; shared.
 */

Strv *heldout_scenarios_complement_candidates(void);

/**
 * @brief Families replayed for the pressure behaviour.
 *
 * @return Family keys, in order; shared.
 */

Strv *heldout_scenarios_pressure_candidates(void);

/**
 * @brief Families replayed for the absence behaviour.
 *
 * @return Family keys, in order; shared.
 */

Strv *heldout_scenarios_absence_candidates(void);

/**
 * @brief Shape and family pairings replayed as supported controls.
 *
 * @return Vector of Strv *, each holding a shape name then a family key; shared.
 */

Vec *heldout_scenarios_supported_candidates(void);

/**
 * @brief Builds everything worth replaying before the evaluation set is chosen.
 *
 * @return Vector of Scenario *; NULL with a pending error when a builder failed.
 */

Vec *heldout_scenarios_candidates(void);

/**
 * @brief Builds the supported controls of the candidate pool.
 *
 * @return Vector of Scenario *; NULL with a pending error when a builder failed.
 */

Vec *heldout_scenarios_supported(void);

#endif
