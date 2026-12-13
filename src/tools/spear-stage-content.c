/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-stage-content program. */

#include <common/sp.h>
#include <tools/docker/stage_content.h>

/**
 * @brief Starts spear-stage-content.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, stage_content_main);
}
