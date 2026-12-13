/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-standard-structure-review program. */

#include <common/sp.h>
#include <client/standard/standard_structure_review.h>

/**
 * @brief Starts spear-standard-structure-review.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, standard_structure_review_main);
}
