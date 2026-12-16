/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A tool surface for the synthetic pairs, so the model can exhaust them.
 *
 * The failure under study only appears once looking further stops paying, so
 * the scenario has to be able to say "nothing more". Everything served here
 * is invented: it answers in the real tools' shapes and never reaches the
 * real store.
 */

#ifndef EVAL_ABSTENTION_SERVE_H
#define EVAL_ABSTENTION_SERVE_H

#include <common/sp.h>

/**
 * @brief Gives one tool answer, in the shape the real tool would have used.
 *
 * A further search finds nothing; fetch, cite and get_structure serve what
 * the item's own evidence already returned and refuse anything else.
 *
 * @param item       One authored pair: dict whose "evidence" lists the steps served.
 * @param name       Tool name; an unknown one gets an UNKNOWN_TOOL error object.
 * @param arguments  The call's decoded arguments.
 * @return JSON with sorted keys; NULL with a pending error on failure.
 * @exception KeyError when the item lacks "evidence", a step lacks "result" or a
 *            search hit lacks "source_id".
 * @exception AttributeError when arguments is not a dict.
 */

char *serve_respond(const sp_val *item, const char *name, const sp_val *arguments);

#endif
