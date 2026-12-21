/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spearka-embed-server program. */

#include <common/sp.h>
#include <server/embed/worker.h>

/**
 * @brief Starts spearka-embed-server.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

SP_PROGRAM int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);

	return EmbedServer::main(argc, argv);
}
