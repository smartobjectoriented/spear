/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-chat program: the interactive chat session. */

#include <common/sp.h>
#include <client/spear-chat/chat.h>

/**
 * @brief Starts spear-chat.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);

	return chat_main(argc, argv);
}
