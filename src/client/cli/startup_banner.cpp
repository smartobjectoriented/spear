/* SPDX-License-Identifier: Apache-2.0 */
/* The startup banner and the help text. */

#include <client/cli/startup_banner.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_search.h>
#include <client/cli/knowledge_commands.h>
#include <client/cli/operator_input.h>
#include <client/cli/project_checks.h>
#include <client/cli/session_history.h>
#include <client/cli/session_workspace.h>
#include <client/cli/standard_session.h>
#include <client/cli/terminal_ui.h>
#include <client/harness/sandbox/workspace.h>
#include <client/models/thinking.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>
#include <client/standard/standard_commands.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>

#define C_DIM TERMINAL_UI_C_DIM
#define C_RST TERMINAL_UI_C_RST
#define C_WARN TERMINAL_UI_C_WARN

const char startup_banner_help_text[] =
	"spear-chat — HEIG-VD/REDS AI coding assistant\n"
	"\n"
	"USAGE\n"
	"  spear-chat [options]\n"
	"\n"
	"PERMISSIONS  (what the assistant may do to your files)\n"
	"  --safe                 read-only, and the default when no mode is given.\n"
	"                         Mutations are refused, not proposed, and the network\n"
	"                         is unreachable.\n"
	"  --ask                  confirm each edit and each command before it runs,\n"
	"                         network use included. Aliases: --confirm, --no-bypass.\n"
	"  --auto                 run edits and commands without asking; network is\n"
	"                         available. Aliases: -y, --yolo, --bypass-permissions.\n"
	"  --no-network           no network in any mode, the web tools included.\n"
	"  --single-root         restrict writes to the launch directory. By default\n"
	"                         the registered corpora are writable too, each mounted\n"
	"                         at /workspaces/<name> — a path that works in the\n"
	"                         terminal and the file tools alike. Relative paths always\n"
	"                         resolve in the launch directory and never reach them.\n"
	"  --allow-absolute-paths accept host absolute paths into the launch directory.\n"
	"                         Off by default; /workspace/... always works.\n"
	"\n"
	"LOCAL OPERATOR SHELL\n"
	"  !run CMD, !cp SRC DST, !CMD\n"
	"                         Direct container Bash on a local interactive TTY;\n"
	"                         not subject to assistant permissions or undo.\n"
	"  !sandbox CMD           Explicitly use the assistant's sandbox.\n"
	"                         Remote and piped input always stays sandboxed.\n"
	"\n"
	"MODEL\n"
	"  --provider NAME        openai-compatible (default) or anthropic.\n"
	"  --model NAME           model id. Anthropic default: claude-sonnet-5.\n"
	"  --remote, --pod        use the GPU pod's vLLM over an SSH tunnel instead of\n"
	"                         the local llama-server. --local forces local.\n"
	"  --reds                 use the REDS server (RTX PRO 6000) over an SSH tunnel;\n"
	"                         host/port/model in reds.conf. The launcher only opens\n"
	"                         the tunnel — start the server there yourself.\n"
	"  --pod-host H, --pod-port P\n"
	"                         point at a pod without editing pod.conf.\n"
	"\n"
	"CORPUS  (what the assistant reads about — distinct from where tools run)\n"
	"  --corpus NAME          force a registered corpus. Aliases: --project,\n"
	"                         --checkout. Tools still run in the CURRENT directory.\n"
	"  --here                 treat the current directory as an ad-hoc corpus.\n"
	"  (none)                 the corpus containing the cwd, else ad-hoc on the cwd.\n"
	"\n"
	"FEDERATION\n"
	"  --with NAME            also retrieve from this registered corpus, for one\n"
	"                         session. Repeatable.\n"
	"  --without NAME         drop one that would be attached (a `corpora:` entry\n"
	"                         of the project, or a corpus marked shared).\n"
	"\n"
	"SESSION SETTINGS  (each is also an environment variable; the flag wins)\n"
	"{env_options}\n"
	"\n"
	"OPERATOR COMMANDS  (typed in the session, never reachable by the model)\n"
	"  /standard              ingest a specification, bind one, inspect the binding.\n"
	"                         The binding decides how normative answers are grounded\n"
	"                         and is shared by every session on this machine, so\n"
	"                         check it before trusting one: `/standard status`.\n"
	"                         `/standard list`, `/standard use <id> <revision>`.\n"
	"  /finetune              the fine-tuning control plane.\n"
	"\n"
	"OTHER\n"
	"  --trace                record a runtime JSONL trace (SPEAR_TRACE).\n"
	"  --record FILE          write down every model turn of this session.\n"
	"  --replay FILE          answer from a recorded file instead of the model.\n"
	"                         The tools, the files and the gates all run for real;\n"
	"                         only the model is a recording, so a harness change\n"
	"                         can be judged in minutes and at no cost. A turn that\n"
	"                         needs more rounds than were recorded simply ends.\n"
	"  --help, -h             this text.\n"
	"\n"
	"Without a backend flag, an interactive launch lists local / remote / reds /\n"
	"anthropic\n"
	"and preselects the one used last (remembered in active-backend.conf); a flag\n"
	"skips the picker, and off a terminal the last choice is reused silently.\n"
	"\n"
	"Tools always run in the current directory, whatever the corpus. To work on\n"
	"another tree, cd into it first — no flag relocates the workspace.\n"
	"\n"
	"ENVIRONMENT  (machine-wide defaults; machine.env is the place for them)\n"
	"  ANTHROPIC_API_KEY   Anthropic credential; an `ant auth login` session is\n"
	"                      used when it is unset.\n"
	"  SPEAR_API_BASE      OpenAI-compatible endpoint (default 127.0.0.1:8080/v1).\n"
	"  SPEAR_MODEL         GGUF path served by spear-server, overriding\n"
	"                      active-model.conf. SPEAR_LORA likewise for the adapter.\n"
	;

/**
 * @brief Resolves a path as far as it exists.
 *
 * @param path  Path to resolve.
 * @return The canonical path; the path as given when it cannot be resolved.
 */

static const char *real_path(const char *path)
{
	char *resolved = sp_path_realpath(path);

	if (!resolved) {
		sp_err_clear();

		return sp_or(path, "");
	}

	return resolved;
}

/**
 * @brief Orders two value flags by name.
 *
 * @param a    A struct chat_settings_env_option.
 * @param b    Another one.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as strcmp().
 */

static int option_cmp(const void *a, const void *b, void *ctx)
{
	const struct chat_settings_env_option *x = static_cast<const struct chat_settings_env_option*>(a);
	const struct chat_settings_env_option *y = static_cast<const struct chat_settings_env_option*>(b);

	return strcmp(x->flag, y->flag);
}

/**
 * @brief Orders two switches by name.
 *
 * @param a    A struct chat_settings_env_switch.
 * @param b    Another one.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as strcmp().
 */

static int switch_cmp(const void *a, const void *b, void *ctx)
{
	const struct chat_settings_env_switch *x = static_cast<const struct chat_settings_env_switch*>(a);
	const struct chat_settings_env_switch *y = static_cast<const struct chat_settings_env_switch*>(b);

	return strcmp(x->flag, y->flag);
}

/**
 * @brief Renders the settings table from the flags the settings parser knows.
 *
 * A help text maintained beside its parser goes stale; this one is the
 * parser's own table.
 *
 * @return The rows, joined by newlines, without a final one.
 */

static char *env_option_lines(void)
{
	const struct chat_settings_env_option *option;
	const struct chat_settings_env_switch *toggle;
	struct sp_vec *options = sp_vec_new();
	struct sp_vec *switches = sp_vec_new();
	struct sp_strv *rows = sp_strv_new();
	const char *blank = sp_ljust("", 25, ' ');
	size_t i;

	for (option = chat_settings_env_options(); option->flag; option++)
		sp_vec_push(options, (void *)option);

	sp_vec_sort(options, option_cmp, NULL);

	for (i = 0; i < options->len; i++) {
		char *label;

		option = static_cast<const struct chat_settings_env_option*>(options->items[i]);
		label = sp_fmt("%s VALUE", option->flag);

		if (sp_cplen(label) > 24) {
			sp_strv_push(rows, sp_fmt("  %s", label));
			sp_strv_push(rows, sp_fmt("  %s%s  (%s)", blank, option->description,
						  option->variable));
		} else {
			sp_strv_push(rows, sp_fmt("  %s%s", sp_ljust(label, 25, ' '),
						  option->description));
			sp_strv_push(rows, sp_fmt("  %s%s", blank, option->variable));
		}
	}

	for (toggle = chat_settings_env_switches(); toggle->flag; toggle++)
		sp_vec_push(switches, (void *)toggle);

	sp_vec_sort(switches, switch_cmp, NULL);

	for (i = 0; i < switches->len; i++) {
		toggle = static_cast<const struct chat_settings_env_switch*>(switches->items[i]);
		sp_strv_push(rows, sp_fmt("  %s%s", sp_ljust(toggle->flag, 25, ' '),
					  toggle->description));
		sp_strv_push(rows, sp_fmt("  %s%s=1", blank, toggle->variable));
	}

	return sp_join("\n", rows);
}

/**
 * @brief Prints the usage text, the answer to `spear-chat --help`.
 *
 * The settings table in it is rendered from the flags the settings parser
 * knows, so the two cannot drift apart.
 */

void startup_banner_print_help(void)
{
	fputs(sp_replace(startup_banner_help_text, "{env_options}", env_option_lines()), stdout);
}

/**
 * @brief Names the backend the banner reports: never blank, never ambiguous.
 *
 * @param provider  The model provider; "anthropic" names the Anthropic API.
 * @param api_base  Endpoint of an OpenAI-compatible backend.
 * @return "anthropic API"; else SPEAR_BACKEND_LABEL when the launcher set
 *         it; else a name derived from the port of the endpoint.
 */

const char *startup_banner_backend_label(const char *provider, const char *api_base)
{
	const char *label;

	if (sp_streq(provider, "anthropic"))
		return "anthropic API";

	/*
	 * The launcher knows which host it tunnelled to; a port number does
	 * not.
	 */

	label = sp_strip(sp_env_get("SPEAR_BACKEND_LABEL", ""));

	if (!sp_empty(label))
		return label;

	if (sp_contains(api_base, "8081"))
		return "remote/pod vLLM";

	if (sp_contains(api_base, "8082"))
		return "reds tunnel";

	return "local llama-server";
}

/**
 * @brief Renders the banner's permissions line: the real mode, and how to change it.
 *
 * The banner is where a user learns which mode the session is in, so the
 * line names the flags that select the others.
 *
 * @param mode  The session's execution mode.
 * @return The line, terminal sequences included.
 */

char *startup_banner_permissions_row(enum execution_mode mode)
{
	if (mode == EXECUTION_MODE_AUTO)
		return sp_cat(C_WARN, "⚠ permissions: auto — edits, commands and network ",
			      "access run without asking", C_RST, C_DIM, "; --ask to confirm ",
			      "each, --no-network to stay offline, --safe for read-only", C_RST,
			      NULL);

	if (mode == EXECUTION_MODE_ASK)
		return sp_cat(C_DIM, "permissions: ask before each edit/run (network ",
			      "included); --safe for read-only, --auto to stop asking", C_RST,
			      NULL);

	return sp_cat(C_DIM, "permissions: safe (default) — mutations refused; --ask to ",
		      "confirm each edit/run, --auto to stop asking", C_RST, NULL);
}

/**
 * @brief Renders the standard line of a session nothing is bound in.
 *
 * @return The line.
 */

static char *none_bound_row(void)
{
	return sp_cat(C_DIM, "standard:", C_RST, " none bound  ", C_DIM, "·", C_RST, "  ", C_DIM,
		      "/standard list, /standard use <id> <revision>", C_RST, NULL);
}

/**
 * @brief Renders the banner's line about the bound standard.
 *
 * The binding decides how every normative answer is grounded and is shared
 * by every session on the machine, so one left behind by other work is
 * shown where the other session-wide properties are. A binding the store
 * can no longer honour is reported on the line instead of failing.
 *
 * @return The line; NULL when no standard has ever been ingested or the
 *         store cannot be read. A NULL return is an error only when
 *         sp_err() says so.
 * @exception OSError when the binding file cannot be read; also what
 *            describing the retrieval raises.
 */

char *startup_banner_standard_row(void)
{
	struct standard_store *store = chat_settings_standard_store();
	struct standard_operator *op = chat_settings_standard_operator();
	struct sp_vec *standards = standard_store_list_standards(store);
	struct standard_binding *binding;
	struct sp_vec *companions;
	const char *beside;
	char *summary;
	size_t i;

	if (!standards) {
		if (sp_err_is(&OSError))
			sp_err_clear();

		return NULL;
	}

	if (standards->len == 0)
		return NULL;

	if (!standard_session_machine_binding_applies()) {
		struct sp_vec *bound = standard_operator_bound_names(op);
		struct sp_strv *parts = sp_strv_new();
		char *names;

		if (!bound)
			return NULL;

		for (i = 0; i < bound->len; i++) {
			struct standard_operator_bound_name *name = static_cast<struct standard_operator_bound_name*>(bound->items[i]);

			sp_strv_push(parts, sp_fmt("%s %s", name->standard_id, name->revision));
		}

		names = sp_join(" + ", parts);

		if (sp_empty(names))
			return none_bound_row();

		return sp_cat(C_DIM, "standard:", C_RST, " none here  ", C_DIM, "· the machine's ",
			      names, " governs registered projects; this tree is not one ",
			      "(/standard use <id> <revision> binds it for this session)", C_RST,
			      NULL);
	}

	/*
	 * A binding the store can no longer honour is a startup fact too:
	 * failing here would take the banner down, and saying nothing would
	 * leave it to be found out from the first normative answer.
	 */

	binding = standard_operator_active_binding(op);

	if (!binding && sp_err()) {
		char *row;

		if (!sp_err_is(&StandardCommandError))
			return NULL;

		row = sp_cat(C_WARN, "standard: unavailable — ", sp_err_msg(), C_RST, NULL);
		sp_err_clear();

		return row;
	}

	if (!binding)
		return none_bound_row();

	companions = standard_operator_companion_bindings(op);

	if (!companions) {
		if (!sp_err_is(&StandardCommandError))
			return NULL;

		beside = sp_cat("  ", C_WARN, "(companion unavailable — ", sp_err_msg(), ")", C_RST,
				NULL);
		sp_err_clear();
	} else {
		struct sp_buf *buf = sp_buf_new();

		for (i = 0; i < companions->len; i++) {
			struct standard_binding *item = static_cast<struct standard_binding*>(companions->items[i]);

			sp_buf_addf(buf, " + %s %s", item->standard_id, item->revision);
		}

		beside = sp_strdup(sp_buf_str(buf));
	}

	summary = standard_commands_retrieval_summary(store, binding->standard_id,
						      binding->revision);

	if (!summary)
		return NULL;

	return sp_cat(C_DIM, "standard:", C_RST, " ", binding->standard_id, " ", binding->revision,
		      beside, "  ", C_DIM, "·", C_RST, "  ", sp_lower(binding->data_origin), "  ",
		      C_DIM, "·", C_RST, "  ", summary, NULL);
}

/**
 * @brief Tells whether a directory lies inside the application directory.
 *
 * @param path     The directory.
 * @param app_dir  The resolved application directory.
 * @return true when the resolved path is below app_dir.
 */

static bool is_in_tree(const char *path, const char *app_dir)
{
	return sp_startswith(real_path(path), sp_cat(app_dir, "/", NULL));
}

/**
 * @brief Renders the banner's line about where rules, skills and benches come from.
 *
 * They are relocatable, and a deployment points them outside the checkout.
 * An external directory that is missing is flagged: losing a deployment's
 * rules must not look like having none.
 *
 * @param dirs  Directory (const char *) by kind, in display order; NULL for
 *              the session's "rules", "skills" and "benches".
 * @return The line, terminal sequences included.
 */

char *startup_banner_content_row(const struct sp_map *dirs)
{
	const char *app_dir = real_path(chat_settings_app_dir());
	struct sp_strv *missing = sp_strv_new();
	bool all_in_tree = true;
	const char *name;
	const char *path;
	char *row;

	if (!dirs) {
		struct sp_map *session = sp_map_new();

		sp_map_set(session, "rules", (void *)chat_settings_rules_dir());
		sp_map_set(session, "skills", (void *)knowledge_commands_skills_dir());
		sp_map_set(session, "benches", (void *)project_checks_bench_dir());
		dirs = session;
	}

	/*
	 * An absent directory in the tree is a plain checkout; an absent
	 * external one is a deployment pointing at something that is not
	 * there.
	 */

	SP_MAP_FOREACH(dirs, name, path) {
		if (is_in_tree(path, app_dir))
			continue;

		all_in_tree = false;

		if (!sp_fs_is_dir(path))
			sp_strv_push(missing, name);
	}

	if (all_in_tree) {
		row = sp_cat(C_DIM, "content:", C_RST, "  in-tree  ", C_DIM,
			     "(no external rules/skills/benches)", C_RST, NULL);
	} else {
		/*
		 * Grouped by parent, so the usual case, one deployment tree
		 * holding all three, reads as that tree and not as three paths.
		 */

		struct sp_map *parents = sp_map_new();
		struct sp_strv *parts = sp_strv_new();
		const char *home = sp_path_expanduser("~");
		const char *home_dir = sp_cat(home, "/", NULL);
		const char *parent;
		struct sp_strv *names;

		SP_MAP_FOREACH(dirs, name, path) {
			parent = is_in_tree(path, app_dir) ?
					 "in-tree" :
					 sp_path_dirname(sp_path_normpath(path));
			names = static_cast<struct sp_strv*>(sp_map_setdefault(parents, parent, sp_strv_new()));
			sp_strv_push(names, name);
		}

		SP_MAP_FOREACH(parents, parent, names) {
			if (sp_startswith(parent, home_dir))
				parent = sp_cat("~", parent + strlen(home), NULL);

			sp_strv_push(parts, sp_cat(parent, " ", C_DIM, "(", sp_join(", ", names),
						   ")", C_RST, NULL));
		}

		row = sp_cat(C_DIM, "content:", C_RST, "  ",
			     sp_join(sp_cat("  ", C_DIM, "·", C_RST, "  ", NULL), parts), NULL);
	}

	if (missing->len)
		row = sp_cat(row, "  ", C_WARN, "⚠ missing: ", sp_join(", ", missing), C_RST, NULL);

	return row;
}

/**
 * @brief Prints the header in the platform gradient, before anything else.
 */

void startup_banner_banner_art(void)
{
	static const char *const art[] = {
		"  ███████╗██████╗ ███████╗ █████╗ ██████╗ ",
		"  ██╔════╝██╔══██╗██╔════╝██╔══██╗██╔══██╗",
		"  ███████╗██████╔╝█████╗  ███████║██████╔╝",
		"  ╚════██║██╔═══╝ ██╔══╝  ██╔══██║██╔══██╗",
		"  ███████║██║     ███████╗██║  ██║██║  ██║",
		"  ╚══════╝╚═╝     ╚══════╝╚═╝  ╚═╝╚═╝  ╚═╝",
	};
	static const char *const grad[] = {
		"112;196;78", "112;196;78", "94;182;66", "78;168;56", "62;154;48", "56;150;46",
	};
	size_t i;

	sp_print("%s", "");

	for (i = 0; i < SP_ARRAY_LEN(art); i++)
		sp_print("\033[38;2;%sm%s%s", grad[i], art[i], C_RST);

	sp_print("\033[38;2;112;196;78m  HEIG-VD/REDS — \033[1;38;2;56;150;46m"
		 "Specification-driven Platform for Embedded "
		 "Agentic Reasoning%s\n",
		 C_RST);
}

/**
 * @brief Sums up what the session retrieves from, on one line.
 *
 * @param corpora  The session's retrieval set as the corpus search opens
 *                 it: one struct corpus_search_corpus * per corpus.
 * @return "<n> chunks" for a single corpus, else the total, the number of
 *         corpora and their prefixes; NULL with a pending error when a
 *         collection cannot be counted.
 */

char *startup_banner_corpus_summary(const struct sp_vec *corpora)
{
	struct sp_strv *names = sp_strv_new();
	int64_t total = 0;
	int64_t count;
	size_t i;

	if (corpora && corpora->len == 1) {
		struct corpus_search_corpus *only = static_cast<struct corpus_search_corpus*>(corpora->items[0]);

		count = vector_collection_count(only->collection);

		if (count < 0 && sp_err())
			return NULL;

		return sp_fmt("%lld chunks", (long long)count);
	}

	for (i = 0; corpora && i < corpora->len; i++) {
		struct corpus_search_corpus *corpus = static_cast<struct corpus_search_corpus*>(corpora->items[i]);

		count = vector_collection_count(corpus->collection);

		if (count < 0 && sp_err())
			return NULL;

		total += count;
	}

	for (i = 0; corpora && i < corpora->len; i++) {
		struct corpus_search_corpus *corpus = static_cast<struct corpus_search_corpus*>(corpora->items[i]);

		sp_strv_push(names, sp_empty(corpus->prefix) ? "." : corpus->prefix);
	}

	return sp_fmt("%lld chunks across %zu corpora (%s)", (long long)total,
		      corpora ? corpora->len : (size_t)0, sp_join(", ", names));
}

/**
 * @brief Describes the thinking profile every core call is sent with.
 *
 * @return The profile as configured in the environment, or
 *         "invalid (<reason>)" when that configuration is wrong.
 */

char *startup_banner_thinking_row(void)
{
	struct thinking_policy *policy = thinking_policy_from_env(NULL);
	char *row;

	if (!policy) {
		if (!sp_err_is(&ThinkingConfigurationError))
			return NULL;

		row = sp_fmt("invalid (%s)", sp_err_msg());
		sp_err_clear();

		return row;
	}

	return thinking_policy_describe(policy);
}

/**
 * @brief Prints the startup banner and the line of commands under it.
 *
 * @param collection  The session's retrieval set, as for
 *                    startup_banner_corpus_summary(); NULL or empty when the
 *                    session has no retrieval.
 * @param history     The loaded conversation, a list.
 * @param n_rules     Number of rules injected on every request.
 * @param model_name  The model, as shown.
 * @param n_mem       Number of active knowledge records; 0 leaves them out.
 * @param thinking    Thinking profile of the backend; NULL describes the
 *                    configured one.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the current directory is gone; also what the
 *            rows raise (a collection that cannot be counted, a binding
 *            file that cannot be read).
 */

int startup_banner_banner(const struct sp_vec *collection, const sp_val *history,
			  int64_t n_rules, const char *model_name, int64_t n_mem,
			  const char *thinking)
{
	const char *sep = sp_cat("  ", C_DIM, "·", C_RST, "  ", NULL);
	const char *home = sp_path_expanduser("~");
	const char *project = sp_or(session_workspace_project(), "");
	const char *project_root = sp_or(session_workspace_project_root(), "");
	const char *corpus_root = sp_or(session_workspace_corpus_root(), "");
	struct workspace *workspace = session_workspace_workspace();
	struct sp_strv *rows = sp_strv_new();
	struct sp_err_state *pending;
	struct spinner *spinner;
	const char *cwd = sp_fs_getcwd();
	const char *summary;
	const char *stored;
	char *standard;
	bool failed;
	size_t i;

	if (!cwd)
		return -1;

	if (sp_startswith(cwd, home))
		cwd = sp_cat("~", cwd + strlen(home), NULL);

	if (sp_empty(thinking)) {
		thinking = startup_banner_thinking_row();

		if (!thinking)
			return -1;
	}

	if (collection && collection->len) {
		summary = startup_banner_corpus_summary(collection);

		if (!summary)
			return -1;
	} else {
		summary = "no RAG";
	}

	stored = session_history_fresh_session() ?
			 "fresh (stored conversation not loaded)" :
			 sp_fmt("%zu messages", spv_len(history));

	sp_strv_push(rows, sp_cat(C_DIM, "model:", C_RST, "    ", sp_or(model_name, ""),
				  " + RAG   ", C_DIM, "thinking:", C_RST, " ", thinking, NULL));
	sp_strv_push(rows, sp_cat(C_DIM, "corpus:", C_RST, "   ", project, sep, summary, sep,
				  sp_fmt("%lld rules", (long long)n_rules), NULL));
	sp_strv_push(rows, sp_cat(C_DIM, "history:", C_RST, "  ", stored,
				  n_mem ? sp_fmt("   %sknowledge:%s %lld", C_DIM, C_RST,
						 (long long)n_mem) :
					  "",
				  NULL));
	sp_strv_push(rows, sp_cat(C_DIM, "tools in:", C_RST, " ", cwd, "  ", C_DIM,
				  "(current directory)", C_RST, NULL));

	/*
	 * Checking the binding verifies the bound document again, which for
	 * a large document takes minutes, not a blink.
	 */

	spinner = spinner_enter(spinner_new("Checking the bound standard…"));
	standard = startup_banner_standard_row();
	failed = !standard && sp_err();
	pending = sp_err_fetch();
	spinner_exit(spinner);
	sp_err_restore(pending);

	if (failed)
		return -1;

	if (standard)
		sp_strv_insert(rows, 2, standard);

	sp_strv_insert(rows, -1, startup_banner_content_row(NULL));
	sp_strv_push(rows, startup_banner_permissions_row(session_workspace_execution_mode()));

	if (workspace && workspace->extra_roots && workspace->extra_roots->len) {
		/* Widening the write boundary must never be silent. */

		sp_strv_push(rows, sp_cat(C_DIM, "writable:", C_RST, " cwd + ",
					  sp_fmt("%zu", workspace->extra_roots->len),
					  " declared corpora ", C_DIM,
					  "(--single-root to restrict to the cwd)", C_RST, NULL));
		sp_strv_push(rows, sp_cat(C_DIM, "readable:", C_RST,
					  " anywhere else by absolute path, read-only ", C_DIM,
					  "(credential stores refused)", C_RST, NULL));
	}

	/*
	 * Information, not an error: with the cwd outside the corpus tree,
	 * the retrieved context may be about another tree than the one the
	 * tools act on.
	 */

	if (!(sp_streq(project_root, corpus_root) ||
	      sp_startswith(project_root, sp_cat(corpus_root, "/", NULL))))
		sp_strv_push(rows, sp_cat(C_DIM, "note: cwd is outside the '", project,
					  "' corpus tree (", corpus_root, ")", C_RST, NULL));

	for (i = 0; i < rows->len; i++)
		sp_print("  %s", rows->items[i]);

	sp_print("%s", "");

	if (operator_input_local_operator_terminal())
		sp_print("  %sLocal !run / !cp / shell commands: direct container Bash; "
			 "outside agent policy and undo. !sandbox uses agent safeguards.%s",
			 C_WARN, C_RST);
	else
		sp_print("  %sRemote/non-interactive !commands: sandboxed.%s", C_DIM, C_RST);

	sp_print("  %s!read !ls !grep !find !edit !cp !run !sandbox !web   %s\n  %s%s\n", C_DIM,
		 sp_join(" ", operator_input_session_commands()),
		 sp_join(" ", operator_input_operator_commands()), C_RST);

	return 0;
}
