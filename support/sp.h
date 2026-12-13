/* SPDX-License-Identifier: Apache-2.0 */
/* The whole support library: memory, errors, strings, containers and dynamic values. */

#ifndef SP_H
#define SP_H

#include "sp_core.h"
#include "sp_str.h"
#include "sp_coll.h"
#include "sp_val.h"
#include "sp_app.h"

/**
 * @brief Declares a program: CMake builds an executable `name` whose main() calls entry.
 *
 * Expands to nothing: the build reads the line from the source file. name is
 * a string literal and entry a function `int entry(int argc, char **argv)`.
 */

#define SP_PROGRAM(name, entry)

#endif
