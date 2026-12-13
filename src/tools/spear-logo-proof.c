/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-logo-proof program. */

#include <common/sp.h>
#include <tools/design/logo/proof.h>

/**
 * @brief Starts spear-logo-proof.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, proof_main);
}
