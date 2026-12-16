/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent)
 * at commit 0cbc6e37 (v0.21.0).
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * Meaning of the exit codes of common command-line tools.
 *
 * Many commands exit non-zero to inform, not to fail: a model shown a bare
 * exit code 1 from grep spends a turn investigating "no matches". The note
 * built here is added to the terminal result so that it moves on.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * the exit-code interpretation block of its tools/terminal_tool module at
 * commit 0cbc6e37 (v0.21.0), behaviour unchanged. Copyright (c) 2025 Nous
 * Research. MIT License -- see THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_EXIT_CODES_H
#define AGENT_HERMES_EXIT_CODES_H

#include <common/sp.h>

/**
 * @brief Explains a non-zero exit code that is a signal death or not an error.
 *
 * A negative code, or one above 128, is first read as a termination by
 * signal (SIGINT excepted: the executor handles it). Otherwise the last
 * command of the pipeline or chain decides, through a table of the codes
 * grep, diff, find, test, curl and git use for ordinary outcomes.
 *
 * @param command    Command line that ran.
 * @param exit_code  Its exit status; negative for a death by that signal.
 * @return The note; NULL when the code is 0 or is a plain error.
 */

const char *exit_codes_interpret_exit_code(const char *command, int64_t exit_code);

#endif
