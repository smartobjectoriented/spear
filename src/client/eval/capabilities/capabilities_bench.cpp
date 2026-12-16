/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Benchmarks for external capability exposure: the model-visible cost of a
 * family, whether a model finds the right capability in an index, and the
 * latency of a provider.
 */

#include <time.h>

#include <client/eval/capabilities/capabilities_bench.h>
#include <client/eval/capabilities/catalog.h>
#include <client/harness/capabilities.h>
#include <client/harness/capability_gateway.h>
#include <client/harness/mcp/mcp_provider.h>
#include <common/sp_args.h>
#include <common/sp_http.h>
#include <common/sp_re.h>

const int64_t capabilities_bench_sizes[CAPABILITIES_BENCH_SIZES_LEN] = { 5, 10, 25, 50 };

/**
 * @brief Reads a monotonic clock with sub-microsecond resolution.
 *
 * @return Seconds since an arbitrary origin.
 */

static double perf_counter(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);

	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/**
 * @brief Orders two doubles held by pointer, for sorting.
 *
 * @param a    First value.
 * @param b    Second value.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a is below, equal to or above b.
 */

static int compare_seconds(const void *a, const void *b, void *ctx)
{
	double x = *(const double *)a;
	double y = *(const double *)b;

	return (x > y) - (x < y);
}

/**
 * @brief Gives the median of a series of durations.
 *
 * @param values  The durations (double *), at least one.
 * @return The middle value, or the mean of the two middle ones.
 */

static double median(const Vec *values)
{
	Vec *sorted = values->copy();
	size_t n = sorted->len;

	sorted->sort(compare_seconds, NULL);

	if (n % 2)
		return *SP_VEC_AT(double, sorted, n / 2);

	return (*SP_VEC_AT(double, sorted, n / 2 - 1) + *SP_VEC_AT(double, sorted, n / 2)) / 2;
}

/**
 * @brief Gives the largest of a series of durations.
 *
 * @param values  The durations (double *), at least one.
 * @return The maximum.
 */

static double maximum(const Vec *values)
{
	double best = *SP_VEC_AT(double, values, 0);
	size_t i;

	for (i = 1; i < values->len; i++) {
		if (*SP_VEC_AT(double, values, i) > best)
			best = *SP_VEC_AT(double, values, i);
	}

	return best;
}

/**
 * @brief Records one duration in a series.
 *
 * @param values   The series (double *).
 * @param seconds  The duration.
 */

static void record(Vec *values, double seconds)
{
	double *slot = SP_NEW(double);

	*slot = seconds;
	values->push(slot);
}

/**
 * @brief Posts a JSON body and reads the JSON answer.
 *
 * @param url      Address posted to.
 * @param body     The request body.
 * @param timeout  Seconds allowed.
 * @return The decoded answer; NULL with a pending error on failure.
 * @exception HTTPStatusError when the server answers with an error status.
 */

static sp_val *post_json(const char *url, const sp_val *body, double timeout)
{
	HttpResp *response;

	response = sp_http_post_json(url, body, NULL, timeout);

	if (!response || sp_http_raise_for_status(response) < 0)
		return NULL;

	return response->json();
}

/**
 * @brief Strips the trailing slashes of a base URL.
 *
 * @param url  The URL; NULL raises as calling a method on None does.
 * @return The URL without trailing slashes; NULL with a pending error.
 * @exception AttributeError when the URL is NULL.
 */

static char *base_url(const char *url)
{
	if (!url)
		return static_cast<char*>(sp_raise(&AttributeError, "'NoneType' object has no attribute 'rstrip'"));

	return sp_rstrip_chars(url, "/");
}

/**
 * @brief Gives the directory of this bench in the application tree.
 *
 * @return The directory, two levels below the application directory.
 */

const char *CapabilitiesBench::here(void)
{
	static const char *here;

	if (!here)
		here = sp_app_file("eval/capabilities");

	return here;
}

/**
 * @brief Gives the provider every catalog tool is attributed to.
 *
 * @return The shared configuration: provider "ops" over stdio, with every
 *         catalog tool declared read-only.
 */

const ProviderConfig *CapabilitiesBench::provider(void)
{
	static ProviderConfig *provider;
	const sp_val *tool;

	if (provider)
		return provider;

	provider = ProviderConfig::create("ops", "stdio");
	provider->command = Strv::of("none", NULL);
	provider->read = Set::create();

	SPV_LIST_FOREACH(Catalog::tools(), tool)
		Set::add(provider->read, spv_get_str(tool, "name"));

	return provider;
}

/**
 * @brief Builds the capabilities of the first tools of the catalog.
 *
 * @param size  Number of tools taken from the head of the catalog.
 * @return The capabilities (CapabilitiesCapability *), provenance
 *         "catalog"; NULL with a pending error on failure.
 * @exception CapabilityError when a declaration's schema is not an object schema.
 */

Vec *CapabilitiesBench::family(int64_t size)
{
	const sp_val *tools = Catalog::tools();
	Vec *items = Vec::create();
	int64_t i;

	for (i = 0; i < size && i < (int64_t)spv_len(tools); i++) {
		sp_val *tool = spv_at(tools, i);
		CapabilitiesCapability *item;

		item = capabilities_capability(CapabilitiesBench::provider(),
					       spv_get_str(tool, "name"),
					       spv_get_str(tool, "description"),
					       spv_get(tool, "inputSchema"), "catalog");

		if (!item)
			return NULL;

		items->push(item);
	}

	return items;
}

/**
 * @brief Counts tokens with the harness's own estimate.
 *
 * @param ctx   Unused.
 * @param text  The text.
 * @return The estimate.
 */

static int64_t estimate_tokens(void *ctx, const char *text)
{
	return capabilities_estimate(text);
}

/**
 * @brief Counts tokens with a model server's tokenizer.
 *
 * @param ctx   Base URL of the server, a string.
 * @param text  The text.
 * @return The number of tokens; -1 with a pending error on failure.
 * @exception KeyError when the answer holds no "tokens".
 */

static int64_t endpoint_tokens(void *ctx, const char *text)
{
	char *url = base_url(static_cast<const char*>(ctx));
	sp_val *answer;

	if (!url)
		return -1;

	answer = post_json(sp_cat(url, "/tokenize", NULL),
			   spv_dict_of("content", spv_str(text), NULL), 30);

	if (!answer)
		return -1;

	if (!spv_has(answer, "tokens"))
		return SP_RAISE_INT(&KeyError, "'tokens'");

	return (int64_t)spv_len(spv_get(answer, "tokens"));
}

/**
 * @brief Chooses how tokens are counted.
 *
 * @param url  Base URL of a model server whose /tokenize endpoint counts;
 *             NULL or "" for the harness's own estimate.
 * @param ctx  Receives the context to pass to the function returned.
 * @return The counting function. The endpoint variant raises what the HTTP
 *         request raises, and KeyError when the answer holds no "tokens".
 */

capabilities_bench_count_fn CapabilitiesBench::counter(const char *url, void **ctx)
{
	if (sp_empty(url)) {
		*ctx = NULL;

		return estimate_tokens;
	}

	*ctx = (void *)url;

	return endpoint_tokens;
}

/**
 * @brief Prints the token cost of each family size under both exposures.
 *
 * @param url  As CapabilitiesBench::counter().
 * @return 0; -1 with a pending error on failure.
 */

int CapabilitiesBench::tokens_bench(const char *url)
{
	void *ctx;
	capabilities_bench_count_fn count = CapabilitiesBench::counter(url, &ctx);
	size_t i;

	printf("tokens (%s):\n", sp_empty(url) ? "estimate, chars/3" : "model tokenizer");
	printf("  size  policy-mode  full-schemas  index  index+1-described  saving-initial\n");

	for (i = 0; i < CAPABILITIES_BENCH_SIZES_LEN; i++) {
		int64_t size = capabilities_bench_sizes[i];
		Vec *items = CapabilitiesBench::family(size);
		int64_t full, index, one;

		if (!items)
			return -1;

		full = count(ctx, capabilities_render(items, CAPABILITIES_DIRECT));

		if (full < 0)
			return -1;

		index = count(ctx, capabilities_render(items, CAPABILITIES_INDEXED));

		if (index < 0)
			return -1;

		one = count(ctx, capabilities_described(static_cast<const CapabilitiesCapability*>(Vec::at(items, 0))));

		if (one < 0)
			return -1;

		one += index;

		if (full == 0)
			return SP_RAISE_INT(&ZeroDivisionError, "division by zero");

		printf("  %4lld  %11s  %12lld  %5lld  %17lld  %13.0f%%\n", (long long)size,
		       capabilities_exposure(items), (long long)full, (long long)index,
		       (long long)one, 100 * (1 - (double)index / (double)full));
	}

	return 0;
}

/**
 * @brief Asks a model one question, deterministically, for a short answer.
 *
 * @param url       Base URL of an OpenAI-compatible server.
 * @param name      Model name.
 * @param system    System prompt.
 * @param question  User message.
 * @return The answer's text, "" when the model gave none; NULL with a
 *         pending error when the request fails or its answer is malformed.
 */

char *CapabilitiesBench::ask(const char *url, const char *name, const char *system,
			     const char *question)
{
	char *base = base_url(url);
	sp_val *body, *reply, *message;

	if (!base)
		return NULL;

	body = spv_dict_of(
		"model", spv_str(name), "temperature", spv_int(0), "max_tokens", spv_int(40),
		"messages",
		spv_list_of(2,
			    spv_dict_of("role", spv_str("system"), "content", spv_str(system),
					NULL),
			    spv_dict_of("role", spv_str("user"), "content", spv_str(question),
					NULL)),
		NULL);
	reply = post_json(sp_cat(base, "/v1/chat/completions", NULL), body, 120);

	if (!reply)
		return NULL;

	message = spv_get(spv_at(spv_get(reply, "choices"), 0), "message");

	if (!spv_is_dict(message) || !spv_has(message, "content"))
		return static_cast<char*>(sp_raise(&KeyError, "'content'"));

	return sp_strdup(spv_str_or(spv_get(message, "content"), ""));
}

/**
 * @brief Prints how often a model picks the right capability from an index.
 *
 * For 10, 25 and 50 capabilities, every catalog case is asked; the answer is
 * scored as the gateway would resolve it: a full id, or a bare name taken to
 * belong to the bench provider. Mistakes are listed.
 *
 * @param url   Base URL of an OpenAI-compatible server.
 * @param name  Model name.
 * @return 0; -1 with a pending error on failure.
 */

int CapabilitiesBench::discovery_bench(const char *url, const char *name)
{
	static const int64_t sizes[] = { 10, 25, 50 };
	const Vec *cases = Catalog::cases();
	size_t s, i;

	printf("discovery (which capability would be described first):\n");

	for (s = 0; s < SP_ARRAY_LEN(sizes); s++) {
		Vec *items = CapabilitiesBench::family(sizes[s]);
		Strv *mistakes = Strv::create();
		char *system;
		int64_t right = 0;

		if (!items)
			return -1;

		system = sp_cat("You are a coding agent working in a software project.",
				capabilities_render(items, CAPABILITIES_INDEXED), NULL);

		for (i = 0; i < cases->len; i++) {
			const struct catalog_case *item = static_cast<const struct catalog_case*>(Vec::at(cases, (int64_t)i));
			Strv *found;
			const char *chosen;
			char *answer;

			answer = CapabilitiesBench::ask(
				url, name, system,
				sp_cat(item->question,
				       "\n\nWhich capability would you describe first to do "
				       "this? Reply with its id only.",
				       NULL));

			if (!answer)
				return -1;

			/*
			 * Scored as the gateway would resolve it: a full id, or a bare
			 * name that exactly one capability carries.
			 */

			found = Re::findall_p("[\\w.-]+(?:/[\\w.-]+)?", 0, answer);
			chosen = found && found->len ? Strv::at(found, 0) : "";

			if (!sp_contains(chosen, "/"))
				chosen = sp_cat("ops/", chosen, NULL);

			if (sp_streq(chosen, sp_cat("ops/", item->target, NULL)))
				right++;
			else
				mistakes->push(
					     sp_fmt("%s: chose %s, expected ops/%s",
						    sp_repr(sp_cpslice(item->question, 0, 60)),
						    chosen, item->target));
		}

		printf("  %3lld capabilities: %lld/%zu correct\n", (long long)sizes[s],
		       (long long)right, cases->len);

		for (i = 0; i < mistakes->len; i++)
			printf("      %s\n", Strv::at(mistakes, (int64_t)i));
	}

	return 0;
}

/**
 * @brief Starts an MCP provider for the gateway's registry.
 *
 * @param ctx     Unused.
 * @param config  Registration of the provider.
 * @param cwd     Directory the server starts in; NULL inherits.
 * @return The provider.
 */

static CapabilityProvider *provider_for(void *ctx, const ProviderConfig *config,
						const char *cwd)
{
	return McpProvider::provider_for(config, cwd);
}

/**
 * @brief Prints the median and maximum latency of the provider operations.
 *
 * Five runs against the synthetic MCP server with fifty tools: connect and
 * list, cached list, describe, invoke.
 *
 * @return 0; -1 with a pending error on failure.
 */

int CapabilitiesBench::latency_bench(void)
{
	static const char *const keys[] = { "connect+list", "cached list", "describe",
					    "invoke" };
	char *server = sp_app_program("spear-mcp-fixture-server");
	Map *rows = Map::create();
	size_t i;
	int run;

	for (i = 0; i < SP_ARRAY_LEN(keys); i++)
		rows->set(keys[i], Vec::create());

	for (run = 0; run < 5; run++) {
		ProviderConfig *config = ProviderConfig::create("fixture", "stdio");
		Vec *configs = Vec::create();
		CapabilityProvider *provider;
		Registry *registry;
		Gateway *door;
		const char *text;
		double clock;

		config->command = Strv::of(server, "--extra", "47", NULL);
		config->scope = Strv::of("generic", NULL);
		config->read = Set::of("lookup_component", NULL);
		configs->push(config);
		registry = Registry::create(configs, provider_for, NULL, NULL);
		door = Gateway::create(registry, Strv::of("fixture", NULL));

		clock = perf_counter();

		if (!door->prepare())
			return -1;

		record(static_cast<Vec*>(rows->get("connect+list")), perf_counter() - clock);

		clock = perf_counter();
		provider = registry->provider("fixture");

		if (!provider || (!provider->list() && sp_err()))
			return -1;

		record(static_cast<Vec*>(rows->get("cached list")), perf_counter() - clock);

		clock = perf_counter();

		if (door->run("spear-capability describe fixture/lookup_component",
				&text) < 0)
			return -1;

		record(static_cast<Vec*>(rows->get("describe")), perf_counter() - clock);

		clock = perf_counter();

		if (door->run(
				"spear-capability invoke fixture/lookup_component "
				"'{\"name\": \"uart\"}'",
				&text) < 0)
			return -1;

		record(static_cast<Vec*>(rows->get("invoke")), perf_counter() - clock);
		registry->close();
	}

	printf("latency (synthetic MCP server, 50 tools, 5 runs; ms median / max):\n");

	for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
		const Vec *values = static_cast<const Vec*>(rows->get(keys[i]));

		printf("  %-13s %8.2f / %8.2f\n", keys[i], 1000 * median(values),
		       1000 * maximum(values));
	}

	return 0;
}

/**
 * @brief Entry point of the capability benches.
 *
 * Arguments: tokens [--tokenize URL], discovery --model URL
 * [--model-name NAME], or latency.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 2 on a usage error, 1 when the bench fails.
 */

int CapabilitiesBench::main(int argc, char **argv)
{
	Args *parser = Args::create(SP_TEMP(struct sp_args_parser_opt, {
		.description = "Benchmarks for external capability exposure." }));
	const char *what;
	sp_val *args;
	int status;

	parser->add("what", SP_TEMP(struct sp_args_opt, {
		.choices = Args::choices("tokens", "discovery", "latency", NULL) }));
	parser->add("--tokenize", NULL);
	parser->add("--model", NULL);
	parser->add("--model-name", SP_TEMP(struct sp_args_opt, { .dflt = spv_str("qwen4") }));
	args = parser->parse_argv(argc, argv);

	if (!args)
		return Args::exit_code();

	what = Args::get_str(args, "what");

	if (sp_streq(what, "tokens"))
		status = CapabilitiesBench::tokens_bench(Args::get_str(args, "tokenize"));
	else if (sp_streq(what, "discovery"))
		status = CapabilitiesBench::discovery_bench(Args::get_str(args, "model"),
							    Args::get_str(args, "model_name"));
	else
		status = CapabilitiesBench::latency_bench();

	fflush(stdout);

	if (status < 0) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}
