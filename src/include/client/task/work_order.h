/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A task file with lettered sections is a list, and the turn is judged by it.
 *
 * Nothing here judges whether a section was done well. What is judged is
 * whether the section's own acceptance check passes, or failing that whether
 * the files it names were written to at all. A turn that skipped sections gets
 * one round back naming them, and the answer carries the tally either way,
 * built from the operator's work order and the turn's diff; the model neither
 * writes nor sees it.
 *
 * Sections and checks are dicts: a section is {"label", "title", "files"}, a
 * check is {"label", "check"} and may gain "output" from the caller.
 */

#ifndef TASK_WORK_ORDER_H
#define TASK_WORK_ORDER_H

#include <common/sp.h>

/**
 * @brief The label of a check that gates all the others: `*: cmake --build ...`.
 */

#define WORK_ORDER_GATE "*"

/**
 * @brief Runs one acceptance check.
 *
 * @param ctx      The runner's own state.
 * @param command  Shell command of the check.
 * @return True when the command exited zero.
 */

typedef bool (*work_order_run_fn)(void *ctx, const char *command);

/**
 * @brief The work order this turn is working from.
 *
 * The most recent file read into the conversation wins, and it counts only if
 * it has at least two lettered sections: a file read for reference is not a
 * task list.
 *
 * @param conversation  History entries (ConversationMessage *); may be NULL.
 * @return The file's text, or "" when the turn has no work order.
 */

const char *work_order_find(const Vec *conversation);

/**
 * @brief Each lettered section, with the files it names.
 *
 * @param text  Work order; may be NULL.
 * @return A list of {"label", "title", "files"} dicts, files by base name
 *         without duplicates.
 */

sp_val *work_order_sections(const char *text);

/**
 * @brief The checks a work order supplies for its own sections.
 *
 * Read from the lines `LETTER: command` under an "Acceptance" heading.
 *
 * @param text  Work order; may be NULL.
 * @return A list of {"label", "check"} dicts, empty without such a heading.
 */

sp_val *work_order_acceptance(const char *text);

/**
 * @brief Sections whose own acceptance check does not pass.
 *
 * A failing gate check makes every section unverified: the result is then the
 * gate followed by all the section checks, none of which was run.
 *
 * @param text  Work order.
 * @param run   Runs a check; an error it leaves pending is propagated.
 * @param ctx   State handed to run.
 * @return The failing checks; NULL with run's pending error.
 */

sp_val *work_order_unmet(const char *text, work_order_run_fn run, void *ctx);

/**
 * @brief Sections naming files, none of which this turn wrote to.
 *
 * @param text     Work order.
 * @param changed  Paths the turn changed.
 * @return The untouched sections, as work_order_sections() gives them.
 */

sp_val *work_order_unaddressed(const char *text, const Strv *changed);

/**
 * @brief The one message that sends a turn back to the sections it skipped.
 *
 * @param missing  Sections or checks still owed.
 * @return The message.
 */

const char *work_order_demand(const sp_val *missing);

/**
 * @brief The tally appended to a work-order turn.
 *
 * Built from the acceptance checks when the order supplies them and missing
 * was computed, and from the diff otherwise.
 *
 * @param text     Work order.
 * @param changed  Paths the turn changed.
 * @param missing  What work_order_unmet() returned; NULL when no check was run.
 * @return The tally, or "" when nothing is missing.
 */

const char *work_order_record(const char *text, const Strv *changed,
			      const sp_val *missing);

#endif
