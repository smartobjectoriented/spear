/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
	sp_init();
	sp_app_init(argc, argv);

	return sp_app_exit_status(rag_chat_main(argc, argv));
}
