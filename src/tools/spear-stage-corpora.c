/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-stage-corpora program. */

#include <common/sp.h>
#include <tools/docker/stage_corpora.h>

/**
 * @brief Starts spear-stage-corpora.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, stage_corpora_main);
}
