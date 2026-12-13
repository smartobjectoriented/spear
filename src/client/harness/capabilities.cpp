/* SPDX-License-Identifier: Apache-2.0 */
/*
 * External capabilities: the registered providers, their declarations made
 * safe to show, and the section that tells a turn how to reach them.
 */

#include <client/harness/capabilities.h>

#include <math.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

#include <client/context/context_sources.h>

#define SUMMARY_CHARS 160
#define DESCRIPTION_CHARS 1200

SP_EXC_DEFINE(CapabilityError, RuntimeError);
SP_EXC_DEFINE(CapabilityUnavailable, CapabilityError);
SP_EXC_DEFINE(CapabilityTimeout, CapabilityError);
SP_EXC_DEFINE(CapabilityProtocolError, CapabilityError);

/**
 * @brief Gives the task classes a provider may be limited to.
 *
 * "implementation", "general" and "mixed".
 *
 * @return The shared set: do not modify it.
 */

const struct sp_set *capabilities_tasks(void)
{
	static const struct sp_set *tasks;

	if (!tasks)
		tasks = sp_set_of("implementation", "general", "mixed", NULL);

	return tasks;
}

/**
 * @brief Builds a capability with every field at its default.
 *
 * Strings start as "", the schema as an empty dict, the family as
 * CAPABILITIES_EXTERNAL. Set the fields directly; capabilities_capability()
 * is the way to build one from a provider's declaration.
 *
 * @return The capability.
 */

struct capabilities_capability *capabilities_capability_new(void)
{
	struct capabilities_capability *self = SP_NEW(struct capabilities_capability);

	self->id = "";
	self->provider = "";
	self->name = "";
	self->title = "";
	self->summary = "";
	self->description = "";
	self->action = "";
	self->schema = spv_dict();
	self->family = CAPABILITIES_EXTERNAL;
	self->provenance = "";

	return self;
}

/**
 * @brief Gives what a trace records of a capability.
 *
 * @param self  Capability.
 * @return {"id", "provider", "name", "action", "family", "provenance"}.
 */

sp_val *capabilities_capability_to_val(const struct capabilities_capability *self)
{
	return spv_dict_of("id", spv_str(self->id), "provider", spv_str(self->provider), "name",
			   spv_str(self->name), "action", spv_str(self->action), "family",
			   spv_str(self->family), "provenance", spv_str(self->provenance), NULL);
}

/**
 * @brief Builds an invocation result.
 *
 * @param text      What the provider returned; NULL reads as "".
 * @param is_error  Whether the provider reported a failure.
 * @return The result.
 */

struct invocation *invocation_new(const char *text, bool is_error)
{
	struct invocation *self = SP_NEW(struct invocation);

	self->text = sp_or(text, "");
	self->is_error = is_error;

	return self;
}

/**
 * @brief Builds a provider registration with its required fields.
 *
 * The other fields start at the defaults struct provider_config documents,
 * with empty collections. Set them directly.
 *
 * @param id         Provider id.
 * @param transport  Transport, e.g. "stdio".
 * @return The registration.
 */

struct provider_config *provider_config_new(const char *id, const char *transport)
{
	struct provider_config *self = SP_NEW(struct provider_config);

	self->id = id;
	self->transport = transport;
	self->protocol = "mcp";
	self->command = sp_strv_new();
	self->env = spv_list();
	self->scope = sp_strv_new();
	self->tasks = NULL;
	self->enabled = true;
	self->read = sp_set_new();
	self->write = CAPABILITIES_WRITE_REFUSE;
	self->timeout = 10.0;
	self->deny = sp_set_new();
	self->linked_files = "";
	self->max_result_chars = 20000;

	return self;
}

/**
 * @brief Gives the identity of the configuration.
 *
 * A change of any field but enabled and timeout changes it, which invalidates
 * what was cached for the provider.
 *
 * @param self  Registration.
 * @return 16 hexadecimal digits.
 */

char *provider_config_digest(const struct provider_config *self)
{
	struct sp_strv *tasks = self->tasks ? sp_set_sorted(self->tasks) : sp_strv_new();
	sp_val *identity = spv_list();

	spv_append(identity, spv_str(self->id));
	spv_append(identity, spv_str(self->protocol));
	spv_append(identity, spv_str(self->transport));
	spv_append(identity, spv_from_strv(self->command));
	spv_append(identity, self->env);
	spv_append(identity, spv_from_strv(self->scope));
	spv_append(identity, spv_from_strv(tasks));
	spv_append(identity, spv_from_strv(sp_set_sorted(self->read)));
	spv_append(identity, spv_str(self->write));
	spv_append(identity, spv_from_strv(sp_set_sorted(self->deny)));
	spv_append(identity, spv_str(self->linked_files));
	spv_append(identity, spv_int(self->max_result_chars));

	return sp_slice(sp_sha256_hex(sp_json_dumps_ex(identity, SP_JSON_SORT_KEYS, -1)), 0, 16);
}

/**
 * @brief Reads a provider's scope in the rule-header syntax.
 *
 * @param text  The scope as the deployment wrote it.
 * @return The scope kind, then its values or why it applies nowhere.
 */

static struct sp_strv *scope_of(const char *text)
{
	return context_sources_parse_rule(sp_fmt("---\nscope: %s\n---\nx", text))->scope;
}

/**
 * @brief Names the type of a value as an error message does.
 *
 * @param v  Any value.
 * @return The type name.
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Gives the text form of each item a value yields when walked.
 *
 * A list yields its items, a dict its keys, a string its characters.
 *
 * @param v  Value to walk.
 * @return The texts; NULL with a pending error.
 * @exception TypeError when the value cannot be walked.
 */

static struct sp_strv *iterate_texts(const sp_val *v)
{
	struct sp_strv *out;
	const char *p;
	size_t i;

	switch (spv_kind(v)) {
	case SPV_LIST:
		out = sp_strv_new();

		for (i = 0; i < spv_len(v); i++)
			sp_strv_push(out, spv_to_str(spv_at(v, (int64_t)i)));

		return out;
	case SPV_DICT:
		return spv_keys(v);
	case SPV_STR:
		out = sp_strv_new();
		p = spv_as_str(v);

		while (*p) {
			const char *start = p;

			sp_utf8_next(&p);
			sp_strv_push(out, sp_strndup(start, (size_t)(p - start)));
		}

		return out;
	default:
		return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(v)));
	}
}

/**
 * @brief Looks a key up in an entry that should be a dict.
 *
 * @param entry  The entry.
 * @param key    Key to read.
 * @return The value (NULL for a JSON null); NULL with a pending error.
 * @exception KeyError when the dict lacks the key.
 * @exception TypeError when the entry cannot be indexed by a string.
 */

static sp_val *subscript(const sp_val *entry, const char *key)
{
	switch (spv_kind(entry)) {
	case SPV_DICT:
		if (!spv_has(entry, key))
			return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(key)));

		return spv_get(entry, key);
	case SPV_STR:
		return static_cast<sp_val*>(sp_raise(&TypeError, "string indices must be integers, not 'str'"));
	case SPV_LIST:
		return static_cast<sp_val*>(sp_raise(&TypeError, "list indices must be integers or slices, not str"));
	default:
		return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not subscriptable", type_name(entry)));
	}
}

/**
 * @brief Reads a value as a float, as float() would.
 *
 * @param v    Value to read.
 * @param out  Receives the number.
 * @return 0, or -1 with a pending error.
 * @exception ValueError for a string that is not a number.
 * @exception TypeError for a value that is neither a string nor a number.
 */

static int to_float(const sp_val *v, double *out)
{
	if (spv_is_bool(v) || spv_is_number(v)) {
		*out = spv_as_float(v, 0.0);

		return 0;
	}

	if (spv_is_str(v)) {
		if (!sp_parse_float(spv_as_str(v), out))
			return SP_RAISE_INT(&ValueError, "could not convert string to float: %s",
					    sp_repr(spv_as_str(v)));

		return 0;
	}

	return SP_RAISE_INT(&TypeError, "float() argument must be a string or a real number, "
				       "not '%s'", type_name(v));
}

/**
 * @brief Reads a value as an integer, as int() would.
 *
 * @param v    Value to read.
 * @param out  Receives the number.
 * @return 0, or -1 with a pending error.
 * @exception ValueError for a string that is not an integer, or a NaN.
 * @exception OverflowError for an infinite float.
 * @exception TypeError for a value that is neither a string nor a number.
 */

static int to_int(const sp_val *v, int64_t *out)
{
	if (spv_is_float(v)) {
		double number = spv_as_float(v, 0.0);

		if (isnan(number))
			return SP_RAISE_INT(&ValueError, "cannot convert float NaN to integer");

		if (isinf(number))
			return SP_RAISE_INT(&OverflowError, "cannot convert float infinity to integer");

		*out = (int64_t)number;

		return 0;
	}

	if (spv_is_bool(v) || spv_is_int(v)) {
		*out = spv_as_int(v, 0);

		return 0;
	}

	if (spv_is_str(v)) {
		*out = sp_to_int(spv_as_str(v));

		return sp_err() ? -1 : 0;
	}

	return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like object or a "
				       "real number, not '%s'", type_name(v));
}

/**
 * @brief Gives a list of strings as its literal, ['a', 'b'].
 *
 * @param items  Strings.
 * @return The literal.
 */

static char *strv_literal(const struct sp_strv *items)
{
	struct sp_strv *quoted = sp_strv_new();
	size_t i;

	for (i = 0; i < items->len; i++)
		sp_strv_push(quoted, sp_repr(items->items[i]));

	return sp_cat("[", sp_join(", ", quoted), "]", NULL);
}

/**
 * @brief Reads one provider entry of a capabilities file.
 *
 * @param entry  The entry.
 * @param seen   Provider ids already read.
 * @return The registration; NULL with a pending error. KeyError, TypeError
 *         and ValueError mean the entry is left out; any other error ends
 *         the reading.
 */

static struct provider_config *read_entry(const sp_val *entry, const struct sp_set *seen)
{
	struct provider_config *config;
	const sp_val *value;
	struct sp_strv *command;
	struct sp_set *tasks = NULL;
	const char *provider_id;
	const char *protocol;
	const char *transport;
	const char *write;
	sp_val *env;
	struct sp_strv *texts;
	double timeout;
	int64_t max_result_chars;

	value = subscript(entry, "id");

	if (sp_err())
		return NULL;

	provider_id = spv_to_str(value);

	if (!sp_re_fullmatch_p("[a-z0-9][a-z0-9_.-]*", 0, provider_id) ||
	    sp_set_has(seen, provider_id))
		return static_cast<struct provider_config*>(sp_raise(&ValueError, "invalid or repeated id %s", sp_repr(provider_id)));

	value = spv_get(entry, "protocol");
	protocol = spv_truthy(value) ? spv_to_str(value) : "mcp";
	value = spv_get(entry, "transport");
	transport = spv_truthy(value) ? spv_to_str(value) : "stdio";

	if (!sp_streq(protocol, "mcp") || !sp_streq(transport, "stdio"))
		return static_cast<struct provider_config*>(sp_raise(&ValueError, "%s over %s is not supported", protocol, transport));

	value = subscript(entry, "command");

	if (sp_err())
		return NULL;

	command = iterate_texts(value);

	if (!command)
		return NULL;

	if (!command->len)
		return static_cast<struct provider_config*>(sp_raise(&ValueError, "no command"));

	value = spv_get(entry, "tasks");

	if (value) {
		texts = iterate_texts(value);

		if (!texts)
			return NULL;

		tasks = sp_set_new();

		for (size_t i = 0; i < texts->len; i++)
			sp_set_add(tasks, sp_lower(texts->items[i]));

		if (!sp_set_issubset(tasks, capabilities_tasks()))
			return static_cast<struct provider_config*>(sp_raise(&ValueError, "unknown task classes %s",
					strv_literal(sp_set_sorted(
						sp_set_difference(tasks, capabilities_tasks())))));
	}

	value = spv_get(entry, "write");
	write = spv_truthy(value) ? spv_to_str(value) : CAPABILITIES_WRITE_REFUSE;

	if (!sp_streq(write, CAPABILITIES_WRITE_REFUSE) &&
	    !sp_streq(write, CAPABILITIES_WRITE_CONFIRM) &&
	    !sp_streq(write, CAPABILITIES_WRITE_ALLOW))
		return static_cast<struct provider_config*>(sp_raise(&ValueError, "write policy %s is not refuse, confirm or allow",
				sp_repr(write)));

	config = provider_config_new(provider_id, transport);
	config->protocol = protocol;
	config->command = command;
	config->tasks = tasks;
	config->write = write;

	value = spv_get(entry, "env");
	env = spv_list();

	if (spv_truthy(value)) {
		struct sp_strv *names;
		const char *key;
		sp_val *item;

		if (!spv_is_dict(value))
			return static_cast<struct provider_config*>(sp_raise(&AttributeError, "'%s' object has no attribute 'items'",
					type_name(value)));

		names = sp_strv_new();

		SPV_DICT_FOREACH(value, key, item) {
			(void)item;
			sp_strv_push(names, key);
		}

		sp_strv_sort(names);

		for (size_t i = 0; i < names->len; i++)
			spv_append(env, spv_list_of(2, spv_str(names->items[i]),
						    spv_str(spv_to_str(spv_get(value,
									     names->items[i])))));
	}

	config->env = env;
	value = spv_get(entry, "scope");
	config->scope = scope_of(spv_truthy(value) ? spv_to_str(value) : "");
	config->enabled = spv_has(entry, "enabled") ? spv_truthy(spv_get(entry, "enabled")) : true;

	value = spv_get(entry, "read");

	if (spv_truthy(value)) {
		texts = iterate_texts(value);

		if (!texts)
			return NULL;

		config->read = sp_set_from_strv(texts);
	}

	value = spv_get(entry, "timeout");
	timeout = 10.0;

	if (spv_truthy(value) && to_float(value, &timeout) < 0)
		return NULL;

	config->timeout = timeout;
	value = spv_get(entry, "deny");

	if (spv_truthy(value)) {
		texts = iterate_texts(value);

		if (!texts)
			return NULL;

		config->deny = sp_set_from_strv(texts);
	}

	value = spv_get(entry, "linked_files");
	config->linked_files = sp_path_expanduser(spv_truthy(value) ? spv_to_str(value) : "");
	value = spv_get(entry, "max_result_chars");
	max_result_chars = 20000;

	if (spv_truthy(value) && to_int(value, &max_result_chars) < 0)
		return NULL;

	config->max_result_chars = max_result_chars;

	return config;
}

/**
 * @brief Gives the items a "providers" value is walked into.
 *
 * @param providers  The value; NULL or anything falsy gives none.
 * @return The entries, as values; NULL with a pending error.
 * @exception TypeError when the value cannot be walked.
 */

static sp_val *provider_entries(const sp_val *providers)
{
	struct sp_strv *texts;

	if (!spv_truthy(providers))
		return spv_list();

	if (spv_is_list(providers))
		return (sp_val *)providers;

	texts = iterate_texts(providers);

	return texts ? spv_from_strv(texts) : NULL;
}

/**
 * @brief Reads a capabilities file.
 *
 * A provider whose entry cannot be read is left out and reported; it never
 * takes the others with it. A missing file is no provider and no problem; a
 * file that cannot be read or parsed is one problem.
 *
 * @param path      The capabilities file; NULL, "" or a missing one gives nothing.
 * @param problems  Receives one line per entry that was left out; never NULL
 *                  on return.
 * @return A vector of struct provider_config *, the enabled providers in file
 *         order; NULL with a pending error.
 * @exception TypeError when the file's "providers" is neither a list nor
 *            anything else that can be walked entry by entry.
 */

struct sp_vec *capabilities_load_configs(const char *path, struct sp_strv **problems)
{
	struct sp_vec *configs = sp_vec_new();
	struct sp_set *seen = sp_set_new();
	const char *text;
	sp_val *data;
	sp_val *entries;
	size_t i;

	*problems = sp_strv_new();

	if (sp_empty(path) || !sp_fs_is_file(path))
		return configs;

	text = sp_fs_read_text(path);
	data = text ? sp_json_loads(text) : NULL;

	if (sp_err()) {
		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return NULL;

		sp_strv_push(*problems, sp_fmt("%s: %s", path, sp_err_msg()));
		sp_err_clear();

		return configs;
	}

	entries = provider_entries(spv_is_dict(data) ? spv_get(data, "providers") : NULL);

	if (!entries)
		return NULL;

	for (i = 0; i < spv_len(entries); i++) {
		const sp_val *entry = spv_at(entries, (int64_t)i);
		struct provider_config *config = read_entry(entry, seen);

		if (!config) {
			const char *id = "?";

			if (!sp_err_is(&KeyError) && !sp_err_is(&TypeError) &&
			    !sp_err_is(&ValueError))
				return NULL;

			if (spv_is_dict(entry) && spv_has(entry, "id"))
				id = spv_to_str(spv_get(entry, "id"));

			sp_strv_push(*problems, sp_fmt("provider %s: %s", id, sp_err_msg()));
			sp_err_clear();
			continue;
		}

		sp_set_add(seen, config->id);

		if (config->enabled)
			sp_vec_push(configs, config);
	}

	return configs;
}

/**
 * @brief Makes provider text safe to show.
 *
 * One bounded, inert paragraph: no control character, no markdown heading or
 * code fence that could pass for one of SPEAR's own sections, whitespace runs
 * collapsed. A text longer than the limit is cut and ends with an ellipsis.
 *
 * @param text   What the provider wrote; NULL reads as "".
 * @param limit  Largest length, in code points.
 * @return The paragraph.
 */

char *capabilities_plain(const char *text, int64_t limit)
{
	char *out = sp_re_sub_p("[\\x00-\\x08\\x0b-\\x1f\\x7f]", 0, " ", sp_or(text, ""), 0);

	out = sp_re_sub_p("(?m)^\\s*#+\\s*", 0, "", out, 0);
	out = sp_replace(out, "```", "'''");
	out = sp_join(" ", sp_split(out, NULL));

	if ((int64_t)sp_cplen(out) <= limit)
		return out;

	return sp_cat(sp_cpslice(out, 0, limit - 1), "\xe2\x80\xa6", NULL);
}

/**
 * @brief Turns a provider's declaration into a capability.
 *
 * Its action is the deployment's word, read only if the configuration says
 * so, never the server's.
 *
 * @param config       Registration of the provider.
 * @param name         Name the provider gives the operation.
 * @param description  The provider's description; NULL reads as "".
 * @param schema       The input schema the provider declares.
 * @param provenance   Where the declaration came from.
 * @return The capability; NULL with a pending error.
 * @exception CapabilityError when the schema is not an object schema, or when
 *            its properties are not a dict.
 */

struct capabilities_capability *capabilities_capability(const struct provider_config *config,
							 const char *name,
							 const char *description,
							 const sp_val *schema,
							 const char *provenance)
{
	struct capabilities_capability *item;
	const sp_val *properties;
	char *first_line;
	const char *summary;

	if (!spv_is_dict(schema) ||
	    (spv_has(schema, "type") && !spv_eq(spv_get(schema, "type"), spv_str("object"))))
		return static_cast<struct capabilities_capability*>(sp_raise(&CapabilityError, "%s/%s: the input schema is not an object schema",
				config->id, name));

	properties = spv_get(schema, "properties");

	if (spv_truthy(properties) && !spv_is_dict(properties))
		return static_cast<struct capabilities_capability*>(sp_raise(&CapabilityError, "%s/%s: the schema's properties are malformed",
				config->id, name));

	sp_partition(sp_or(description, ""), "\n", &first_line, NULL);
	summary = capabilities_plain(first_line, SUMMARY_CHARS);

	item = capabilities_capability_new();
	item->id = sp_fmt("%s/%s", config->id, name);
	item->provider = config->id;
	item->name = name;
	item->title = capabilities_plain(name, 80);
	item->summary = *summary ? summary : "(no description)";
	item->description = capabilities_plain(description, DESCRIPTION_CHARS);
	item->action = sp_set_has(config->read, name) ? CAPABILITIES_READ : CAPABILITIES_WRITE;
	item->schema = spv_copy(schema);
	item->provenance = provenance;

	return item;
}

/**
 * @brief Gives a capability's input schema as one line of JSON, keys sorted.
 *
 * @param item  Capability.
 * @return The JSON text.
 */

char *capabilities_schema_text(const struct capabilities_capability *item)
{
	return sp_json_dumps_ex(item->schema, SP_JSON_SORT_KEYS | SP_JSON_UNICODE, -1);
}

/**
 * @brief Estimates what a text costs in the context window.
 *
 * @param text  Text to measure.
 * @return A third of its code points, plus one.
 */

int64_t capabilities_estimate(const char *text)
{
	return (int64_t)sp_cplen(text) / 3 + 1;
}

/**
 * @brief Decides how a family is shown.
 *
 * @param items  Vector of struct capabilities_capability *.
 * @return CAPABILITIES_DIRECT for a family within both CAPABILITIES_DIRECT_LIMIT
 *         and CAPABILITIES_DIRECT_TOKENS, else CAPABILITIES_INDEXED.
 */

const char *capabilities_exposure(const struct sp_vec *items)
{
	int64_t tokens = 0;
	size_t i;

	for (i = 0; i < items->len; i++)
		tokens += capabilities_estimate(capabilities_described(static_cast<const struct capabilities_capability*>(items->items[i])));

	if (items->len <= CAPABILITIES_DIRECT_LIMIT && tokens <= CAPABILITIES_DIRECT_TOKENS)
		return CAPABILITIES_DIRECT;

	return CAPABILITIES_INDEXED;
}

/**
 * @brief Gives a capability's line in an index.
 *
 * @param item  Capability.
 * @return "- <id> [<action>] <summary>".
 */

char *capabilities_index_line(const struct capabilities_capability *item)
{
	return sp_fmt("- %s [%s] %s", item->id, item->action, item->summary);
}

/**
 * @brief Gives a capability in full: its description and its argument schema.
 *
 * @param item  Capability.
 * @return Two lines: the index line with the description in place of the
 *         summary when there is one, then the JSON schema of the arguments.
 */

char *capabilities_described(const struct capabilities_capability *item)
{
	return sp_fmt("- %s [%s] %s\n  arguments (JSON schema): %s", item->id, item->action,
		      sp_empty(item->description) ? item->summary : item->description,
		      capabilities_schema_text(item));
}

/**
 * @brief Orders two capabilities by id.
 *
 * @param a    First capability, as a vector slot.
 * @param b    Second capability, as a vector slot.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as strcmp().
 */

static int by_id(const void *a, const void *b, void *ctx)
{
	const struct capabilities_capability *left = static_cast<const struct capabilities_capability*>(a);
	const struct capabilities_capability *right = static_cast<const struct capabilities_capability*>(b);

	return strcmp(left->id, right->id);
}

/**
 * @brief Renders the model-visible section for a turn's eligible capabilities.
 *
 * @param items  Vector of struct capabilities_capability *, in any order.
 * @param mode   CAPABILITIES_DIRECT to show each one in full, anything else
 *               for the index.
 * @return The "## External capabilities" section, sorted by id; "" when there
 *         is no capability.
 */

char *capabilities_render(const struct sp_vec *items, const char *mode)
{
	struct sp_vec *sorted = sp_vec_copy(items);
	struct sp_strv *lines = sp_strv_new();
	char *how;
	size_t i;

	sp_vec_sort(sorted, by_id, NULL);

	if (!sorted->len)
		return sp_strdup("");

	if (sp_streq(mode, CAPABILITIES_DIRECT)) {
		for (i = 0; i < sorted->len; i++)
			sp_strv_push(lines, capabilities_described(static_cast<const struct capabilities_capability*>(sorted->items[i])));

		how = sp_fmt(CAPABILITIES_HOW, "");
	} else {
		for (i = 0; i < sorted->len; i++)
			sp_strv_push(lines, capabilities_index_line(static_cast<const struct capabilities_capability*>(sorted->items[i])));

		how = sp_fmt(CAPABILITIES_HOW,
			     "Only the index is shown; an invoke whose arguments do not fit is "
			     "answered with the arguments, which you can also read with:\n"
			     "  spear-capability describe <id>\n");
	}

	return sp_fmt("\n\n## External capabilities\n\n%s\n\n%s\n", sp_join("\n", lines), how);
}
