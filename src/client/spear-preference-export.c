/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-preference-export program. */

#include <common/sp.h>
#include <client/training/preference_export.h>

/**
 * @brief Starts spear-preference-export.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, preference_export_main);
}
