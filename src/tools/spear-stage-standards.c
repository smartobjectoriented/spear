/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-stage-standards program. */

#include <common/sp.h>
#include <tools/docker/stage_standards.h>

/**
 * @brief Starts spear-stage-standards.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, stage_standards_main);
}
