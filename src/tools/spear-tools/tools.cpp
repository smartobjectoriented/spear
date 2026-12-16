/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-tools program. Image staging and documentation tools. */

#include <common/sp.h>
#include <tools/design/check_docs.h>
#include <tools/design/generate_diagrams.h>
#include <tools/design/logo/gen_identity.h>
#include <tools/design/logo/proof.h>
#include <tools/design/render_illustration.h>
#include <tools/docker/gen_registry.h>
#include <tools/docker/stage_content.h>
#include <tools/docker/stage_corpora.h>
#include <tools/docker/stage_index.h>
#include <tools/docker/stage_knowledge.h>
#include <tools/docker/stage_standards.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "check-docs", CheckDocs::main, "offline documentation preflight" },
	{ "generate-diagrams", GenerateDiagrams::main, "render the architecture diagrams" },
	{ "gen-identity", GenIdentity::main, "emit the SPEAR identity" },
	{ "gen-registry", gen_registry_main, "derive docker/projects.docker.json" },
	{ "logo-proof", IdentityProof::main, "proof page of the identity" },
	{ "render-illustration", RenderIllustration::main, "render the architecture illustration" },
	{ "stage-content", stage_content_main, "stage the rules, skills and benches of an image" },
	{ "stage-corpora", stage_corpora_main, "copy the selected corpus trees into an image" },
	{ "stage-index", stage_index_main, "export the selected index collections" },
	{ "stage-knowledge", stage_knowledge_main, "select the workspace knowledge of an image" },
	{ "stage-standards", stage_standards_main, "select the standards of an image" },
	{ NULL },
};

/**
 * @brief Starts spear-tools: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

SP_PROGRAM int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
