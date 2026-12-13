/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-standard-review program. */

#include <common/sp.h>
#include <client/standard/standard_review.h>

/**
 * @brief Starts spear-standard-review.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, standard_review_main);
}
