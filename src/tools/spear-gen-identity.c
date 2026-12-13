/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-gen-identity program. */

#include <common/sp.h>
#include <tools/design/logo/gen_identity.h>

/**
 * @brief Starts spear-gen-identity.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, gen_identity_main);
}
