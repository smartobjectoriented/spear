/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-chatgpt-bridge program. */

#include <common/sp.h>
#include <client/bridge/chatgpt_bridge.h>

/**
 * @brief Starts spear-chatgpt-bridge.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, chatgpt_bridge_main);
}
