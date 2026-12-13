/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-training-export program. */

#include <common/sp.h>
#include <client/training/training_export.h>

/**
 * @brief Starts spear-training-export.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, training_export_main);
}
