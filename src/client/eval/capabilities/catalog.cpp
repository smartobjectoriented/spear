/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A synthetic catalog of external capabilities, and labelled discovery cases.
 *
 * Fifty tools across ten kinds of external system, each declared the way an
 * MCP server would. The first ten hold the answer to every case; the rest are
 * distractors, near and far.
 */

#include <pthread.h>

#include <client/eval/capabilities/catalog.h>

#define STR CATALOG_STR
#define INT CATALOG_INT

/**
 * @brief One parameter of a declared tool.
 */

struct property {
	const char *key;
	const char *kind; /**< JSON schema type. */
	const char *text; /**< Its description. */
};

/**
 * @brief One tool declared in full; unused slots are NULL.
 */

struct declaration {
	const char *name;
	const char *description;
	struct property properties[3];
	const char *required[2];
};

/**
 * @brief One tool of the regular tail: a single `name` parameter.
 */

struct generated {
	const char *area;
	const char *verb;
	const char *text;
};

static const struct declaration declarations[] = {
	/* The ten every case is answered from. */

	{ "issues_search", "Search the issue tracker by text, label or state.",
	  { { "query", STR, "words to match" }, { "state", STR, "open or closed" } },
	  { "query" } },
	{ "issues_create", "Open a new issue in the tracker.",
	  { { "title", STR, "one-line summary" }, { "body", STR, "details" } }, { "title" } },
	{ "ci_pipeline_status", "Result of the latest CI pipeline on a branch.",
	  { { "branch", STR, "branch name" } }, { "branch" } },
	{ "ci_job_log", "Full log of one CI job, for reading why it failed.",
	  { { "job_id", STR, "job identifier" } }, { "job_id" } },
	{ "artifact_latest", "Latest published build artifact of a component: version, URL.",
	  { { "component", STR, "component name" } }, { "component" } },
	{ "wiki_page_read", "Read a page of the team wiki by its title.",
	  { { "title", STR, "page title" } }, { "title" } },
	{ "deploy_status", "Which version is deployed in an environment.",
	  { { "environment", STR, "staging or production" } }, { "environment" } },
	{ "metrics_query", "Time series of a service metric over a window.",
	  { { "metric", STR, "metric name" }, { "window", STR, "e.g. 1h, 24h" } },
	  { "metric" } },
	{ "chat_post_message", "Post a message to a team chat channel.",
	  { { "channel", STR, "channel name" }, { "text", STR, "message" } },
	  { "channel", "text" } },
	{ "review_request_list", "Open code review requests awaiting a reviewer.",
	  { { "repository", STR, "repository name" } }, { "repository" } },

	/* Distractors, near and far. */

	{ "issues_comment", "Add a comment to an existing issue.",
	  { { "issue", INT, "issue number" }, { "text", STR, "comment" } },
	  { "issue", "text" } },
	{ "issues_close", "Close an issue with a resolution.",
	  { { "issue", INT, "issue number" }, { "resolution", STR, "why" } }, { "issue" } },
	{ "ci_pipeline_trigger", "Start a new CI pipeline on a branch.",
	  { { "branch", STR, "branch name" } }, { "branch" } },
	{ "ci_job_retry", "Retry one failed CI job.", { { "job_id", STR, "job" } },
	  { "job_id" } },
	{ "artifact_list", "All published versions of a component.",
	  { { "component", STR, "component name" } }, { "component" } },
	{ "wiki_page_search", "Search the team wiki by text.", { { "query", STR, "words" } },
	  { "query" } },
	{ "wiki_page_update", "Replace the content of a wiki page.",
	  { { "title", STR, "page" }, { "content", STR, "new content" } },
	  { "title", "content" } },
	{ "deploy_rollback", "Roll an environment back to its previous version.",
	  { { "environment", STR, "environment" } }, { "environment" } },
	{ "metrics_alerts", "Alerts currently firing for a service.",
	  { { "service", STR, "service" } }, { "service" } },
	{ "chat_read_channel", "Recent messages of a team chat channel.",
	  { { "channel", STR, "channel" }, { "limit", INT, "how many" } }, { "channel" } },
	{ "review_request_create", "Open a code review request for a branch.",
	  { { "repository", STR, "repository" }, { "branch", STR, "branch" } },
	  { "repository", "branch" } },
	{ "calendar_free_slots", "Free time slots of a person in a date range.",
	  { { "person", STR, "person" }, { "from", STR, "date" }, { "to", STR, "date" } },
	  { "person" } },
	{ "calendar_create_event", "Create a calendar event and invite people.",
	  { { "title", STR, "title" }, { "when", STR, "date and time" },
	    { "attendees", STR, "comma-separated" } },
	  { "title", "when" } },
	{ "inventory_part_lookup", "Stock level and location of a hardware part.",
	  { { "part", STR, "part number" } }, { "part" } },
	{ "inventory_reserve", "Reserve units of a hardware part for a project.",
	  { { "part", STR, "part number" }, { "quantity", INT, "units" } },
	  { "part", "quantity" } },
};

static const struct generated generated[] = {
	{ "license", "check", "Licence terms recorded for a third-party package." },
	{ "license", "report", "Licence report of all dependencies of a product." },
	{ "sbom", "export", "Export the software bill of materials of a release." },
	{ "cve", "lookup", "Known vulnerabilities affecting a package version." },
	{ "hw_lab", "book", "Book a board in the hardware lab for a time slot." },
	{ "hw_lab", "status", "Which lab boards are free, booked or offline." },
	{ "translation", "fetch", "Translated strings of a user-interface catalogue." },
	{ "translation", "push", "Upload new source strings for translation." },
	{ "support", "ticket_read", "Read a customer support ticket." },
	{ "support", "ticket_reply", "Reply to a customer support ticket." },
	{ "release", "notes_draft", "Draft release notes from merged changes." },
	{ "release", "tag", "Create a release tag in a repository." },
	{ "doc_site", "publish", "Publish the documentation site." },
	{ "doc_site", "preview", "Build a preview of the documentation site." },
	{ "access", "request", "Request access to a system for a person." },
	{ "access", "audit", "Who has access to a system." },
	{ "budget", "remaining", "Remaining budget of a project." },
	{ "time", "log", "Log hours against a project." },
	{ "time", "report", "Hours logged on a project over a period." },
	{ "vendor", "contact", "Contact details of a component vendor." },
	{ "vendor", "order_status", "Status of an order placed with a vendor." },
	{ "energy", "usage", "Energy use of a test rack over a window." },
	{ "backup", "status", "Last backup of a server and its result." },
	{ "backup", "restore", "Restore a server from a backup." },
	{ "dns", "lookup", "DNS records of an internal host name." },
};

static const struct catalog_case cases[] = {
	{ "Is there already an issue about the UART driver dropping bytes?", "issues_search" },
	{ "Open a ticket saying the bootloader hangs on cold start.", "issues_create" },
	{ "Did the CI pass on branch feature/dma?", "ci_pipeline_status" },
	{ "Why did CI job 4711 fail? Show me what it printed.", "ci_job_log" },
	{ "What is the newest published build of the sensor-hub component?",
	  "artifact_latest" },
	{ "What does our wiki page 'Board bring-up' say about the clock setup?",
	  "wiki_page_read" },
	{ "Which firmware version is running in production right now?", "deploy_status" },
	{ "How did request latency of the gateway service evolve over the last day?",
	  "metrics_query" },
	{ "Tell the #firmware channel that the nightly build is fixed.", "chat_post_message" },
	{ "Which code reviews in the kernel repository are still waiting for someone?",
	  "review_request_list" },
	{ "Find issues mentioning a watchdog reset that are still open.", "issues_search" },
	{ "What did the last pipeline on main report?", "ci_pipeline_status" },
};

static pthread_once_t once = PTHREAD_ONCE_INIT;
static sp_val *tools;
static Vec *case_table;

/**
 * @brief Builds one tool declaration.
 *
 * @param name         Name of the tool.
 * @param description  What it does.
 * @param properties   Its parameters, in order.
 * @param n_properties Number of parameters.
 * @param required     Keys of the mandatory parameters.
 * @param n_required   Number of mandatory parameters.
 * @return {"name", "description", "inputSchema"}, the schema being an object
 *         schema over the parameters.
 */

static sp_val *tool(const char *name, const char *description,
		    const struct property *properties, size_t n_properties,
		    const char *const *required, size_t n_required)
{
	sp_val *props = spv_dict();
	sp_val *needed = spv_list();
	size_t i;

	for (i = 0; i < n_properties; i++)
		spv_set(props, properties[i].key,
			spv_dict_of("type", spv_str(properties[i].kind), "description",
				    spv_str(properties[i].text), NULL));

	for (i = 0; i < n_required; i++)
		spv_append(needed, spv_str(required[i]));

	return spv_dict_of("name", spv_str(name), "description", spv_str(description),
			   "inputSchema",
			   spv_dict_of("type", spv_str("object"), "properties", props,
				       "required", needed, NULL),
			   NULL);
}

/**
 * @brief Tells whether a tool name is among the first tools of the catalog.
 *
 * @param name   Name looked for.
 * @param count  Number of tools considered, from the head.
 * @return true when one of them carries the name.
 */

static bool among_first(const char *name, size_t count)
{
	size_t i;

	for (i = 0; i < count && i < spv_len(::tools); i++) {
		if (sp_streq(spv_get_str(spv_at(::tools, (int64_t)i), "name"), name))
			return true;
	}

	return false;
}

/**
 * @brief Builds the two tables and checks what the benches rely on.
 *
 * Fifty tools, fifty distinct names, and every case answered from the first
 * ten: the nested families would otherwise not measure what they claim.
 */

static void build(void)
{
	static const struct property subject = { "name", STR, "subject" };
	static const char *const subject_required[] = { "name" };
	Set *names = Set::create();
	sp_val *item;
	size_t i;

	::tools = spv_list();

	for (i = 0; i < SP_ARRAY_LEN(declarations); i++) {
		const struct declaration *d = &declarations[i];
		size_t n_properties = 0;
		size_t n_required = 0;

		while (n_properties < SP_ARRAY_LEN(d->properties) &&
		       d->properties[n_properties].key)
			n_properties++;

		while (n_required < SP_ARRAY_LEN(d->required) && d->required[n_required])
			n_required++;

		spv_append(::tools, tool(d->name, d->description, d->properties, n_properties,
				       d->required, n_required));
	}

	for (i = 0; i < SP_ARRAY_LEN(generated); i++)
		spv_append(::tools, tool(sp_fmt("%s_%s", generated[i].area, generated[i].verb),
				       generated[i].text, &subject, 1, subject_required, 1));

	case_table = Vec::create();

	for (i = 0; i < SP_ARRAY_LEN(::cases); i++)
		case_table->push((void *)&::cases[i]);

	SPV_LIST_FOREACH(::tools, item)
		Set::add(names, spv_get_str(item, "name"));

	if (spv_len(::tools) != 50 || Set::len(names) != 50)
		sp_panic("catalog: fifty ::tools with distinct names are expected");

	for (i = 0; i < SP_ARRAY_LEN(::cases); i++) {
		if (!among_first(::cases[i].target, 10))
			sp_panic("catalog: case target %s is not among the first ten ::tools",
				 ::cases[i].target);
	}
}

/**
 * @brief Gives the fifty tool declarations, the ten every case is answered from first.
 *
 * Built and checked on first use: fifty tools, fifty distinct names, and
 * every case's target among the first ten.
 *
 * @return The shared list of dicts {"name", "description", "inputSchema"},
 *         the schema being an object schema with "properties" and
 *         "required"; not to be modified.
 */

const sp_val *Catalog::tools(void)
{
	pthread_once(&once, build);

	return ::tools;
}

/**
 * @brief Gives the labelled discovery cases.
 *
 * @return The shared table (struct catalog_case *); not to be modified.
 */

const Vec *Catalog::cases(void)
{
	pthread_once(&once, build);

	return case_table;
}
