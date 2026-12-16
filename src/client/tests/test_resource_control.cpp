/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the execution profile, the resource limits and the scope argv. */

#include <client/harness/sandbox/resource_control.h>
#include <client/harness/tool_primitives.h>
#include <common/sp_test.h>

/**
 * @brief A capability set built from enumerators.
 *
 * @param n    Number of capabilities.
 * @param ...  The capabilities, as int.
 * @return The set of their values.
 */

static Set *caps(int n, ...)
{
	Set *set = Set::create();
	va_list ap;
	int i;

	va_start(ap, n);

	for (i = 0; i < n; i++)
		Set::add(set, tool_primitives_capability_str(static_cast<enum tool_primitives_capability>(va_arg(ap, int))));

	va_end(ap);

	return set;
}

/**
 * @brief prlimit options keep their fixed order, hard and soft equal.
 */

static void test_prlimit_options(void)
{
	ResourceLimits *limits = ResourceLimits::create(spv_int(10), NULL, spv_int(3), NULL);

	SP_EXPECT_STR(sp_join(" ", limits->prlimit_options()),
		      "--nofile=10:10 --cpu=3:3");
	SP_EXPECT(limits->active());
	SP_EXPECT_STR(sp_join(" ", resource_control_default_resource_limits()->prlimit_options()),
		      "--nofile=4096:4096 --core=0:0");
	SP_EXPECT(!(ResourceLimits::create(NULL, NULL, NULL, NULL))->active());
}

/**
 * @brief Invalid limits are refused with the original messages.
 */

static void test_validation(void)
{
	SP_EXPECT(!ResourceLimits::create(spv_int(0), NULL, NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "nofile must be greater than zero");
	sp_err_clear();
	SP_EXPECT(!ResourceLimits::create(NULL, spv_int(-1), NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "core_bytes must be a non-negative integer or None");
	sp_err_clear();
	SP_EXPECT(!ResourceLimits::create(NULL, NULL, spv_bool(true), NULL));
	SP_EXPECT_STR(sp_err_msg(), "cpu_seconds must be a non-negative integer or None");
	sp_err_clear();
	SP_EXPECT(!CgroupLimits::create(spv_int(0), NULL, NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "memory_max_bytes must be None or an integer >= 1");
	sp_err_clear();
	SP_EXPECT(!CgroupLimits::create(NULL, NULL, spv_bool(true), NULL));
	SP_EXPECT_STR(sp_err_msg(), "tasks_max must be None or an integer >= 1");
	sp_err_clear();
}

/**
 * @brief The production contract and the scope argv.
 */

static void test_cgroup(void)
{
	const CgroupLimits *dflt = resource_control_default_cgroup_limits();
	SystemdScopeRunner *runner = SystemdScopeRunner::create(NULL);
	char *unit = SystemdScopeRunner::unit_name();

	SP_EXPECT_STR(sp_join(" ", dflt->systemd_properties()),
		      "MemoryMax=6442450944 MemorySwapMax=0 TasksMax=256 CPUQuota=800%");
	SP_EXPECT_STR(sp_join(",", dflt->required_controllers()->sorted()),
		      "cpu,memory,pids");
	SP_EXPECT(sp_startswith(unit, "spear-tool-") && sp_endswith(unit, ".scope"));
	SP_EXPECT_INT((int64_t)strlen(unit), 11 + 32 + 6);

	if (!SystemdScopeRunner::delegated())
		SP_EXPECT_STR(sp_join(" ", runner->wrap(Strv::of("a", "b", NULL),
						   CgroupLimits::create(NULL, NULL, spv_int(5),
								     spv_int(50)),
						   "u.scope")),
			      "/usr/bin/systemd-run --user --scope --quiet --collect "
			      "--unit=u.scope -p TasksMax=5 -p CPUQuota=50% -- a b");

	SP_EXPECT(!runner->wrap(Strv::create(), dflt, "u.scope"));
	SP_EXPECT_STR(sp_err_msg(), "scoped argv is empty");
	sp_err_clear();
	SP_EXPECT(!runner->availability_for(CgroupLimits::create(NULL, NULL, NULL, NULL)));
}

/**
 * @brief Incoherent grants are refused; the audit metadata keeps its order.
 */

static void test_profile(void)
{
	ExecutionProfile *profile;

	SP_EXPECT(!execution_profile_from_capabilities(
		caps(1, TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE), NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "workspace:write requires filesystem:read");
	sp_err_clear();
	SP_EXPECT(!execution_profile_from_capabilities(caps(1, TOOL_PRIMITIVES_CAPABILITY_SSH),
						       NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "ssh requires network");
	sp_err_clear();
	SP_EXPECT(!execution_profile_from_capabilities(
		caps(1, TOOL_PRIMITIVES_CAPABILITY_GIT_PUBLISH), NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "git:publish requires network");
	sp_err_clear();
	SP_EXPECT(!execution_profile_from_capabilities(
		caps(1, TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ), Strv::of("/x", NULL), NULL));
	SP_EXPECT_STR(sp_err_msg(), "outside paths require host:read");
	sp_err_clear();

	profile = execution_profile_from_capabilities(
		caps(3, TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ,
		     TOOL_PRIMITIVES_CAPABILITY_NETWORK, TOOL_PRIMITIVES_CAPABILITY_HOST_READ),
		Strv::of("/x", NULL), NULL);
	SP_EXPECT(profile != NULL);
	SP_EXPECT_STR(sp_json_dumps(profile->audit_metadata()),
		      "{\"host_read\": true, \"workspace_read\": true, \"workspace_write\": false, "
		      "\"shell_complex\": false, \"network\": true, \"gpu\": false, "
		      "\"ssh\": false, \"container_runtime\": false, \"secrets_allowed\": false}");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_prlimit_options);
	SP_RUN(test_validation);
	SP_RUN(test_cgroup);
	SP_RUN(test_profile);

	return sp_test_report();
}
