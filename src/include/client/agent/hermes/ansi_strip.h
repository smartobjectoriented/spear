/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/ansi_strip.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Strips ANSI escape sequences from command output before it reaches the
 * model, so that escape codes never enter its context and get copied into
 * file writes.
 *
 * Covers ECMA-48: CSI (private-mode prefix, colon-separated parameters,
 * intermediate bytes), OSC (BEL and ST terminators), DCS/SOS/PM/APC strings,
 * nF multi-byte escapes, Fp/Fe/Fs single-byte escapes and the 8-bit C1
 * controls.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/ansi_strip module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_ANSI_STRIP_H
#define AGENT_HERMES_ANSI_STRIP_H

#include <common/sp.h>

/**
 * @brief Removes the ANSI escape sequences of a text.
 *
 * A text holding neither ESC nor a C1 control (U+0080 to U+009F) is returned
 * as it is, without a copy.
 *
 * @param text  Text to clean; NULL is returned as NULL.
 * @return The text without its escape sequences.
 */

const char *ansi_strip_strip_ansi(const char *text);

#endif
