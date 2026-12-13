/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-rag-chat program. */

#include <common/sp.h>
#include <client/cli/rag_chat.h>

/**
 * @brief Starts spear-rag-chat.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, rag_chat_main);
}
