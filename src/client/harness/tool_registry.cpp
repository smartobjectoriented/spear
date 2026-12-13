/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider-neutral declarations and deterministic registration for tools:
 * the checks a spec must pass, the registry that holds the specs of a
 * session, and the native and coding tool sets.
 */

#include <client/harness/tool_registry.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/models/model_backend.h>

/*
 * Offered on the writes that can be refused as outside the requested scope,
 * so the one legitimate way through is visible before the refusal is met.
 */

#define SCOPE_REASON                                                                     \
	"Only when the harness refused this path as outside the requested scope: "       \
	"why the requested target cannot work unless this file changes. "                \
	"Similarity to the target is not a reason."

static const char *const category_values[] = {
	"command", "file_read", "file_write", "retrieval", "memory", "web", "other",
};

static const char *const mutability_values[] = { "read_only", "mutating", "conditional" };

/**
 * @brief Finds a value in a table of enum values.
 *
 * @param values  Table, indexed by the enum.
 * @param count   Number of entries.
 * @param value   Text to find; NULL matches nothing.
 * @return The index, or -1 when the text names no entry.
 */

static int value_index(const char *const *values, size_t count, const char *value)
{
	size_t i;

	for (i = 0; value && i < count; i++) {
		if (strcmp(values[i], value) == 0)
			return (int)i;
	}

	return -1;
}

/**
 * @brief The category's value: "command", "file_read", "file_write",
 *        "retrieval", "memory", "web" or "other".
 *
 * @param category  Category to name.
 * @return A static string.
 */

const char *tool_category_str(enum tool_category category)
{
	return category_values[category];
}

/**
 * @brief Reads a category from its value.
 *
 * @param value     Text to read; NULL matches nothing.
 * @param category  Receives the category when the text names one.
 * @return false when the text names none, and then *category is untouched.
 */

bool tool_category_parse(const char *value, enum tool_category *category)
{
	int index = value_index(category_values, SP_ARRAY_LEN(category_values), value);

	if (index < 0)
		return false;

	*category = (enum tool_category)index;

	return true;
}

/**
 * @brief The mutability's value: "read_only", "mutating" or "conditional".
 *
 * @param mutability  Mutability to name.
 * @return A static string.
 */

const char *tool_mutability_str(enum tool_mutability mutability)
{
	return mutability_values[mutability];
}

/**
 * @brief Reads a mutability from its value.
 *
 * @param value       Text to read; NULL matches nothing.
 * @param mutability  Receives the mutability when the text names one.
 * @return false when the text names none, and then *mutability is untouched.
 */

bool tool_mutability_parse(const char *value, enum tool_mutability *mutability)
{
	int index = value_index(mutability_values, SP_ARRAY_LEN(mutability_values), value);

	if (index < 0)
		return false;

	*mutability = (enum tool_mutability)index;

	return true;
}

/**
 * @brief Builds a result policy and checks its limits.
 *
 * The TOOL_RESULT_POLICY_* macros give the value each field takes by default.
 *
 * @param model_context_chars  Largest result shown whole.
 * @param store_large_results  Whether a larger result goes to the result store.
 * @param preview_chars        Size of the preview of a cut result.
 * @return The policy; NULL with a pending error when it is refused.
 * @exception ValueError when a limit is below 1, or when the preview is larger
 *            than the context limit.
 */

struct tool_result_policy *tool_result_policy_new(int64_t model_context_chars,
						  bool store_large_results,
						  int64_t preview_chars)
{
	struct tool_result_policy *self;

	if (model_context_chars < 1 || preview_chars < 1)
		return static_cast<struct tool_result_policy*>(sp_raise(&ValueError, "tool result limits must be positive"));

	if (preview_chars > model_context_chars)
		return static_cast<struct tool_result_policy*>(sp_raise(&ValueError, "preview_chars cannot exceed model_context_chars"));

	self = SP_NEW(struct tool_result_policy);
	self->model_context_chars = model_context_chars;
	self->store_large_results = store_large_results;
	self->preview_chars = preview_chars;

	return self;
}

/**
 * @brief Gives the execution modes a spec may name: "safe", "ask" and "auto".
 *
 * They are the values of enum execution_mode, spelled here so that the
 * registry does not depend on the command runtime.
 *
 * @return The shared set: do not modify it.
 */

const struct sp_set *tool_registry_valid_execution_modes(void)
{
	static const struct sp_set *modes;

	if (!modes)
		modes = sp_set_of("safe", "ask", "auto", NULL);

	return modes;
}

/**
 * @brief Writes a list of strings as a tuple literal: ('a',) or ('a', 'b').
 *
 * @param items  Strings.
 * @return The literal.
 */

static char *tuple_literal(const struct sp_strv *items)
{
	struct sp_strv *quoted = sp_strv_new();
	size_t i;

	for (i = 0; i < items->len; i++)
		sp_strv_push(quoted, sp_repr(items->items[i]));

	if (quoted->len == 1)
		return sp_fmt("(%s,)", quoted->items[0]);

	return sp_cat("(", sp_join(", ", quoted), ")", NULL);
}

/**
 * @brief Checks a schema against the subset every supported provider accepts.
 *
 * @param schema  Input schema of a tool.
 * @return 0, or -1 with a pending error.
 * @exception ValueError naming what is outside the subset.
 */

static int validate_schema(const sp_val *schema)
{
	static const char *const types[] = {
		"string", "integer", "number", "boolean", "array", "object",
	};
	const sp_val *properties;
	const sp_val *required;
	const char *name;
	sp_val *value;
	size_t i;

	if (!spv_is_dict(schema) || !spv_eq(spv_get(schema, "type"), spv_str("object")))
		return SP_RAISE_INT(&ValueError, "tool input schema must be an object schema");

	properties = spv_has(schema, "properties") ? spv_get(schema, "properties") : spv_dict();
	required = spv_has(schema, "required") ? spv_get(schema, "required") : spv_list();

	if (!spv_is_dict(properties))
		return SP_RAISE_INT(&ValueError, "tool schema properties must be a mapping");

	if (!spv_is_list(required))
		return SP_RAISE_INT(&ValueError, "tool schema required must be a string list");

	for (i = 0; i < spv_len(required); i++) {
		if (!spv_is_str(spv_at(required, (int64_t)i)))
			return SP_RAISE_INT(&ValueError, "tool schema required must be a string list");
	}

	/*
	 * A required argument the properties never declare would ask the model
	 * for something the router could not then type-check.
	 */

	for (i = 0; i < spv_len(required); i++) {
		if (!spv_has(properties, spv_as_str(spv_at(required, (int64_t)i))))
			return SP_RAISE_INT(&ValueError,
					    "required tool arguments must exist in properties");
	}

	SPV_DICT_FOREACH(properties, name, value) {
		const sp_val *type;

		if (!spv_is_dict(value))
			return SP_RAISE_INT(&ValueError, "tool properties must be named schemas");

		type = spv_get(value, "type");

		if (!spv_is_str(type) ||
		    value_index(types, SP_ARRAY_LEN(types), spv_as_str(type)) < 0)
			return SP_RAISE_INT(&ValueError, "unsupported schema type for %s", name);
	}

	return 0;
}

/**
 * @brief Checks a spec once all its fields are set.
 *
 * @param self  Spec.
 * @return 0, or -1 with a pending error.
 * @exception ValueError as tool_spec_new() documents.
 */

static int spec_check(const struct tool_spec *self)
{
	struct sp_strv *unknown = sp_strv_new();
	size_t i;

	/* The name goes into a provider's tool schema verbatim. */

	if (!sp_re_fullmatch_p("[A-Za-z0-9_]+(?:\\.[A-Za-z0-9_]+)?", 0, self->name))
		return SP_RAISE_INT(&ValueError,
				    "tool name must be a simple name or one-level dotted namespace");

	/*
	 * The description is the only thing telling the model when to reach
	 * for this tool, so an empty one is a defect, not a default.
	 */

	if (sp_empty(sp_strip(sp_or(self->description, ""))))
		return SP_RAISE_INT(&ValueError, "tool description cannot be empty");

	if (validate_schema(self->input_schema) < 0)
		return -1;

	if (!sp_set_len(self->roles))
		return SP_RAISE_INT(&ValueError, "tool roles cannot be empty");

	if (!self->toolset || !sp_re_fullmatch_p("[a-z][a-z0-9_]*", 0, self->toolset))
		return SP_RAISE_INT(&ValueError, "toolset must be a non-empty safe identifier: %s",
				    self->toolset ? sp_repr(self->toolset) : "None");

	/*
	 * An unknown mode is not a narrower permission, it is a silently
	 * different one: ("asks", "auto") denies ASK.
	 */

	for (i = 0; i < self->execution_modes->len; i++) {
		if (!sp_set_has(tool_registry_valid_execution_modes(),
				self->execution_modes->items[i]))
			sp_strv_push(unknown, self->execution_modes->items[i]);
	}

	if (unknown->len)
		return SP_RAISE_INT(&ValueError,
				    "unknown execution mode(s) %s for tool '%s': choose from %s",
				    tuple_literal(unknown), self->name,
				    tuple_literal(sp_set_sorted(tool_registry_valid_execution_modes())));

	/*
	 * An empty declaration is unrestricted at the router, which for a tool
	 * that writes would mean it runs in safe mode too.
	 */

	if (self->mutability == TOOL_MUTABILITY_MUTATING) {
		if (!self->execution_modes->len)
			return SP_RAISE_INT(&ValueError,
					    "mutating tool '%s' must declare execution_modes: an "
					    "empty declaration is unrestricted, which would let it "
					    "run in safe mode",
					    self->name);

		if (sp_strv_contains(self->execution_modes, "safe"))
			return SP_RAISE_INT(&ValueError,
					    "mutating tool '%s' cannot declare 'safe': safe mode "
					    "writes nothing",
					    self->name);
	}

	return 0;
}

/**
 * @brief Builds a tool spec and checks everything the router will rely on.
 *
 * The name must be accepted by every backend, the description must say
 * something, and the schema must stay inside the subset every provider
 * accepts: an object schema whose properties are named schemas of type
 * string, integer, number, boolean, array or object, and whose required
 * names are all declared. A mutating tool states its modes, and "safe" is
 * never one of them.
 *
 * @param name                   Tool name.
 * @param description            Model-facing description.
 * @param input_schema           Object schema of the arguments, kept by reference.
 * @param category               Category; TOOL_CATEGORY_OTHER unless stated.
 * @param mutability             Mutability; TOOL_MUTABILITY_READ_ONLY unless stated.
 * @param required_capabilities  Copied; NULL for none.
 * @param execution_modes        Copied; NULL for none, which is unrestricted.
 * @param opts                   Optional fields; NULL for the defaults.
 * @return The spec; NULL with a pending error when it is refused.
 * @exception ValueError when the name is not a simple or one-level dotted
 *            name, the description is blank, the schema is outside the
 *            accepted subset, the roles are empty, the toolset is not a
 *            lower-case identifier, a mode is unknown, or a mutating tool
 *            declares no mode or declares "safe".
 */

struct tool_spec *tool_spec_new(const char *name, const char *description, sp_val *input_schema,
				enum tool_category category, enum tool_mutability mutability,
				const struct sp_strv *required_capabilities,
				const struct sp_strv *execution_modes,
				const struct tool_spec_opts *opts)
{
	static const struct tool_spec_opts defaults = {};
	struct tool_spec *self = SP_NEW(struct tool_spec);

	if (!opts)
		opts = &defaults;

	self->name = name;
	self->description = description;
	self->input_schema = input_schema;
	self->category = category;
	self->mutability = mutability;
	self->required_capabilities = required_capabilities ? sp_strv_copy(required_capabilities)
							    : sp_strv_new();
	self->execution_modes = execution_modes ? sp_strv_copy(execution_modes) : sp_strv_new();

	if (opts->result_policy) {
		self->result_policy = SP_NEW(struct tool_result_policy);
		*self->result_policy = *opts->result_policy;
	} else {
		self->result_policy = tool_result_policy_new(TOOL_RESULT_POLICY_MODEL_CONTEXT_CHARS,
							     TOOL_RESULT_POLICY_STORE_LARGE_RESULTS,
							     TOOL_RESULT_POLICY_PREVIEW_CHARS);
	}

	self->roles = opts->roles ? sp_set_copy(opts->roles) : sp_set_of("main", NULL);
	self->model_visible = !opts->model_hidden;
	self->handler_key = opts->handler_key;
	self->toolset = opts->toolset ? opts->toolset : "default";

	if (spec_check(self) < 0)
		return NULL;

	return self;
}

/**
 * @brief One registered tool.
 */

struct registry_entry {
	struct tool_spec *spec;
	tool_registry_handler_fn handler; /**< NULL for a command without one. */
	void *handler_ctx;
};

/**
 * @brief The registry: entries keyed by name and toolset, in registration order.
 */

struct tool_registry {
	struct sp_map *entries; /**< entry_key() to struct registry_entry *. */
};

/**
 * @brief Gives the key of an entry.
 *
 * @param name     Tool name.
 * @param toolset  Registry namespace.
 * @return The key; a tool name never holds a newline.
 */

static char *entry_key(const char *name, const char *toolset)
{
	return sp_cat(name, "\n", toolset, NULL);
}

/**
 * @brief Builds an empty registry.
 *
 * @return The registry.
 */

struct tool_registry *tool_registry_new(void)
{
	struct tool_registry *self = SP_NEW(struct tool_registry);

	self->entries = sp_map_new();

	return self;
}

/**
 * @brief Registers a spec with the handler that runs it.
 *
 * A command may register without a handler: it is then dispatched through
 * the caller's execution boundary. A command with a handler runs through it,
 * like every other category.
 *
 * @param self         Registry.
 * @param spec         Declaration of the tool.
 * @param handler      Handler; NULL only for a command.
 * @param handler_ctx  Passed to @p handler.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the name is already registered in that toolset,
 *            or when a tool that is not a command has no handler.
 */

int tool_registry_register(struct tool_registry *self, struct tool_spec *spec,
			   tool_registry_handler_fn handler, void *handler_ctx)
{
	char *key = entry_key(spec->name, spec->toolset);
	struct registry_entry *entry;

	if (sp_map_has(self->entries, key)) {
		if (sp_streq(spec->toolset, "default"))
			return SP_RAISE_INT(&ValueError, "duplicate tool: %s", spec->name);

		return SP_RAISE_INT(&ValueError, "duplicate tool: %s (toolset %s)", spec->name,
				    sp_repr(spec->toolset));
	}

	/*
	 * A command may run without a handler: it is dispatched through the
	 * caller's execution boundary, which is why it alone may register
	 * with none.
	 */

	if (spec->category != TOOL_CATEGORY_COMMAND && !handler)
		return SP_RAISE_INT(&ValueError, "tool %s requires a handler", spec->name);

	entry = SP_NEW(struct registry_entry);
	entry->spec = spec;
	entry->handler = handler;
	entry->handler_ctx = handler_ctx;
	sp_map_set(self->entries, key, entry);

	return 0;
}

/**
 * @brief Finds the entry of a tool.
 *
 * @param self     Registry.
 * @param name     Tool name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return The entry; NULL with a pending error.
 * @exception KeyError when no such tool is registered in that toolset.
 */

static struct registry_entry *find_entry(const struct tool_registry *self, const char *name,
					 const char *toolset)
{
	struct registry_entry *entry = static_cast<struct registry_entry*>(sp_map_get(self->entries,
						  entry_key(name, sp_or(toolset, "default"))));

	if (!entry)
		return static_cast<struct registry_entry*>(sp_raise(&KeyError, "%s", sp_repr(sp_fmt("unknown tool: %s", name))));

	return entry;
}

/**
 * @brief Looks a spec up.
 *
 * @param self     Registry.
 * @param name     Tool name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return The spec; NULL with a pending error when there is none.
 * @exception KeyError when no such tool is registered in that toolset.
 */

struct tool_spec *tool_registry_get(const struct tool_registry *self, const char *name,
				    const char *toolset)
{
	struct registry_entry *entry = find_entry(self, name, toolset);

	return entry ? entry->spec : NULL;
}

/**
 * @brief Looks a tool's handler up.
 *
 * @param self         Registry.
 * @param name         Tool name.
 * @param toolset      Registry namespace; NULL reads as "default".
 * @param handler      Receives the handler, or NULL for a command registered
 *                     without one.
 * @param handler_ctx  Receives the pointer to pass to the handler; may be NULL
 *                     when not wanted.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when no such tool is registered in that toolset.
 */

int tool_registry_handler(const struct tool_registry *self, const char *name, const char *toolset,
			  tool_registry_handler_fn *handler, void **handler_ctx)
{
	struct registry_entry *entry = find_entry(self, name, toolset);

	if (!entry)
		return -1;

	*handler = entry->handler;

	if (handler_ctx)
		*handler_ctx = entry->handler_ctx;

	return 0;
}

/**
 * @brief Lists the registered specs matching every filter given.
 *
 * @param self  Registry.
 * @param opts  Filters; NULL keeps every spec of the "default" toolset.
 * @return A vector of struct tool_spec *, in registration order.
 */

struct sp_vec *tool_registry_list_specs(const struct tool_registry *self,
					const struct tool_registry_list_specs_opts *opts)
{
	static const struct tool_registry_list_specs_opts defaults = {};
	struct sp_vec *entries = sp_map_values(self->entries);
	struct sp_vec *specs = sp_vec_new();
	const char *toolset;
	size_t i;

	if (!opts)
		opts = &defaults;

	toolset = sp_or(opts->toolset, "default");

	for (i = 0; i < entries->len; i++) {
		const struct registry_entry *entry = static_cast<const struct registry_entry*>(entries->items[i]);
		struct tool_spec *spec = entry->spec;

		if (!sp_streq(spec->toolset, toolset))
			continue;

		if (opts->role && !sp_set_has(spec->roles, opts->role))
			continue;

		if (opts->model_visible && spec->model_visible != spv_truthy(opts->model_visible))
			continue;

		if (opts->names && !sp_set_has(opts->names, spec->name))
			continue;

		sp_vec_push(specs, spec);
	}

	return specs;
}

/**
 * @brief Gives the model-visible tools of a role, in canonical form.
 *
 * @param self     Registry.
 * @param role     Role the tools are for; NULL reads as "main".
 * @param names    Keep the tools named here; NULL keeps every name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return A vector of struct tool_definition *, in registration order, each
 *         with its own copy of the schema dict.
 */

struct sp_vec *tool_registry_definitions_for_model(const struct tool_registry *self,
						   const char *role,
						   const struct sp_set *names,
						   const char *toolset)
{
	struct tool_registry_list_specs_opts opts = { 0 };
	struct sp_vec *definitions = sp_vec_new();
	struct sp_vec *specs;
	size_t i;

	opts.role = sp_or(role, "main");
	opts.model_visible = spv_bool(true);
	opts.names = names;
	opts.toolset = toolset;
	specs = tool_registry_list_specs(self, &opts);

	for (i = 0; i < specs->len; i++) {
		const struct tool_spec *spec = static_cast<const struct tool_spec*>(specs->items[i]);

		sp_vec_push(definitions, tool_definition_new(spec->name, spec->description,
							     spv_copy(spec->input_schema)));
	}

	return definitions;
}

/**
 * @brief Gives the same tools as chat-completion function declarations.
 *
 * @param self     Registry.
 * @param role     Role the tools are for; NULL reads as "main".
 * @param names    Keep the tools named here; NULL keeps every name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return A list of {"type": "function", "function": {"name", "description",
 *         "parameters"}} dicts.
 */

sp_val *tool_registry_openai_definitions_for_model(const struct tool_registry *self,
						    const char *role,
						    const struct sp_set *names,
						    const char *toolset)
{
	struct sp_vec *definitions = tool_registry_definitions_for_model(self, role, names, toolset);
	sp_val *out = spv_list();
	size_t i;

	for (i = 0; i < definitions->len; i++) {
		const struct tool_definition *definition = static_cast<const struct tool_definition*>(definitions->items[i]);
		sp_val *function = spv_dict_of("name", spv_str(definition->name), "description",
					       spv_str(definition->description), "parameters",
					       spv_copy(definition->input_schema), NULL);

		spv_append(out, spv_dict_of("type", spv_str("function"), "function", function,
					    NULL));
	}

	return out;
}

/**
 * @brief Gives the coding loop's file and command vocabulary.
 *
 * "read_file", "search_files", "patch" and "terminal": exposed only by the
 * coding toolset, and left out of every other view.
 *
 * @return The shared list: do not modify it.
 */

const struct sp_strv *tool_registry_coding_tool_names(void)
{
	static const struct sp_strv *names;

	if (!names)
		names = sp_strv_of("read_file", "search_files", "patch", "terminal", NULL);

	return names;
}

/**
 * @brief Gives the tools that run a shell command: "bash" and "terminal".
 *
 * Whatever the model calls it, a command is a command to every check that
 * reads one.
 *
 * @return The shared set: do not modify it.
 */

const struct sp_set *tool_registry_command_tools(void)
{
	static const struct sp_set *tools;

	if (!tools)
		tools = sp_set_of("bash", "terminal", NULL);

	return tools;
}

/**
 * @brief Loads the coding tools' model-facing schemas.
 *
 * Kept as data (agent/tool_schemas.json) so that the difference from the
 * upstream schemas stays a reviewable list of edits. Entries whose name
 * starts with an underscore are annotations and are left out.
 *
 * @return A dict from tool name to {"description", "parameters"}; NULL with a
 *         pending error.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when it is not valid JSON.
 */

sp_val *tool_registry_coding_schemas(void)
{
	const char *text = sp_fs_read_text(sp_app_file("agent/tool_schemas.json"));
	sp_val *data;
	sp_val *out;
	const char *name;
	sp_val *value;

	if (!text)
		return NULL;

	data = sp_json_loads(text);

	if (sp_err())
		return NULL;

	if (!spv_is_dict(data))
		return static_cast<sp_val*>(sp_raise(&AttributeError, "'%s' object has no attribute 'items'",
				spv_is_list(data) ? "list" : "object"));

	out = spv_dict();

	SPV_DICT_FOREACH(data, name, value) {
		if (!sp_startswith(name, "_"))
			spv_set(out, name, value);
	}

	return out;
}

/**
 * @brief Reads one field of a coding schema entry.
 *
 * @param schemas  The coding schemas.
 * @param name     Tool name.
 * @param field    "description" or "parameters".
 * @return The value; NULL with a pending error.
 * @exception KeyError when the tool or the field is missing.
 */

static sp_val *schema_field(const sp_val *schemas, const char *name, const char *field)
{
	const sp_val *entry = spv_get(schemas, name);

	if (!spv_has(schemas, name))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(name)));

	if (!spv_is_dict(entry) || !spv_has(entry, field))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(field)));

	return spv_get(entry, field);
}

/**
 * @brief Declares the same spec again in another toolset with another result policy.
 *
 * @param spec           Spec to copy.
 * @param toolset        Toolset of the copy.
 * @param result_policy  Result policy of the copy.
 * @return The copy; NULL with a pending error.
 */

static struct tool_spec *respec(const struct tool_spec *spec, const char *toolset,
				const struct tool_result_policy *result_policy)
{
	struct tool_spec_opts opts = { 0 };

	opts.result_policy = result_policy;
	opts.roles = spec->roles;
	opts.model_hidden = !spec->model_visible;
	opts.handler_key = spec->handler_key;
	opts.toolset = toolset;

	return tool_spec_new(spec->name, spec->description, spec->input_schema, spec->category,
			     spec->mutability, spec->required_capabilities, spec->execution_modes,
			     &opts);
}

/**
 * @brief Declares the coding view, isolated from the same-name native contracts.
 *
 * read_file, search_files, patch and terminal come from the schema file.
 * write_file, delete_file, search_internet and fetch_url keep their native
 * validation schema and are declared again in the "coding" toolset. All of
 * them take a result policy above the caps the coding tools apply themselves.
 *
 * @return A vector of struct tool_spec *; NULL with a pending error.
 * @exception OSError when the schema file cannot be read.
 * @exception JSONDecodeError when it is not valid JSON.
 * @exception KeyError when it lacks one of the four tools.
 * @exception ValueError when one of its entries makes an invalid spec.
 */

struct sp_vec *tool_registry_coding_tool_specs(void)
{
	static const struct {
		const char *name;
		enum tool_category category;
		enum tool_mutability mutability;
		const char *capability;
		bool writes;
	} shape[] = {
		{ "read_file", TOOL_CATEGORY_FILE_READ, TOOL_MUTABILITY_READ_ONLY,
		  "workspace_read", false },
		{ "search_files", TOOL_CATEGORY_FILE_READ, TOOL_MUTABILITY_READ_ONLY,
		  "workspace_read", false },
		{ "patch", TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING, "workspace_write",
		  true },
		{ "terminal", TOOL_CATEGORY_COMMAND, TOOL_MUTABILITY_CONDITIONAL,
		  "dynamic_command_policy", false },
	};
	static const char *const shared[] = {
		"write_file", "delete_file", "search_internet", "fetch_url",
	};
	sp_val *schemas = tool_registry_coding_schemas();
	struct sp_set *reading = sp_set_of("main", "explorer", "reviewer", "planning", NULL);
	struct tool_result_policy *coding_result_policy;
	struct sp_vec *specs = sp_vec_new();
	struct sp_vec *native;
	struct sp_map *by_name;
	size_t i;

	if (!schemas)
		return NULL;

	/*
	 * The coding tools cap their own output; the router's model projection
	 * stays above those caps so that it preserves what the core would show.
	 */

	coding_result_policy = tool_result_policy_new(120000, false, 120000);

	for (i = 0; i < SP_ARRAY_LEN(shape); i++) {
		struct tool_spec_opts opts = { 0 };
		const sp_val *description = schema_field(schemas, shape[i].name, "description");
		sp_val *parameters;
		struct tool_spec *spec;

		if (!description && sp_err())
			return NULL;

		parameters = schema_field(schemas, shape[i].name, "parameters");

		if (!parameters && sp_err())
			return NULL;

		opts.roles = shape[i].writes ? sp_set_of("main", NULL) : reading;
		opts.handler_key = shape[i].name;
		opts.result_policy = coding_result_policy;
		opts.toolset = "coding";
		spec = tool_spec_new(shape[i].name, spv_to_str(description), parameters,
				     shape[i].category, shape[i].mutability,
				     sp_strv_of(shape[i].capability, NULL),
				     shape[i].writes ? sp_strv_of("ask", "auto", NULL)
						     : sp_strv_of("safe", "ask", "auto", NULL),
				     &opts);

		if (!spec)
			return NULL;

		sp_vec_push(specs, spec);
	}

	native = tool_registry_native_tool_specs();

	if (!native)
		return NULL;

	by_name = sp_map_new();

	for (i = 0; i < native->len; i++) {
		struct tool_spec *spec = static_cast<struct tool_spec*>(native->items[i]);

		sp_map_set(by_name, spec->name, spec);
	}

	/*
	 * The native validation schema stays in the policy registry; the
	 * exposure layer projects the model schema separately.
	 */

	for (i = 0; i < SP_ARRAY_LEN(shared); i++) {
		struct tool_spec *spec = respec(static_cast<const struct tool_spec*>(sp_map_get(by_name, shared[i])), "coding",
						coding_result_policy);

		if (!spec)
			return NULL;

		sp_vec_push(specs, spec);
	}

	return specs;
}

/**
 * @brief Builds an object schema from its properties and required names.
 *
 * @param properties  Dict of named schemas.
 * @param required    List of required names.
 * @return {"type": "object", "properties": ..., "required": ...}.
 */

static sp_val *required_object(sp_val *properties, sp_val *required)
{
	return spv_dict_of("type", spv_str("object"), "properties", properties, "required",
			   required, NULL);
}

/**
 * @brief Builds a spec and appends it.
 *
 * @param specs                  Vector the spec is appended to.
 * @param name                   Tool name.
 * @param description            Model-facing description.
 * @param input_schema           Object schema of the arguments.
 * @param category               Category.
 * @param mutability             Mutability.
 * @param required_capabilities  Capabilities; NULL for none.
 * @param execution_modes        Modes; NULL for none.
 * @param opts                   Optional fields.
 * @return true, or false with a pending error.
 */

static bool add_spec(struct sp_vec *specs, const char *name, const char *description,
		     sp_val *input_schema, enum tool_category category,
		     enum tool_mutability mutability, const struct sp_strv *required_capabilities,
		     const struct sp_strv *execution_modes, const struct tool_spec_opts *opts)
{
	struct tool_spec *spec = tool_spec_new(name, description, input_schema, category,
					       mutability, required_capabilities, execution_modes,
					       opts);

	if (!spec)
		return false;

	sp_vec_push(specs, spec);

	return true;
}

/**
 * @brief Declares the production tool set, independently of provider syntax.
 *
 * In order: bash, edit_file, write_file, append_file, delete_file, remember,
 * plan_change, search_corpus, search_internet, fetch_url, gitlab_mr_status
 * and gitlab_mr_merge.
 *
 * @return A new vector of struct tool_spec *; NULL with a pending error.
 */

struct sp_vec *tool_registry_native_tool_specs(void)
{
	struct sp_set *reading = sp_set_of("main", "explorer", "reviewer", "planning", NULL);
	struct sp_vec *specs = sp_vec_new();
	struct tool_spec_opts opts;
	sp_val *properties;
	sp_val *required;

	/* bash */

	properties = spv_dict();
	spv_set(properties, "command",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("shell command"), NULL));
	required = spv_from_strv(sp_strv_of("command", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.roles = reading;
	opts.handler_key = "bash";

	if (!add_spec(specs, "bash",
		      "Run a shell command from the project root. Read-only commands (cat, ls, "
		      "grep, find, ...) run immediately; anything else asks the user first. "
		      "One line only \xe2\x80\x94 no heredocs. To run tests: make/cmake/ctest, "
		      "pytest, or `python3 -m unittest discover -s tests` for a Python tests/ "
		      "package. Send that command ALONE \xe2\x80\x94 no `||` or `&&` fallback "
		      "chain, no second command appended. If it fails, read the failure and "
		      "fix the code; do not reach for another way to run it. Python scripts, "
		      "`python3 -c` and shell scripts run inside the sandbox like make; /tmp "
		      "is this session's own, shared with the file tools.",
		      required_object(properties, required),
		      TOOL_CATEGORY_COMMAND, TOOL_MUTABILITY_CONDITIONAL,
		      sp_strv_of("dynamic_command_policy", NULL),
		      sp_strv_of("safe", "ask", "auto", NULL), &opts))
		return NULL;

	/* edit_file */

	properties = spv_dict();
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "old_text",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "new_text",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "scope_reason",
		spv_dict_of("type", spv_str("string"), "description", spv_str(SCOPE_REASON), NULL));
	required = spv_from_strv(sp_strv_of("path", "old_text", "new_text", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "edit_file";

	if (!add_spec(specs, "edit_file",
		      "Replace text in an existing file. old_text must match the file content "
		      "EXACTLY (read the region first) and be unique. For a full rewrite use "
		      "write_file instead.",
		      required_object(properties, required),
		      TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING,
		      sp_strv_of("workspace_write", NULL),
		      sp_strv_of("ask", "auto", NULL), &opts))
		return NULL;

	/* write_file */

	properties = spv_dict();
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "content",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "scope_reason",
		spv_dict_of("type", spv_str("string"), "description", spv_str(SCOPE_REASON), NULL));
	required = spv_from_strv(sp_strv_of("path", "content", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "write_file";

	if (!add_spec(specs, "write_file",
		      "Create or fully overwrite a file. For a comprehensive improvement, pass "
		      "the COMPLETE new file as content.",
		      required_object(properties, required),
		      TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING,
		      sp_strv_of("workspace_write", NULL),
		      sp_strv_of("ask", "auto", NULL), &opts))
		return NULL;

	/* append_file */

	properties = spv_dict();
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "content",
		spv_dict_of("type", spv_str("string"), NULL));
	required = spv_from_strv(sp_strv_of("path", "content", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "append_file";

	if (!add_spec(specs, "append_file",
		      "Append content at the END of an existing file.",
		      required_object(properties, required),
		      TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING,
		      sp_strv_of("workspace_write", NULL),
		      sp_strv_of("ask", "auto", NULL), &opts))
		return NULL;

	/* delete_file */

	properties = spv_dict();
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "reason",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("why this file should no longer exist"), NULL));
	required = spv_from_strv(sp_strv_of("path", "reason", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "delete_file";

	if (!add_spec(specs, "delete_file",
		      "Delete a file that should no longer exist \xe2\x80\x94 a document you "
		      "have just made redundant, a stray artefact. It is checkpointed, so "
		      "/undo restores it. Emptying a file is NOT deleting it: an empty "
		      "document still exists and is still reported by tools that walk the "
		      "tree. Say why in `reason`.",
		      required_object(properties, required),
		      TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING,
		      sp_strv_of("workspace_write", NULL),
		      sp_strv_of("ask", "auto", NULL), &opts))
		return NULL;

	/* remember */

	properties = spv_dict();
	spv_set(properties, "note",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("one concise sentence"), NULL));
	required = spv_from_strv(sp_strv_of("note", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "remember";

	if (!add_spec(specs, "remember",
		      "Persist a short durable fact into your long-term memory (re-injected "
		      "into every future session). Use for project facts, conventions, paths "
		      "and gotchas worth keeping \xe2\x80\x94 not for transient details.",
		      required_object(properties, required),
		      TOOL_CATEGORY_MEMORY, TOOL_MUTABILITY_MUTATING,
		      sp_strv_of("persistent_memory_write", NULL),
		      sp_strv_of("ask", "auto", NULL), &opts))
		return NULL;

	/* plan_change */

	properties = spv_dict();
	spv_set(properties, "requirement",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("what the authoritative source demands"), NULL));
	spv_set(properties, "requirement_evidence",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("the provision, as you read it: e.g. \"Rule 5.2.1-3\" or a retrieval "
				"handle"), NULL));
	spv_set(properties, "current_behaviour",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("what the code does today"), NULL));
	spv_set(properties, "implementation_evidence",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("the file you read it in, e.g. src/a/b.c"), NULL));
	spv_set(properties, "gap",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("how the two differ"), NULL));
	spv_set(properties, "correction",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("the change you intend, naming the function or symbol it lands in"), NULL));
	spv_set(properties, "validation",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("HOW THIS WILL BE PROVED, designed before the code is written. Two "
				"things, both needed: the scenario \xe2\x80\x94 what input, condition or "
				"path makes the behaviour happen \xe2\x80\x94 and the result that shows "
				"it worked. Where the requirement is conditional, cover the branch that "
				"would otherwise pass by accident. \"Run the tests\", \"run ctest\" and "
				"\"extend the suite\" are refused: a suite that already passes without "
				"entering your new branch proves nothing about it. Name the file if you "
				"know where the tests live. If no automated test can reach it, say so, "
				"say why, and say what you will do instead."), NULL));
	spv_set(properties, "disposition",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("what is to become of this requirement: change_planned (the default), "
				"satisfied_already, explicitly_out_of_scope, or undetermined. Every "
				"requirement carried in from the previous turn needs one before you "
				"modify the files THAT CHANGE touches -- not before you may work at all: "
				"requirements about other code stay open and are asked for at the end. "
				"Plan the one change you are about to make, make it, prove it, then take "
				"the next. `undetermined` is for a requirement you genuinely could not "
				"resolve \xe2\x80\x94 you could not tell what the rule demands, or what "
				"the code does. It is NOT for a change you intend but have not made yet: "
				"that is change_planned, and an entry that names the function to change "
				"is recorded as one whatever it is labelled."), NULL));
	spv_set(properties, "supersedes",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("the `requirement` of an entry this call replaces"), NULL));
	spv_set(properties, "reason",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("why that entry no longer holds"), NULL));
	spv_set(properties, "new_evidence",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("what you found that invalidated it"), NULL));
	required = spv_from_strv(sp_strv_of("requirement", "requirement_evidence",
					    "current_behaviour", "implementation_evidence", "gap",
					    "correction", "validation", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "plan_change";

	if (!add_spec(specs, "plan_change",
		      "Record ONE evidence-backed change that a standard, specification or API "
		      "contract requires. REQUIRED before edit_file/write_file on such a task: "
		      "until one is accepted, the tools that modify files are refused. Call it "
		      "again for each further requirement \xe2\x80\x94 one call per "
		      "requirement, never a list. Two fields are checked against what this "
		      "turn actually read: `requirement_evidence` must cite a provision you "
		      "retrieved, and `implementation_evidence` must name a file you opened. "
		      "When the previous turn established a set of requirements, EVERY one of "
		      "them needs its own call before any file may be modified \xe2\x80\x94 "
		      "use `disposition` to say which ones need no change and which you could "
		      "not determine. Set `supersedes` to the `requirement` of an earlier "
		      "entry when what you find later makes it wrong. Calling it twice for the "
		      "SAME provision revises that entry rather than adding another: cite the "
		      "provision, not your sentence about it. Where the provision conditions "
		      "its obligation \xe2\x80\x94 on a stage, an event or a case \xe2\x80\x94 "
		      "`correction` must name the point in the code that reaches it, and where "
		      "the change calls something existing from a new place, "
		      "`implementation_evidence` must name both ends.",
		      required_object(properties, required),
		      TOOL_CATEGORY_OTHER, TOOL_MUTABILITY_READ_ONLY,
		      NULL,
		      NULL, &opts))
		return NULL;

	/* search_corpus */

	properties = spv_dict();
	spv_set(properties, "query",
		spv_dict_of("type", spv_str("string"), NULL));
	required = spv_from_strv(sp_strv_of("query", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.roles = reading;
	opts.handler_key = "search_corpus";

	if (!add_spec(specs, "search_corpus",
		      "Search THIS project's indexed corpora (its sources, the libc headers, "
		      "the POSIX man pages) for code or an API you were not given. Use it "
		      "before writing a helper by hand or pulling in a third-party library: "
		      "the C library often already provides the function. Query in ENGLISH "
		      "keywords describing what the code DOES, e.g. 'match filename against "
		      "shell wildcard pattern' \xe2\x80\x94 not in the user's language, and "
		      "not a bare symbol name.",
		      required_object(properties, required),
		      TOOL_CATEGORY_RETRIEVAL, TOOL_MUTABILITY_READ_ONLY,
		      NULL,
		      NULL, &opts))
		return NULL;

	/* search_internet */

	properties = spv_dict();
	spv_set(properties, "query",
		spv_dict_of("type", spv_str("string"), NULL));
	required = spv_from_strv(sp_strv_of("query", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "search_internet";

	if (!add_spec(specs, "search_internet",
		      "Search the internet (DuckDuckGo). Use ONLY when the Retrieved Context "
		      "and search_corpus lack the answer. Query = English topic keywords, "
		      "never project recipe or version names.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      sp_strv_of("network", NULL),
		      NULL, &opts))
		return NULL;

	/* fetch_url */

	properties = spv_dict();
	spv_set(properties, "url",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "pages",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("PDF page range to read, e.g. \"61-121\"."), NULL));
	spv_set(properties, "save_as",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("Workspace path to write the file to. Downloads instead of reading."), NULL));
	required = spv_from_strv(sp_strv_of("url", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "fetch_url";

	if (!add_spec(specs, "fetch_url",
		      "Read ONE web page or document (HTML, PDF, text), or SAVE it to disk. "
		      "Without save_as it returns text: a long PDF comes back in slices, and "
		      "the result names the `pages` range that continues it \xe2\x80\x94 never "
		      "re-fetch the same url hoping for more. With save_as=<path> it writes "
		      "the file itself, which is what a document meant for ingestion needs. "
		      "http/https only, public addresses only.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      sp_strv_of("network", NULL),
		      NULL, &opts))
		return NULL;

	/* gitlab_mr_status */

	properties = spv_dict();
	spv_set(properties, "iid",
		spv_dict_of("type", spv_str("integer"), "description",
			spv_str("the merge request iid, e.g. 27"), NULL));
	required = spv_from_strv(sp_strv_of("iid", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "gitlab_mr_status";

	if (!add_spec(specs, "gitlab_mr_status",
		      "Read the current state of ONE merge request of the project this session "
		      "is configured for: state, source/target branch, head SHA, "
		      "detailed_merge_status, the head pipeline's status and SHA, the merge "
		      "request's web URL and, when it was merged, its merge commit. `iid` is "
		      "the merge request's number. Read-only; no other project or endpoint is "
		      "reachable.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      NULL,
		      NULL, &opts))
		return NULL;

	/* gitlab_mr_merge */

	properties = spv_dict();
	spv_set(properties, "iid",
		spv_dict_of("type", spv_str("integer"), "description",
			spv_str("the merge request iid, e.g. 27"), NULL));
	spv_set(properties, "expected_sha",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("the full 40-hex head SHA the just-verified status read reported"), NULL));
	required = spv_from_strv(sp_strv_of("iid", "expected_sha", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "gitlab_mr_merge";

	if (!add_spec(specs, "gitlab_mr_merge",
		      "Merge ONE merge request of the configured project after re-reading it. "
		      "`expected_sha` is the full 40-hex head SHA just verified with "
		      "gitlab_mr_status -- the merge is refused if the head moved. The harness "
		      "requires the merge request to be open, non-draft, from a "
		      "feature/fix/feat branch into main, in the configured project, with a "
		      "SUCCESSFUL pipeline for that exact SHA and a mergeable status; "
		      "approvals, CI and branch protection are never bypassed. The result "
		      "reports the merge request's actual state after the API call: "
		      "accepted-but-pending is not a merge.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_MUTATING,
		      sp_strv_of("gitlab:merge", NULL),
		      sp_strv_of("ask", "auto", NULL), &opts))
		return NULL;

	return specs;
}
