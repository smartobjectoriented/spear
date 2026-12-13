/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-corpus-where program. */

#include <common/sp.h>
#include <client/deploy/corpus_where.h>

/**
 * @brief Starts spear-corpus-where.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, corpus_where_main);
}
