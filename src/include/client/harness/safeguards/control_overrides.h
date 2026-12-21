/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Switches that turn an integrity guard off, and who may throw them.
 *
 * A documented switch such as IB_FORCE_ATTACH is the operator's, not the
 * model's. A model may not set one by any spelling: a command's environment,
 * an export, a declaration, a configuration line a write would add. An
 * operator who wants it for a session names it in SPEARKA_AUTHORIZED_OVERRIDES
 * before SPEARKA starts, where no command of the session can reach.
 *
 * Only the listed switches are judged. Every other variable is the model's to
 * set, except one whose name a command builds at run time: what it sets
 * cannot be read, so it is refused.
 */

#ifndef HARNESS_SAFEGUARDS_CONTROL_OVERRIDES_H
#define HARNESS_SAFEGUARDS_CONTROL_OVERRIDES_H

#include <common/sp.h>

/**
 * @brief The judged switches: name -> the guard it turns off.
 *
 * @return A shared map whose values are `const char *`; not to be modified.
 */

const Map *control_overrides_overrides(void);

/**
 * @brief The switches the operator granted this session.
 *
 * Read from SPEARKA_AUTHORIZED_OVERRIDES at every call: a comma-separated list
 * of names, blanks around a name ignored.
 *
 * @return The granted names; empty when the variable is unset.
 */

Set *control_overrides_authorized(void);

/**
 * @brief Why a command may not run because it sets an override.
 *
 * The whole text is read, heredoc bodies included: a line written into a
 * configuration file or a script is the same switch, thrown later.
 *
 * @param command  Shell command text; NULL reads as "".
 * @return The refusal, or "" when the command sets no guarded switch and no
 *         variable whose name is built at run time.
 */

const char *control_overrides_command_refusal(const char *command);

/**
 * @brief Why a write that turns one content into another may not happen.
 *
 * Only an assignment the write adds counts: a class that declares the
 * switch's default stays editable.
 *
 * @param old   Content before the write; NULL reads as "".
 * @param new_  Content after the write; NULL reads as "".
 * @return The refusal, or "" when the write adds no assignment of a guarded
 *         switch.
 */

const char *control_overrides_content_refusal(const char *old, const char *new_);

#endif
