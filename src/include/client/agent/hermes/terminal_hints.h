/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/terminal_hints.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Recovery hints read from the output of a terminal command.
 *
 * The raw stderr of a failed command often sends a model into wasted
 * diagnostic turns. A bounded scan of the output maps well-known failure
 * shapes to one short hint that states the next action. The rules: never
 * annotate a real success, at most one hint per result with the first match
 * winning, only the first 4000 characters are read, and no I/O.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/terminal_hints module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_TERMINAL_HINTS_H
#define AGENT_HERMES_TERMINAL_HINTS_H

#include <common/sp.h>

/**
 * @brief Warns when an exit code 0 probably hides a failure.
 *
 * Both must hold: the command can swallow an upstream status (a pipe into
 * tail, head, cat and such as last segment, or a `|| echo` style fallback),
 * and the output shows a failure shape tied to a tool (rustc, cargo, gcc,
 * npm, make, a test runner's summary, a traceback). Commands that only read
 * or search are left alone. The note is advice: the exit code is never
 * changed.
 *
 * @param command  Command line that ran and exited with 0; may be NULL.
 * @param output   Combined output as returned to the model; may be NULL.
 * @return The warning, or NULL.
 */

const char *terminal_hints_annotate_masked_success(const char *command, const char *output);

/**
 * @brief One short recovery hint for a failed command.
 *
 * Output patterns come first, in order of observed frequency; a few exit
 * codes (124, 126, 137) have a hint of their own after them.
 *
 * @param command    Command line that ran; may be NULL.
 * @param exit_code  Its exit status.
 * @param output     Combined output as returned to the model; may be NULL.
 * @return The hint; NULL when exit_code is 0 or nothing matches.
 */

const char *terminal_hints_annotate_failure(const char *command, int64_t exit_code,
					     const char *output);

#endif
