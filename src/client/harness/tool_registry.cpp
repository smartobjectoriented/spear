/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

ToolResultPolicy *ToolResultPolicy::create(int64_t model_context_chars,
						    bool store_large_results, int64_t preview_chars)
{
	ToolResultPolicy *self;

	if (model_context_chars < 1 || preview_chars < 1)
		return static_cast<ToolResultPolicy*>(sp_raise(&ValueError, "tool result limits must be positive"));

	if (preview_chars > model_context_chars)
		return static_cast<ToolResultPolicy*>(sp_raise(&ValueError, "preview_chars cannot exceed model_context_chars"));

	self = SP_NEW(ToolResultPolicy);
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

const Set *ToolRegistry::valid_execution_modes()
{
	static const Set *modes;

	if (!modes)
		modes = Set::of("safe", "ask", "auto", NULL);

	return modes;
}

/**
 * @brief Writes a list of strings as a tuple literal: ('a',) or ('a', 'b').
 *
 * @param items  Strings.
 * @return The literal.
 */

static char *tuple_literal(const Strv *items)
{
	Strv *quoted = Strv::create();
	size_t i;

	for (i = 0; i < items->len; i++)
		quoted->push(sp_repr(items->items[i]));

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
 * @exception ValueError as ToolSpec::create() documents.
 */

static int spec_check(const ToolSpec *self)
{
	Strv *unknown = Strv::create();
	size_t i;

	/* The name goes into a provider's tool schema verbatim. */

	if (!Re::fullmatch_p("[A-Za-z0-9_]+(?:\\.[A-Za-z0-9_]+)?", 0, self->name))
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

	if (!Set::len(self->roles))
		return SP_RAISE_INT(&ValueError, "tool roles cannot be empty");

	if (!self->toolset || !Re::fullmatch_p("[a-z][a-z0-9_]*", 0, self->toolset))
		return SP_RAISE_INT(&ValueError, "toolset must be a non-empty safe identifier: %s",
				    self->toolset ? sp_repr(self->toolset) : "None");

	/*
	 * An unknown mode is not a narrower permission, it is a silently
	 * different one: ("asks", "auto") denies ASK.
	 */

	for (i = 0; i < self->execution_modes->len; i++) {
		if (!Set::has(ToolRegistry::valid_execution_modes(),
				self->execution_modes->items[i]))
			unknown->push(self->execution_modes->items[i]);
	}

	if (unknown->len)
		return SP_RAISE_INT(&ValueError,
				    "unknown execution mode(s) %s for tool '%s': choose from %s",
				    tuple_literal(unknown), self->name,
				    tuple_literal((ToolRegistry::valid_execution_modes())->sorted()));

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

		if (self->execution_modes->contains("safe"))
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

ToolSpec *ToolSpec::create(const char *name, const char *description, sp_val *input_schema,
				   enum tool_category category, enum tool_mutability mutability,
				   const Strv *required_capabilities,
				   const Strv *execution_modes,
				   const struct tool_spec_opts *opts)
{
	static const struct tool_spec_opts defaults = {};
	ToolSpec *self = SP_NEW(ToolSpec);

	if (!opts)
		opts = &defaults;

	self->name = name;
	self->description = description;
	self->input_schema = input_schema;
	self->category = category;
	self->mutability = mutability;
	self->required_capabilities = required_capabilities ? required_capabilities->copy()
							    : Strv::create();
	self->execution_modes = execution_modes ? execution_modes->copy() : Strv::create();

	if (opts->result_policy) {
		self->result_policy = SP_NEW(ToolResultPolicy);
		*self->result_policy = *opts->result_policy;
	} else {
		self->result_policy = ToolResultPolicy::create(TOOL_RESULT_POLICY_MODEL_CONTEXT_CHARS,
							     TOOL_RESULT_POLICY_STORE_LARGE_RESULTS,
							     TOOL_RESULT_POLICY_PREVIEW_CHARS);
	}

	self->roles = opts->roles ? opts->roles->copy() : Set::of("main", NULL);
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
	ToolSpec *spec;
	tool_registry_handler_fn handler; /**< NULL for a command without one. */
	void *handler_ctx;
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

ToolRegistry *ToolRegistry::create()
{
	ToolRegistry *self = SP_NEW(ToolRegistry);

	self->entries = Map::create();

	return self;
}

/**
 * @brief Registers a spec with the handler that runs it.
 *
 * A command may register without a handler: it is then dispatched through
 * the caller's execution boundary. A command with a handler runs through it,
 * like every other category.
 *
 * @param spec         Declaration of the tool.
 * @param handler      Handler; NULL only for a command.
 * @param handler_ctx  Passed to @p handler.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the name is already registered in that toolset,
 *            or when a tool that is not a command has no handler.
 */

int ToolRegistry::register_(ToolSpec *spec, tool_registry_handler_fn handler,
			    void *handler_ctx)
{
	char *key = entry_key(spec->name, spec->toolset);
	struct registry_entry *entry;

	if (this->entries->has(key)) {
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
	this->entries->set(key, entry);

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

static struct registry_entry *find_entry(const ToolRegistry *self, const char *name,
					 const char *toolset)
{
	struct registry_entry *entry = static_cast<struct registry_entry*>(self->entries->get(
						  entry_key(name, sp_or(toolset, "default"))));

	if (!entry)
		return static_cast<struct registry_entry*>(sp_raise(&KeyError, "%s", sp_repr(sp_fmt("unknown tool: %s", name))));

	return entry;
}

/**
 * @brief Looks a spec up.
 *
 * @param name     Tool name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return The spec; NULL with a pending error when there is none.
 * @exception KeyError when no such tool is registered in that toolset.
 */

ToolSpec *ToolRegistry::get(const char *name, const char *toolset) const
{
	struct registry_entry *entry = find_entry(this, name, toolset);

	return entry ? entry->spec : NULL;
}

/**
 * @brief Looks a tool's handler up.
 *
 * @param name         Tool name.
 * @param toolset      Registry namespace; NULL reads as "default".
 * @param handler      Receives the handler, or NULL for a command registered
 *                     without one.
 * @param handler_ctx  Receives the pointer to pass to the handler; may be NULL
 *                     when not wanted.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when no such tool is registered in that toolset.
 */

int ToolRegistry::handler(const char *name, const char *toolset, tool_registry_handler_fn *handler,
			  void **handler_ctx) const
{
	struct registry_entry *entry = find_entry(this, name, toolset);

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
 * @param opts  Filters; NULL keeps every spec of the "default" toolset.
 * @return A vector of ToolSpec *, in registration order.
 */

Vec *ToolRegistry::list_specs(const struct tool_registry_list_specs_opts *opts) const
{
	static const struct tool_registry_list_specs_opts defaults = {};
	Vec *entries = Map::values(this->entries);
	Vec *specs = Vec::create();
	const char *toolset;
	size_t i;

	if (!opts)
		opts = &defaults;

	toolset = sp_or(opts->toolset, "default");

	for (i = 0; i < entries->len; i++) {
		const struct registry_entry *entry = static_cast<const struct registry_entry*>(entries->items[i]);
		ToolSpec *spec = entry->spec;

		if (!sp_streq(spec->toolset, toolset))
			continue;

		if (opts->role && !Set::has(spec->roles, opts->role))
			continue;

		if (opts->model_visible && spec->model_visible != spv_truthy(opts->model_visible))
			continue;

		if (opts->names && !Set::has(opts->names, spec->name))
			continue;

		specs->push(spec);
	}

	return specs;
}

/**
 * @brief Gives the model-visible tools of a role, in canonical form.
 *
 * @param role     Role the tools are for; NULL reads as "main".
 * @param names    Keep the tools named here; NULL keeps every name.
 * @param toolset  Registry namespace; NULL reads as "default".
 * @return A vector of ToolDefinition *, in registration order, each
 *         with its own copy of the schema dict.
 */

Vec *ToolRegistry::definitions_for_model(const char *role, const Set *names,
						   const char *toolset) const
{
	struct tool_registry_list_specs_opts opts = { 0 };
	Vec *definitions = Vec::create();
	Vec *specs;
	size_t i;

	opts.role = sp_or(role, "main");
	opts.model_visible = spv_bool(true);
	opts.names = names;
	opts.toolset = toolset;
	specs = this->list_specs(&opts);

	for (i = 0; i < specs->len; i++) {
		const ToolSpec *spec = static_cast<const ToolSpec*>(specs->items[i]);

		definitions->push(ToolDefinition::create(spec->name, spec->description,
							     spv_copy(spec->input_schema)));
	}

	return definitions;
}

/**
 * @brief Gives the coding loop's file and command vocabulary.
 *
 * "read_file", "search_files", "patch" and "terminal": exposed only by the
 * coding toolset, and left out of every other view.
 *
 * @return The shared list: do not modify it.
 */

const Strv *ToolRegistry::coding_tool_names()
{
	static const Strv *names;

	if (!names)
		names = Strv::of("read_file", "search_files", "patch", "terminal", NULL);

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

const Set *ToolRegistry::command_tools()
{
	static const Set *tools;

	if (!tools)
		tools = Set::of("bash", "terminal", NULL);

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

sp_val *ToolRegistry::coding_schemas()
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

static ToolSpec *respec(const ToolSpec *spec, const char *toolset,
				const ToolResultPolicy *result_policy)
{
	struct tool_spec_opts opts = { 0 };

	opts.result_policy = result_policy;
	opts.roles = spec->roles;
	opts.model_hidden = !spec->model_visible;
	opts.handler_key = spec->handler_key;
	opts.toolset = toolset;

	return ToolSpec::create(spec->name, spec->description, spec->input_schema, spec->category,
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
 * @return A vector of ToolSpec *; NULL with a pending error.
 * @exception OSError when the schema file cannot be read.
 * @exception JSONDecodeError when it is not valid JSON.
 * @exception KeyError when it lacks one of the four tools.
 * @exception ValueError when one of its entries makes an invalid spec.
 */

Vec *ToolRegistry::coding_tool_specs()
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
		"browser_list", "browser_call", "editor",
	};
	sp_val *schemas = ToolRegistry::coding_schemas();
	Set *reading = Set::of("main", "explorer", "reviewer", "planning", NULL);
	ToolResultPolicy *coding_result_policy;
	Vec *specs = Vec::create();
	Vec *native;
	Map *by_name;
	size_t i;

	if (!schemas)
		return NULL;

	/*
	 * The coding tools cap their own output; the router's model projection
	 * stays above those caps so that it preserves what the core would show.
	 */

	coding_result_policy = ToolResultPolicy::create(120000, false, 120000);

	for (i = 0; i < SP_ARRAY_LEN(shape); i++) {
		struct tool_spec_opts opts = { 0 };
		const sp_val *description = schema_field(schemas, shape[i].name, "description");
		sp_val *parameters;
		ToolSpec *spec;

		if (!description && sp_err())
			return NULL;

		parameters = schema_field(schemas, shape[i].name, "parameters");

		if (!parameters && sp_err())
			return NULL;

		opts.roles = shape[i].writes ? Set::of("main", NULL) : reading;
		opts.handler_key = shape[i].name;
		opts.result_policy = coding_result_policy;
		opts.toolset = "coding";
		spec = ToolSpec::create(shape[i].name, spv_to_str(description), parameters,
				     shape[i].category, shape[i].mutability,
				     Strv::of(shape[i].capability, NULL),
				     shape[i].writes ? Strv::of("ask", "auto", NULL)
						     : Strv::of("safe", "ask", "auto", NULL),
				     &opts);

		if (!spec)
			return NULL;

		specs->push(spec);
	}

	native = ToolRegistry::native_tool_specs();

	if (!native)
		return NULL;

	by_name = Map::create();

	for (i = 0; i < native->len; i++) {
		ToolSpec *spec = static_cast<ToolSpec*>(native->items[i]);

		by_name->set(spec->name, spec);
	}

	/*
	 * The native validation schema stays in the policy registry; the
	 * exposure layer projects the model schema separately.
	 */

	for (i = 0; i < SP_ARRAY_LEN(shared); i++) {
		ToolSpec *spec = respec(static_cast<const ToolSpec*>(by_name->get(shared[i])), "coding",
						coding_result_policy);

		if (!spec)
			return NULL;

		specs->push(spec);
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

static bool add_spec(Vec *specs, const char *name, const char *description,
		     sp_val *input_schema, enum tool_category category,
		     enum tool_mutability mutability, const Strv *required_capabilities,
		     const Strv *execution_modes, const struct tool_spec_opts *opts)
{
	ToolSpec *spec = ToolSpec::create(name, description, input_schema, category,
					       mutability, required_capabilities, execution_modes,
					       opts);

	if (!spec)
		return false;

	specs->push(spec);

	return true;
}

/* What an action of the editor tool may be given; the extension checks which. */

static const struct {
	const char *name;
	const char *type;
	const char *what;
} editor_arguments[] = {
	{ "path", "string", "file, of the project or of the user's machine" },
	{ "line", "integer", "line, from 1" },
	{ "end_line", "integer", "open: last line to select" },
	{ "symbol", "string",
	  "definition, references, implementations, hover, rename: the name on that line" },
	{ "query", "string", "symbols, commands: what to search for" },
	{ "other", "string", "diff: second file; without it, the last commit" },
	{ "name", "string", "rename: the new name; task, debug: the configuration" },
	{ "command", "string", "command: its id; run: the shell command line" },
	{ "args", "array", "command: its arguments" },
	{ "text", "string", "terminal: the command line" },
	{ "timeout", "integer", "run: seconds, 120 by default" },
	{ "key", "string", "setting: its full name" },
	{ "value", "string", "setting: the new value as JSON; without it, it is read" },
};

/**
 * @brief Declares the production tool set, independently of provider syntax.
 *
 * In order: bash, edit_file, write_file, append_file, delete_file, remember,
 * plan_change, search_corpus, search_internet, fetch_url, gitlab_mr_status,
 * gitlab_mr_merge, gitlab_api, gitlab_graphql, gitlab_pipeline_status,
 * gitlab_job_log, gitlab_pages_status, github_mr_status, github_mr_merge,
 * browser_list, browser_call and editor.
 *
 * @return A new vector of ToolSpec *; NULL with a pending error.
 */

Vec *ToolRegistry::native_tool_specs()
{
	Set *reading = Set::of("main", "explorer", "reviewer", "planning", NULL);
	Vec *specs = Vec::create();
	struct tool_spec_opts opts;
	sp_val *properties;
	sp_val *required;

	/* bash */

	properties = spv_dict();
	spv_set(properties, "command",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("shell command"), NULL));
	required = spv_from_strv(Strv::of("command", NULL));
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
		      "`python3 -c` and shell scripts run like make; /tmp is shared "
		      "with the file tools.",
		      required_object(properties, required),
		      TOOL_CATEGORY_COMMAND, TOOL_MUTABILITY_CONDITIONAL,
		      Strv::of("dynamic_command_policy", NULL),
		      Strv::of("safe", "ask", "auto", NULL), &opts))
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
	required = spv_from_strv(Strv::of("path", "old_text", "new_text", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "edit_file";

	if (!add_spec(specs, "edit_file",
		      "Replace text in an existing file. old_text must match the file content "
		      "EXACTLY (read the region first) and be unique. For a full rewrite use "
		      "write_file instead.",
		      required_object(properties, required),
		      TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING,
		      Strv::of("workspace_write", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* write_file */

	properties = spv_dict();
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "content",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "scope_reason",
		spv_dict_of("type", spv_str("string"), "description", spv_str(SCOPE_REASON), NULL));
	required = spv_from_strv(Strv::of("path", "content", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "write_file";

	if (!add_spec(specs, "write_file",
		      "Create or fully overwrite a file. For a comprehensive improvement, pass "
		      "the COMPLETE new file as content.",
		      required_object(properties, required),
		      TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING,
		      Strv::of("workspace_write", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* append_file */

	properties = spv_dict();
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "content",
		spv_dict_of("type", spv_str("string"), NULL));
	required = spv_from_strv(Strv::of("path", "content", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "append_file";

	if (!add_spec(specs, "append_file",
		      "Append content at the END of an existing file.",
		      required_object(properties, required),
		      TOOL_CATEGORY_FILE_WRITE, TOOL_MUTABILITY_MUTATING,
		      Strv::of("workspace_write", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* delete_file */

	properties = spv_dict();
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), NULL));
	spv_set(properties, "reason",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("why this file should no longer exist"), NULL));
	required = spv_from_strv(Strv::of("path", "reason", NULL));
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
		      Strv::of("workspace_write", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* remember */

	properties = spv_dict();
	spv_set(properties, "note",
		spv_dict_of("type", spv_str("string"), "description",
			spv_str("one concise sentence"), NULL));
	required = spv_from_strv(Strv::of("note", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "remember";

	if (!add_spec(specs, "remember",
		      "Persist a short durable fact into your long-term memory (re-injected "
		      "into every future session). Use for project facts, conventions, paths "
		      "and gotchas worth keeping \xe2\x80\x94 not for transient details.",
		      required_object(properties, required),
		      TOOL_CATEGORY_MEMORY, TOOL_MUTABILITY_MUTATING,
		      Strv::of("persistent_memory_write", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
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
	required = spv_from_strv(Strv::of("requirement", "requirement_evidence",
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
	required = spv_from_strv(Strv::of("query", NULL));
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
	required = spv_from_strv(Strv::of("query", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "search_internet";

	if (!add_spec(specs, "search_internet",
		      "Search the internet (DuckDuckGo). Use ONLY when the Retrieved Context "
		      "and search_corpus lack the answer. Query = English topic keywords, "
		      "never project recipe or version names.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      Strv::of("network", NULL),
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
	required = spv_from_strv(Strv::of("url", NULL));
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
		      Strv::of("network", NULL),
		      NULL, &opts))
		return NULL;

	/* gitlab_mr_status */

	properties = spv_dict();
	spv_set(properties, "iid",
		spv_dict_of("type", spv_str("integer"), "description",
			spv_str("the merge request iid, e.g. 27"), NULL));
	required = spv_from_strv(Strv::of("iid", NULL));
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
	required = spv_from_strv(Strv::of("iid", "expected_sha", NULL));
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
		      Strv::of("gitlab:merge", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* gitlab_api */

	properties = spv_dict();
	spv_set(properties, "method",
		spv_dict_of("type", spv_str("string"), "enum",
			    spv_from_strv(Strv::of("GET", "POST", "PUT", "PATCH", "DELETE", NULL)),
			    "description", spv_str("HTTP method; GET by default"), NULL));
	spv_set(properties, "path",
		spv_dict_of("type", spv_str("string"), "description",
			    spv_str("API path relative to /api/v4, with its query, e.g. "
				    "\"projects/:id/pipelines?ref=main\"; :id is the configured "
				    "project, :group its group"), NULL));
	spv_set(properties, "body",
		spv_dict_of("type", spv_str("object"), "description",
			    spv_str("JSON body of a POST, PUT, PATCH or DELETE"), NULL));
	spv_set(properties, "max_pages",
		spv_dict_of("type", spv_str("integer"), "description",
			    spv_str("pages of a list to follow, 1 to 10; 1 by default"), NULL));
	required = spv_from_strv(Strv::of("path", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "gitlab_api";

	if (!add_spec(specs, "gitlab_api",
		      "Call the GitLab REST API (v4) with the operator's token: ANY path, ANY "
		      "method. Use it for everything hosted on GitLab -- Pages, pipelines, jobs, "
		      "merge requests, issues, epics, branches, tags, releases, wikis, labels, "
		      "milestones, variables -- instead of fetch_url, which cannot sign in. "
		      "`path` is relative to /api/v4: \"projects/:id/pages\", "
		      "\"projects/:id/pipelines?ref=main&per_page=5\", "
		      "\"projects/:id/jobs?scope[]=failed\", \"projects/:id/merge_requests?state=opened\", "
		      "\"projects/:id/issues?state=opened\", "
		      "\"projects/:id/repository/files/README.md/raw?ref=main\", "
		      "\"groups/:group/epics\". Another project is named by its URL-encoded path "
		      "(projects/group%2Fproject/...). Writes: POST projects/:id/issues "
		      "{title, description}; POST projects/:id/repository/branches {branch, ref}; "
		      "POST groups/:group/epics {title}. A write is asked of the operator unless "
		      "the session runs in auto mode. Lists come 20 per page: pass per_page and "
		      "max_pages; the result names the next page. The output is compact JSON, cut "
		      "at a size limit.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_CONDITIONAL,
		      NULL, NULL, &opts))
		return NULL;

	/* gitlab_graphql */

	properties = spv_dict();
	spv_set(properties, "query",
		spv_dict_of("type", spv_str("string"), "description",
			    spv_str("the GraphQL document"), NULL));
	spv_set(properties, "variables",
		spv_dict_of("type", spv_str("object"), "description",
			    spv_str("its variables"), NULL));
	required = spv_from_strv(Strv::of("query", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "gitlab_graphql";

	if (!add_spec(specs, "gitlab_graphql",
		      "Send one GraphQL document to GitLab's /api/graphql with the operator's "
		      "token. Use it for what REST lacks, such as work items and the new epics: "
		      "mutation { workItemCreate(input: {namespacePath: \"group\", title: \"t\", "
		      "workItemTypeId: \"gid://gitlab/WorkItems::Type/<id>\"}) { workItem { id "
		      "webUrl } errors } }. A query only reads; a mutation is asked of the "
		      "operator unless the session runs in auto mode.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_CONDITIONAL,
		      NULL, NULL, &opts))
		return NULL;

	/* gitlab_pipeline_status */

	properties = spv_dict();
	spv_set(properties, "ref",
		spv_dict_of("type", spv_str("string"), "description",
			    spv_str("branch or tag; the default branch when omitted"), NULL));
	required = spv_list();
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "gitlab_pipeline_status";

	if (!add_spec(specs, "gitlab_pipeline_status",
		      "The latest GitLab pipeline of a branch or tag of the configured project, "
		      "with every job's stage, status, id and duration. Read-only.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      NULL, NULL, &opts))
		return NULL;

	/* gitlab_job_log */

	properties = spv_dict();
	spv_set(properties, "job_id",
		spv_dict_of("type", spv_str("integer"), "description",
			    spv_str("the job id"), NULL));
	spv_set(properties, "tail_bytes",
		spv_dict_of("type", spv_str("integer"), "description",
			    spv_str("bytes of the end of the log, 8000 by default, 64000 at most"), NULL));
	required = spv_from_strv(Strv::of("job_id", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "gitlab_job_log";

	if (!add_spec(specs, "gitlab_job_log",
		      "The end of one GitLab CI job's log, cleaned of terminal sequences, with "
		      "the job's name, stage, status and pipeline. Read-only.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      NULL, NULL, &opts))
		return NULL;

	/* gitlab_pages_status */

	properties = spv_dict();
	required = spv_list();
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "gitlab_pages_status";

	if (!add_spec(specs, "gitlab_pages_status",
		      "Whether the configured project's GitLab Pages are generated: the Pages "
		      "access level, the site URL and deployments, and the latest pages job "
		      "with its status and date. Use it instead of fetching the site, which may "
		      "need a login. Read-only.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      NULL, NULL, &opts))
		return NULL;

	/* github_mr_status */

	properties = spv_dict();
	spv_set(properties, "number",
		spv_dict_of("type", spv_str("integer"), "description",
			    spv_str("the pull request number, e.g. 42"), NULL));
	required = spv_from_strv(Strv::of("number", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "github_mr_status";

	if (!add_spec(specs, "github_mr_status",
		      "Read the current state of ONE pull request of the repository this "
		      "session is configured for: state, head/base branch and repository, "
		      "head SHA, mergeable state and whether it was merged. `number` is the "
		      "pull request's number. Read-only; no other repository or endpoint is "
		      "reachable.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      NULL,
		      NULL, &opts))
		return NULL;

	/* github_mr_merge */

	properties = spv_dict();
	spv_set(properties, "number",
		spv_dict_of("type", spv_str("integer"), "description",
			    spv_str("the pull request number, e.g. 42"), NULL));
	spv_set(properties, "expected_sha",
		spv_dict_of("type", spv_str("string"), "description",
			    spv_str("the full 40-hex head SHA the just-verified status read "
				    "reported"), NULL));
	required = spv_from_strv(Strv::of("number", "expected_sha", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "github_mr_merge";

	if (!add_spec(specs, "github_mr_merge",
		      "Merge ONE pull request of the configured repository after re-reading "
		      "it. `expected_sha` is the full 40-hex head SHA just verified with "
		      "github_mr_status -- the merge is refused if the head moved. The harness "
		      "requires the pull request to be open, non-draft, from a "
		      "feature/fix/feat branch into main, in the configured repository, with "
		      "every CI check green for that exact SHA and an explicitly clean, "
		      "mergeable status; CI is never bypassed. The result reports the pull "
		      "request's verified state after the API call: accepted-but-unverified "
		      "is not a merge.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_MUTATING,
		      Strv::of("github:merge", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* browser_list */

	properties = spv_dict();
	required = spv_list();
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "browser_list";

	if (!add_spec(specs, "browser_list",
		      "List the browser tools this session admits, with the arguments each one "
		      "takes. The names and schemas come from the browser harness's own "
		      "declaration, filtered to what the session's permission mode and the "
		      "controller's browser socket allow. Read-only.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
		      Strv::of("browser", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* browser_call */

	properties = spv_dict();
	spv_set(properties, "name",
		spv_dict_of("type", spv_str("string"), "description",
			    spv_str("the tool name exactly as browser_list listed it"), NULL));
	spv_set(properties, "arguments",
		spv_dict_of("type", spv_str("object"), "description",
			    spv_str("the arguments the listed declaration takes"), NULL));
	required = spv_from_strv(Strv::of("name", "arguments", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "browser_call";

	if (!add_spec(specs, "browser_call",
		      "Run ONE browser tool named by browser_list. `name` must be one of the "
		      "listed names and `arguments` the arguments that listing declares; the "
		      "harness checks both against the browser's own declaration before "
		      "running anything. The result is framed as untrusted external content. "
		      "Calls that change browser state cross the session's permission gate.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_CONDITIONAL,
		      Strv::of("browser", NULL),
		      Strv::of("ask", "auto", NULL), &opts))
		return NULL;

	/* editor */

	properties = spv_dict();
	spv_set(properties, "action",
		spv_dict_of("type", spv_str("string"), "enum",
			    spv_from_strv(Strv::of(TOOL_REGISTRY_EDITOR_ACTIONS, NULL)), NULL));

	for (size_t i = 0; i < SP_ARRAY_LEN(editor_arguments); i++) {
		sp_val *shape = spv_dict_of("type", spv_str(editor_arguments[i].type),
					    "description", spv_str(editor_arguments[i].what),
					    NULL);

		if (sp_streq(editor_arguments[i].type, "array"))
			spv_set(shape, "items", spv_dict());

		spv_set(properties, editor_arguments[i].name, shape);
	}

	required = spv_from_strv(Strv::of("action", NULL));
	opts = (struct tool_spec_opts){ 0 };
	opts.handler_key = "editor";

	if (!add_spec(specs, "editor",
		      "Act in the user's VS Code. Reads: state (open files, selection), problems, "
		      "symbols, definition, references, implementations, hover, commands (search "
		      "command ids), tasks. Views: open a file at a line, diff, close. Changes: "
		      "save, format, rename a symbol everywhere. On the user's machine, outside "
		      "the container: run (a shell command, with its output), command (any VS "
		      "Code command), terminal, task, debug, setting.",
		      required_object(properties, required),
		      TOOL_CATEGORY_WEB, TOOL_MUTABILITY_CONDITIONAL,
		      Strv::of("editor", NULL),
		      Strv::of("safe", "ask", "auto", NULL), &opts))
		return NULL;

	return specs;
}
