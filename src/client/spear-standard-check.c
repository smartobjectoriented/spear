/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-standard-check program. */

#include <common/sp.h>
#include <client/deploy/standard_check.h>

/**
 * @brief Starts spear-standard-check.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, standard_check_main);
}
