/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-gen-registry program. */

#include <common/sp.h>
#include <tools/docker/gen_registry.h>

/**
 * @brief Starts spear-gen-registry.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, gen_registry_main);
}
