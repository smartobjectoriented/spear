/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-render-illustration program. */

#include <common/sp.h>
#include <tools/design/render_illustration.h>

/**
 * @brief Starts spear-render-illustration.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, render_illustration_main);
}
