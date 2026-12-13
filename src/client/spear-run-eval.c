/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-run-eval program. */

#include <common/sp.h>
#include <client/eval/run_eval.h>

/**
 * @brief Starts spear-run-eval.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, run_eval_main);
}
