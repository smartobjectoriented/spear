/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Parses a one-shot task contract supplied directly by the operator. */

#ifndef CLI_TASK_CONTRACT_INPUT_H
#define CLI_TASK_CONTRACT_INPUT_H

#include <common/sp.h>

class TaskContractDeclaration;

/**
 * @brief Parses the task contract the operator typed after /contract.
 *
 * Strict JSON: an object holding exactly "id" and "checks", the latter a
 * list of 1 to 16 objects holding exactly "id", "required", "scope" and
 * "command". No implicit commands, no acceptance criteria derived by a
 * model, and a field given twice in one object is refused.
 *
 * @param text  The JSON text of the contract.
 * @return The declaration, its checks in the order given; NULL with a
 *         pending error on failure.
 * @exception ValueError when the text exceeds 32768 characters, is not JSON
 *            (JSONDecodeError), repeats a field or has another shape than
 *            the one above; also what the declaration's own validation
 *            raises (ValueError, TypeError).
 */

TaskContractDeclaration *task_contract_input_parse_contract(const char *text);

#endif
