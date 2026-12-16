/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Writes client/local.conf from what this machine already has: the state
 * directory, the private tree and the pinned embedding host. What stands
 * below the local marker is carried over unchanged.
 */

#include <client/spear-setup/machine_config.h>

#include <unistd.h>

#include <client/retrieval/embedding.h>
#include <common/sp_args.h>
#include <common/sp_difflib.h>
#include <common/sp_fs.h>
#include <common/sp_term.h>
#include <common/sp_time.h>
#include <client/standard/standard_vector_index.h>

SP_EXC_DEFINE(ConfigureError, RuntimeError);
SP_EXC_DEFINE(HostUnreachable, ConfigureError);

const struct machine_config_private_dir
	machine_config_private_dirs[MACHINE_CONFIG_PRIVATE_DIRS_LEN] = {
	{ "SPEAR_RULES_DIR", "rules.d" },
	{ "SPEAR_SKILLS_DIR", "skills" },
	{ "SPEAR_BENCH_DIR", "benches" },
};

/**
 * @brief The client directory of this install.
 *
 * @return Its resolved path.
 */

const char *machine_config_app_dir(void)
{
	return sp_path_resolve(sp_app_dir(), false);
}

/**
 * @brief The repository that holds the client directory.
 *
 * @return Its path.
 */

const char *machine_config_repo(void)
{
	return sp_path_dirname(machine_config_app_dir());
}

/**
 * @brief The file written by default: local.conf in the client directory.
 *
 * @return Its path.
 */

const char *machine_config_target(void)
{
	return sp_path_join(machine_config_app_dir(), "local.conf", NULL);
}

/**
 * @brief The file a former version wrote: machine.env in the client directory.
 *
 * @return Its path.
 */

const char *machine_config_legacy_target(void)
{
	return sp_path_join(machine_config_app_dir(), "machine.env", NULL);
}

/**
 * @brief The commented menu seeded below the marker: local.conf.example.
 *
 * @return Its path.
 */

const char *machine_config_example(void)
{
	return sp_path_join(machine_config_app_dir(), "local.conf.example", NULL);
}

/**
 * @brief Reads what `main` resolves to for a model in this machine's Hub cache.
 *
 * @param model  Model identifier, "organisation/name".
 * @param env    Environment the cache directory is resolved from, name ->
 *               value (const char *); NULL for the process's own.
 * @return The revision; NULL when the cache does not hold the model.
 */

const char *machine_config_local_revision(const char *model, const Map *env)
{
	const char *path = sp_path_join(embedding_hub_cache_dir(env),
					sp_cat("models--", sp_replace(model, "/", "--"), NULL),
					"refs", "main", NULL);
	const char *text = sp_fs_read_text(path);

	if (!text) {
		if (sp_err_is(&OSError))
			sp_err_clear();

		return NULL;
	}

	text = sp_strip(text);

	return *text ? text : NULL;
}

/**
 * @brief Tells whether a tree holds one of the private resource directories.
 *
 * @param tree  The tree.
 * @return Whether rules.d, skills or benches is a directory in it.
 */

static bool holds_private_dir(const char *tree)
{
	size_t i;

	for (i = 0; i < MACHINE_CONFIG_PRIVATE_DIRS_LEN; i++)
		if (sp_fs_is_dir(sp_path_join(tree, machine_config_private_dirs[i].name, NULL)))
			return true;

	return false;
}

/**
 * @brief Finds the private tree.
 *
 * As named, else a sibling spear-private/ of the repository, else none. A
 * tree counts when it holds at least one of the resource directories.
 *
 * @param private_  The tree's path; NULL to look for the sibling; "" for no
 *                  private tree at all.
 * @return The resolved path, or NULL when there is none. NULL is also the
 *         failure value: test sp_err().
 * @exception ConfigureError when the named tree holds none of the resource
 *            directories.
 */

const char *machine_config_detect_private(const char *private_)
{
	const char *candidate;

	if (private_ && !*private_)
		return NULL;

	candidate = private_ ? sp_path_expanduser(private_) :
			       sp_path_join(sp_path_dirname(machine_config_repo()), "spear-private",
					    NULL);

	if (holds_private_dir(candidate))
		return sp_path_resolve(candidate, false);

	if (private_)
		sp_raise(&ConfigureError, "%s holds none of rules.d, skills, benches", candidate);

	return NULL;
}

/**
 * @brief Asks the host for its revision through the standard index's probe.
 *
 * @param ctx     Unused.
 * @param model   Model identifier.
 * @param target  ssh destination of the host.
 * @return The revision, or NULL; test sp_err().
 */

static const char *probe_remote(void *ctx, const char *model, const char *target)
{
	return standard_vector_index_remote_model_revision(model, target);
}

/**
 * @brief Finds the embedding model, its pinned revision and its host.
 *
 * @param remote_revision  Asks the host for its revision; NULL for the real
 *                         probe over ssh.
 * @param ctx              Context of `remote_revision`.
 * @param verify           Whether the host is asked; when false the result
 *                         says so.
 * @return A dict with "model", "revision", "target" and "verified", or NULL
 *         when no host is configured. NULL is also the failure value: test
 *         sp_err().
 * @exception ConfigureError when the model is not in this machine's cache, or
 *            the two ends resolve it to different revisions.
 * @exception HostUnreachable when the host does not answer.
 */

sp_val *machine_config_detect_embedding(machine_config_remote_revision_fn remote_revision,
					void *ctx, bool verify)
{
	const char *target = embedding_remote_target();
	const char *model, *here, *there;

	if (sp_empty(target))
		return NULL;

	model = embedding_active_model();
	here = machine_config_local_revision(model, NULL);

	if (!here) {
		sp_raise(&ConfigureError, "%s is not in this machine's Hub cache (%s); queries "
			 "embed here, so it must be", model, embedding_hub_cache_dir(NULL));

		return NULL;
	}

	if (!verify)
		return spv_dict_of("model", spv_str(model), "revision", spv_str(here),
				   "target", spv_str(target), "verified", spv_bool(false), NULL);

	if (!remote_revision)
		remote_revision = probe_remote;

	there = remote_revision(ctx, model, target);

	if (!there && sp_err()) {
		char *msg;

		if (!sp_err_is(&RuntimeError))
			return NULL;

		msg = sp_fmt("%s -- connect to it (VPN?) or pass --no-embed", sp_err_msg());
		sp_err_clear();
		sp_raise(&HostUnreachable, "%s", msg);

		return NULL;
	}

	if (!sp_streq(there, here)) {
		sp_raise(&ConfigureError, "%s resolves to %s here and to %s on %s; the vectors "
			 "would not match the revision they are stamped with. Align the two "
			 "caches, then run this again", model, here, there ? there : "nothing",
			 target);

		return NULL;
	}

	return spv_dict_of("model", spv_str(model), "revision", spv_str(here),
			   "target", spv_str(target), "verified", spv_bool(true), NULL);
}

/**
 * @brief Renders the configuration file.
 *
 * @param state     The state directory.
 * @param private_  The private tree, or NULL.
 * @param embed     The embedding as machine_config_detect_embedding() gives
 *                  it, or NULL.
 * @param local     What goes below the local marker; NULL reads as "".
 * @param now       Generation time; NULL for the current local time, to the
 *                  second, in ISO 8601.
 * @return The file's text.
 */

char *machine_config_render(const char *state, const char *private_, const sp_val *embed,
			    const char *local, const char *now)
{
	Strv *lines = Strv::create();
	size_t i;

	if (sp_empty(now)) {
		Datetime dt = Datetime::now(false);

		now = dt.isoformat('T', "seconds");
	}

	lines->push(sp_fmt("%s on %s.", MACHINE_CONFIG_GENERATED, now));
	lines->push("# This machine's local configuration, read by spear-chat, "
			    "spear-corpus and");
	lines->push("# scripts/docker/build.sh. Not tracked. Regenerate it rather than "
			    "edit it;");
	lines->push("# put hand-made settings below the local-additions marker at the "
			    "end.");
	lines->push("");
	lines->push("# Where sessions accumulate: history, memories, audit, the standard "
			    "store.");
	lines->push(sp_fmt("export SPEAR_STATE_DIR=\"%s\"", state));
	lines->push("");

	if (private_) {
		const char *engagement = sp_path_join(private_, "engagement.env", NULL);

		lines->push(sp_fmt("# The deployment's own content, from %s.", private_));

		for (i = 0; i < MACHINE_CONFIG_PRIVATE_DIRS_LEN; i++) {
			const char *dir = sp_path_join(private_, machine_config_private_dirs[i].name,
						       NULL);

			if (sp_fs_is_dir(dir))
				lines->push(sp_fmt("export %s=%s",
							   machine_config_private_dirs[i].var, dir));
		}

		if (sp_fs_is_file(engagement))
			lines->push(sp_fmt("[ -r %s ] && . %s", engagement, engagement));

		lines->push("");
	} else {
		lines->push("# No private tree: rules, skills and benches are the in-tree "
				    "ones.");
		lines->push("");
	}

	if (embed) {
		lines->push("# Document embedding for normative standards, on the GPU host. "
				    "The");
		lines->push("# revision is what both ends' Hub caches resolve `main` to. A "
				    "PUBLIC");
		lines->push("# standard is embedded there; a licensed one never leaves this "
				    "machine");
		lines->push("# unless an ingest/rebuild passes --allow-offload.");
		lines->push(sp_fmt("export SPEAR_STANDARD_EMBED_MODEL=%s",
					   spv_to_str(spv_get(embed, "model"))));
		lines->push(sp_fmt("export SPEAR_STANDARD_EMBED_REVISION=%s",
					   spv_to_str(spv_get(embed, "revision"))));
		lines->push(sp_fmt("export SPEAR_STANDARD_EMBED_REMOTE=%s",
					   spv_to_str(spv_get(embed, "target"))));
		lines->push("");
	} else {
		lines->push("# No embedding host: standards are searched lexically.");
		lines->push("");
	}

	lines->push("# Retrieval mode and structural completion are set per document");
	lines->push("# (/standard retrieval), not here: exported, they would override "
			    "every");
	lines->push("# document for every session.");
	lines->push("");
	lines->push(MACHINE_CONFIG_LOCAL_MARKER);

	if (local && *sp_strip(local))
		lines->push(sp_strip_chars(local, "\n"));

	return sp_cat(sp_join("\n", lines), "\n", NULL);
}

/**
 * @brief Extracts what an existing file holds below the local marker.
 *
 * @param text  The file's text.
 * @return That part without its surrounding newlines; "" without a marker.
 */

char *machine_config_split_local(const char *text)
{
	ssize_t at = sp_find(text, MACHINE_CONFIG_LOCAL_MARKER);

	if (at < 0)
		return sp_strdup("");

	return sp_strip_chars(text + at + strlen(MACHINE_CONFIG_LOCAL_MARKER), "\n");
}

/**
 * @brief Gives the lines to compare, without the generation timestamp.
 *
 * @param text  A configuration file's text.
 * @return Its lines, the generated-on line left out.
 */

static Strv *comparable(const char *text)
{
	Strv *lines = sp_splitlines(text, false);
	Strv *out = Strv::create();
	size_t i;

	for (i = 0; i < lines->len; i++)
		if (!sp_startswith(lines->items[i], MACHINE_CONFIG_GENERATED))
			out->push(lines->items[i]);

	return out;
}

/**
 * @brief Declares the command line of spear-configure.
 *
 * @return The parser.
 */

static Args *parser(void)
{
	struct sp_args_parser_opt popts = {
		.prog = "spear-configure",
		.description = "Write client/local.conf from what this machine has.",
	};
	Args *ap = Args::create(&popts);

	ap->add("--check", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "say whether local.conf still matches; write nothing" }));
	ap->add("--yes", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "replace a differing machine.env without asking" }));
	ap->add("--private", SP_TEMP(struct sp_args_opt, {
		.help = "the private tree (default: a sibling spear-private/)", .metavar = "DIR" }));
	ap->add("--no-private", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "configure without a private tree" }));
	ap->add("--state", SP_TEMP(struct sp_args_opt, {
		.help = "session state directory (default: " MACHINE_CONFIG_DEFAULT_STATE ")",
		.metavar = "DIR" }));
	ap->add("--no-embed", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "leave the embedding host out" }));
	ap->add("--output", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(machine_config_target()), .metavar = "FILE" }));

	return ap;
}

/**
 * @brief Finds the private tree and the embedding, as the command line asks.
 *
 * A host that does not answer is tolerated by a check, which then compares
 * this machine's own revision.
 *
 * @param args             The parsed options.
 * @param remote_revision  The host probe, or NULL.
 * @param ctx              Its context.
 * @param private_         Receives the private tree, or NULL.
 * @param embed            Receives the embedding, or NULL.
 * @return 0; -1 with a pending error.
 */

static int detect(const sp_val *args, machine_config_remote_revision_fn remote_revision,
		  void *ctx, const char **private_, sp_val **embed)
{
	*private_ = machine_config_detect_private(
		spv_truthy(spv_get(args, "no_private")) ? "" :
							  spv_str_or(spv_get(args, "private"), NULL));
	if (!*private_ && sp_err())
		return -1;

	*embed = NULL;

	if (spv_truthy(spv_get(args, "no_embed")))
		return 0;

	*embed = machine_config_detect_embedding(remote_revision, ctx, true);

	if (!*embed && sp_err_is(&HostUnreachable)) {
		if (!spv_truthy(spv_get(args, "check")))
			return -1;

		sp_eprint("   !! %s", sp_err_msg());
		sp_err_clear();
		*embed = machine_config_detect_embedding(NULL, NULL, false);
	}

	return !*embed && sp_err() ? -1 : 0;
}

/**
 * @brief Runs spear-configure once the options are parsed.
 *
 * @param args             The parsed options.
 * @param remote_revision  The host probe, or NULL.
 * @param ctx              Its context.
 * @param in               Stream the confirmation is read from.
 * @return The exit status; -1 with a pending error.
 */

static int run(const sp_val *args, machine_config_remote_revision_fn remote_revision, void *ctx,
	       FILE *in)
{
	const char *target = spv_str_or(spv_get(args, "output"), machine_config_target());
	const char *name = sp_path_basename(target);
	const char *private_, *existing = NULL, *state, *local, *text, *diff;
	sp_val *embed;

	if (detect(args, remote_revision, ctx, &private_, &embed) < 0) {
		if (!sp_err_is(&ConfigureError))
			return -1;

		sp_eprint("spear-configure: %s", sp_err_msg());
		sp_err_clear();

		return 2;
	}

	if (sp_fs_exists(target)) {
		existing = sp_fs_read_text(target);
		if (!existing)
			return -1;
	}

	state = spv_str_or(spv_get(args, "state"), NULL);
	if (sp_empty(state))
		state = sp_env_get("SPEAR_STATE_DIR", NULL);
	if (sp_empty(state))
		state = MACHINE_CONFIG_DEFAULT_STATE;

	/*
	 * Below the marker: an existing file's own additions, else those of a
	 * legacy machine.env, else the commented menu of local.conf.example.
	 */

	if (existing) {
		local = machine_config_split_local(existing);
	} else if (sp_streq(name, "local.conf") && sp_fs_exists(machine_config_legacy_target())) {
		const char *legacy = sp_fs_read_text(machine_config_legacy_target());

		if (!legacy)
			return -1;

		local = machine_config_split_local(legacy);
		sp_print("   adopting  %s -> %s (its settings carried over; it is no longer read)",
			 sp_path_basename(machine_config_legacy_target()), name);
	} else if (sp_streq(name, "local.conf") && sp_fs_exists(machine_config_example())) {
		const char *example = sp_fs_read_text(machine_config_example());

		if (!example)
			return -1;

		local = machine_config_split_local(example);
	} else {
		local = "";
	}

	text = machine_config_render(state, private_, embed, local, NULL);

	sp_print("   state     %s", state);
	sp_print("   private   %s", private_ ? private_ : "(none: in-tree rules, skills, benches)");

	if (embed)
		sp_print("   embedding %s@%s on %s%s", spv_to_str(spv_get(embed, "model")),
			 sp_cpslice(spv_to_str(spv_get(embed, "revision")), 0, 12),
			 spv_to_str(spv_get(embed, "target")),
			 spv_truthy(spv_get(embed, "verified")) ?
				 "" :
				 "  (this machine's cache only: host not asked)");
	else
		sp_print("   embedding (none: lexical search only)");

	if (existing && Strv::eq(comparable(existing), comparable(text))) {
		sp_print("%s is up to date.", target);

		return 0;
	}

	diff = sp_join("", sp_unified_diff(sp_splitlines(existing ? existing : "", true),
					   sp_splitlines(text, true),
					   sp_fmt("%s (current)", target),
					   sp_fmt("%s (generated)", target), NULL, NULL, 3, NULL));

	if (spv_truthy(spv_get(args, "check"))) {
		sp_print("%s", *diff ? diff : sp_fmt("%s does not exist.", target));

		return 1;
	}

	if (existing) {
		/*
		 * Written once by hand, a file holds what nothing here can
		 * derive; the diff shows what regenerating would drop.
		 */

		sp_print("%s", diff);

		if (!spv_truthy(spv_get(args, "yes"))) {
			const char *answer;

			if (!sp_term_isatty(fileno(in))) {
				sp_eprint("spear-configure: machine.env differs; rerun with --yes "
					  "to replace it");

				return 1;
			}

			fputs("Replace it? The current file is kept as machine.env.bak [y/N] ",
			      stdout);
			fflush(stdout);

			answer = sp_file_readline(in);
			answer = sp_lower(sp_strip(answer ? answer : ""));

			if (!sp_streq(answer, "y") && !sp_streq(answer, "yes") &&
			    !sp_streq(answer, "o") && !sp_streq(answer, "oui")) {
				sp_print("Left as it is.");

				return 1;
			}
		}

		if (sp_fs_write_text(sp_cat(target, ".bak", NULL), existing) < 0)
			return -1;
	}

	if (sp_fs_write_text(target, text) < 0)
		return -1;

	sp_print("Wrote %s.", target);

	return 0;
}

/**
 * @brief Runs spear-configure with an injectable host probe and input.
 *
 * `--check` compares and writes nothing; `--yes` replaces a differing file
 * without asking; `--private DIR` and `--no-private` choose the private tree;
 * `--state DIR` the state directory; `--no-embed` leaves the embedding host
 * out; `--output FILE` names the file written. A differing file is shown as a
 * diff and kept beside the new one with a ".bak" suffix.
 *
 * @param argv             The program's arguments, without its name.
 * @param remote_revision  Asks the host for its revision; NULL for the real
 *                         probe over ssh.
 * @param ctx              Context of `remote_revision`.
 * @param in               Stream the confirmation is read from; NULL for the
 *                         standard input.
 * @return The exit status: 0 when the file is written or up to date, 1 when
 *         it differs and was left, 2 when the configuration cannot be derived.
 */

int machine_config_main_ex(const Strv *argv,
			   machine_config_remote_revision_fn remote_revision, void *ctx, FILE *in)
{
	sp_val *args = parser()->parse(argv);
	int code;

	if (!args)
		return Args::exit_code();

	code = run(args, remote_revision, ctx, in ? in : stdin);

	if (code < 0) {
		sp_eprint("%s", sp_err_format());
		sp_err_clear();

		return 1;
	}

	return code;
}

/**
 * @brief Entry point of the spear-configure program.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status, as machine_config_main_ex() gives it.
 */

int machine_config_main(int argc, char **argv)
{
	return machine_config_main_ex(Strv::slice(sp_app_argv(), 1, INT64_MAX), NULL, NULL,
				      NULL);
}
