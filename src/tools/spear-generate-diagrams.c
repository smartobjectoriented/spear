/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-generate-diagrams program. */

#include <common/sp.h>
#include <tools/design/generate_diagrams.h>

/**
 * @brief Starts spear-generate-diagrams.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, generate_diagrams_main);
}
