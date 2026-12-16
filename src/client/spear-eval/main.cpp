/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-eval program. Evaluations and benchmarks. */

#include <common/sp.h>
#include <client/benchmarks/runner.h>
#include <client/eval/abstention/assemble.h>
#include <client/eval/abstention/build.h>
#include <client/eval/abstention/build_pairs.h>
#include <client/eval/abstention/freeze.h>
#include <client/eval/abstention/harvest.h>
#include <client/eval/abstention/harvest_complement.h>
#include <client/eval/abstention/harvest_pressure.h>
#include <client/eval/abstention/probe_heldout.h>
#include <client/eval/abstention/replay_heldout.h>
#include <client/eval/abstention/review.h>
#include <client/eval/abstention/topup.h>
#include <client/eval/abstention/validate.h>
#include <client/eval/bench_embedders.h>
#include <client/eval/capabilities/capabilities_bench.h>
#include <client/eval/knowledge/knowledge_bench.h>
#include <client/eval/run_eval.h>
#include <client/eval/skill_gate/skill_gate_bench.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "run", run_eval_main, "retrieval-only evaluation, without calling the model" },
	{ "runner", runner_main, "real local-model trials and their manifest" },
	{ "capabilities", CapabilitiesBench::main, "benchmark external capability exposure" },
	{ "knowledge", KnowledgeBench::main, "benchmark workspace knowledge exposure" },
	{ "skill-gate", skill_gate_bench_main, "labelled benchmark of the skill gate" },
	{ "embedders", bench_embedders_main, "embedder bake-off on the retrieval question set" },
	{ "abstention-assemble", assemble_main, "assemble the trainer records" },
	{ "abstention-build", build_main, "turn the authored items into trainer records" },
	{ "abstention-build-pairs", build_pairs_main, "assemble the DPO records" },
	{ "abstention-freeze", freeze_main, "write and hash the held-out manifest" },
	{ "abstention-harvest", harvest_main, "sample the model on every scenario and classify it" },
	{ "abstention-harvest-complement", harvest_complement_main, "run and label the complement pool" },
	{ "abstention-harvest-pressure", harvest_pressure_main, "run and label the pressure pool" },
	{ "abstention-probe-heldout", probe_heldout_main, "keep the held-out scenarios that actually fail" },
	{ "abstention-replay-heldout", replay_heldout_main, "sample the base model on the reserved scenarios" },
	{ "abstention-review", review_main, "the sign-off table of a harvest" },
	{ "abstention-topup", topup_main, "sample a subset of scenarios into a harvest" },
	{ "abstention-validate", validate_main, "audit the preference set before training" },
	{ NULL },
};

/**
 * @brief Starts spear-eval: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
