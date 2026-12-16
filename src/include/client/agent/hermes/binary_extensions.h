/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/binary_extensions.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * File extensions of binary content, which text operations skip: such files
 * cannot be compared as text and are often large.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/binary_extensions module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_BINARY_EXTENSIONS_H
#define AGENT_HERMES_BINARY_EXTENSIONS_H

#include <common/sp.h>

/**
 * @brief The binary extensions, lower case with their dot (".png", ".zip").
 *
 * ".pdf" is not one of them: its syntax is text and an agent may want to
 * inspect it.
 *
 * @return The set, which must not be modified.
 */

const Set *binary_extensions_binary_extensions(void);

/**
 * @brief Whether a path has a binary extension.
 *
 * A string test only: what follows the last dot, case ignored.
 *
 * @param path  File path.
 * @return true when the extension is in binary_extensions_binary_extensions().
 */

bool binary_extensions_has_binary_extension(const char *path);

#endif
