/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-check-docs program. */

#include <common/sp.h>
#include <tools/design/check_docs.h>

/**
 * @brief Starts spear-check-docs.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, check_docs_main);
}
