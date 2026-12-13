/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spear-status: what this session runs on, answered by SPEAR itself.
 *
 * The control plane answers this command from the session's own process and
 * never hands it to a shell. It states no credential: endpoints and file
 * locations, never keys or tokens.
 */

#include <client/harness/runtime_status.h>

#include <common/sp_fs.h>

#include <client/harness/host_commands.h>

/**
 * @brief The start of a small text file, stripped.
 *
 * @param path   The file.
 * @param limit  Most characters returned.
 * @return The text; "" when the file cannot be read.
 */

static const char *read_head(const char *path, int64_t limit)
{
	char *text = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);

	if (!text) {
		sp_err_clear();

		return "";
	}

	return sp_cpslice(sp_strip(text), 0, limit);
}

/**
 * @brief The pid recorded in a pid file, while it still runs a program.
 *
 * @param pid_file  File holding the pid.
 * @param needle    Text the process's command line must contain.
 * @return The pid; 0 when it is not recorded or runs something else.
 */

static int64_t alive(const char *pid_file, const char *needle)
{
	const char *recorded = read_head(pid_file, 200);
	struct sp_bytes *cmdline;
	int64_t pid;

	if (!sp_parse_int(sp_empty(recorded) ? "0" : recorded, &pid))
		return 0;

	cmdline = sp_fs_read_bytes(sp_fmt("/proc/%lld/cmdline", (long long)pid));

	if (!cmdline) {
		sp_err_clear();

		return 0;
	}

	/* The arguments are NUL-separated; the needle holds no separator. */

	return pid > 0 && memmem(cmdline->data, cmdline->len, needle, strlen(needle)) ? pid : 0;
}

/**
 * @brief The text of a state file, or "unset".
 *
 * @param path  The file.
 * @return Its stripped content; "unset" when it is empty or missing.
 */

static const char *setting(const char *path)
{
	const char *text = read_head(path, 200);

	return sp_empty(text) ? "unset" : text;
}

/**
 * @brief What the bridge shows from here.
 *
 * @param state  The state directory.
 * @param lines  Receives the lines of the answer.
 * @return 0.
 */

static int bridge(const char *state, struct sp_strv *lines)
{
	const char *session = sp_env_get("SPEAR_BRIDGE_SESSION", "");
	const char *group = sp_env_get("SPEAR_BRIDGE_GROUP", "");
	const char *run = sp_path_pure(sp_env_get("SPEAR_CONNECT_RUN", "/tmp/spear-connect"));
	int64_t pid = alive(sp_path_div(run, "bridge.pid", NULL), "spear-chatgpt-bridge");
	const char *sessions = sp_path_div(state, "bridge", "sessions", NULL);
	size_t count = 0;

	if (sp_fs_is_dir(sessions)) {
		struct sp_strv *entries = sp_fs_iterdir(sessions);

		if (entries)
			count = entries->len;
		else
			sp_err_clear();
	}

	sp_strv_push(lines, sp_fmt("  bridge        %s; sessions mode %s, thinking %s",
				   pid ? sp_fmt("running (pid %lld)", (long long)pid)
				       : "not seen from here",
				   setting(sp_path_div(state, "connect", "mode", NULL)),
				   setting(sp_path_div(state, "connect", "thinking", NULL))));

	if (!sp_empty(session))
		sp_strv_push(lines, sp_fmt("  this session  bridge session %s%s; console %s", session,
					   sp_empty(group) ? ""
							   : sp_fmt(", supervision group %s", group),
					   sp_path_div(sessions, session, "console.log", NULL)));
	else
		sp_strv_push(lines, "  this session  not started by the bridge");

	sp_strv_push(lines, sp_fmt("  on record     %zu bridge sessions under %s", count, sessions));

	return 0;
}

/**
 * @brief What the local supervisor shows from here.
 *
 * @param state  The state directory.
 * @param lines  Receives the lines of the answer.
 * @return 0; -1 with a pending error when the record nests too deep.
 * @exception RecursionError when the record nests too deep.
 */

static int supervisor(const char *state, struct sp_strv *lines)
{
	const char *home = sp_path_div(state, "supervisor", NULL);
	const char *run = sp_path_pure(sp_env_get("SPEAR_SUPERVISOR_RUN",
						  "/tmp/spear-supervisor"));
	int64_t pid = alive(sp_path_div(run, "supervisor.pid", NULL), "spear-local-supervisor");
	char *text;
	sp_val *record, *items, *item;
	int64_t done = 0;

	sp_strv_push(lines, sp_fmt("  supervisor    %s; state %s",
				   pid ? sp_fmt("running (pid %lld)", (long long)pid)
				       : "not running",
				   home));

	text = sp_fs_read_text(sp_path_div(home, "state.json", NULL));
	record = text ? sp_json_loads(text) : NULL;

	if (!record) {
		if (sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			sp_err_clear();
			sp_strv_push(lines, "                no plan recorded");

			return 0;
		}

		if (sp_err())
			return -1;
	}

	/* A record that is not an object holds no plan either. */

	if (!spv_is_dict(record)) {
		sp_strv_push(lines, "                no plan recorded");

		return 0;
	}

	items = spv_get(record, "items");

	if (!spv_truthy(items))
		items = spv_list();

	SPV_LIST_FOREACH(items, item) {
		if (sp_streq(spv_as_str(spv_get(item, "state")), "passed"))
			done++;
	}

	sp_strv_push(lines, sp_fmt("                controller %s%s, worker %s, %lld/%zu items passed",
				   spv_to_str(spv_get(record, "controller")),
				   spv_truthy(spv_get(record, "stop_reason"))
					   ? sp_fmt(" (%s)",
						    spv_to_str(spv_get(record, "stop_reason")))
					   : "",
				   spv_to_str(spv_get(record, "session")), (long long)done,
				   spv_len(items)));

	SPV_LIST_FOREACH(items, item) {
		const char *current = spv_as_str(spv_get(item, "state"));

		if (sp_streq(current, "ready") || sp_streq(current, "passed"))
			continue;

		sp_strv_push(lines, sp_fmt("                %s: %s%s",
					   spv_to_str(spv_get(item, "id")),
					   spv_to_str(spv_get(item, "state")),
					   spv_truthy(spv_get(item, "reason"))
						   ? sp_fmt(" (%s)",
							    spv_to_str(spv_get(item, "reason")))
						   : ""));
	}

	return 0;
}

/**
 * @brief Builds the door.
 *
 * @param facts  Source of the session's facts.
 * @param ctx    Context passed to facts.
 * @return The door.
 */

struct runtime_status_door *runtime_status_door_new(runtime_status_facts_fn facts, void *ctx)
{
	struct runtime_status_door *self = SP_NEW(struct runtime_status_door);

	self->facts = facts;
	self->ctx = ctx;

	return self;
}

/**
 * @brief Answers one spear-status command.
 *
 * The command must stand on its own, without arguments: anything else is
 * answered with exit code 2 and the reason. Otherwise the answer lists the
 * session's facts, its state directory, and what the bridge and the local
 * supervisor show from here.
 *
 * @param self     The door.
 * @param command  The command line as the model wrote it.
 * @param text     Receives the output, or the reason for a refusal.
 * @return The exit code, 0 or 2; -1 with a pending error when the facts
 *         could not be obtained.
 */

int64_t runtime_status_door_run(struct runtime_status_door *self, const char *command,
				const char **text)
{
	static const char *const shown[][2] = {
		{ "code", "code" },	    { "mode", "mode" },
		{ "model", "model" },	    { "endpoint", "endpoint" },
		{ "thinking", "thinking" }, { "workspace", "workspace" },
		{ "terminal cwd", "cwd" },  { "sandbox", "sandbox" },
	};
	const char *problem = "";
	struct sp_strv *words = host_commands_words(command, RUNTIME_STATUS_COMMAND, &problem);
	struct sp_strv *lines;
	const char *state;
	sp_val *facts;
	size_t i;

	if (!sp_empty(problem)) {
		*text = problem;

		return 2;
	}

	if (words->len > 1) {
		*text = sp_fmt("%s takes no arguments.", RUNTIME_STATUS_COMMAND);

		return 2;
	}

	facts = self->facts(self->ctx);

	if (!facts)
		return -1;

	state = sp_env_get("SPEAR_STATE_DIR", "");

	if (sp_empty(state))
		state = spv_truthy(spv_get(facts, "state_dir")) ?
				spv_to_str(spv_get(facts, "state_dir")) : "/state";

	state = sp_path_pure(state);
	lines = sp_strv_of("SPEAR runtime", NULL);

	for (i = 0; i < SP_ARRAY_LEN(shown); i++) {
		const sp_val *value = spv_get(facts, shown[i][1]);

		if (spv_truthy(value))
			sp_strv_push(lines, sp_fmt("  %-13s %s", shown[i][0], spv_to_str(value)));
	}

	sp_strv_push(lines, sp_fmt("  state         %s", state));

	if (bridge(state, lines) < 0 || supervisor(state, lines) < 0)
		return -1;

	sp_strv_push(lines, "  reads         outside the workspace by absolute path, read-only; "
			    "credential files are refused and masked");
	*text = sp_join("\n", lines);

	return 0;
}
