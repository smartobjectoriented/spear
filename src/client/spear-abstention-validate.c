/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-validate program. */

#include <common/sp.h>
#include <client/eval/abstention/validate.h>

/**
 * @brief Starts spear-abstention-validate.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, validate_main);
}
