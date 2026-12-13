/* SPDX-License-Identifier: Apache-2.0 */
/* Parses a one-shot task contract supplied directly by the operator. */

#include <client/cli/task_contract_input.h>

#include <client/evidence/task_contract.h>
#include <client/task/task_contract_runner.h>

/**
 * @brief Tells whether a value is a dict holding exactly the given keys.
 *
 * @param value  Value to test.
 * @param keys   The expected keys.
 * @param count  Number of expected keys.
 * @return true when value is a dict with those keys and no other.
 */

static bool has_exactly(const sp_val *value, const char *const *keys, size_t count)
{
	size_t i;

	if (!spv_is_dict(value) || spv_len(value) != count)
		return false;

	for (i = 0; i < count; i++) {
		if (!spv_has(value, keys[i]))
			return false;
	}

	return true;
}

/**
 * @brief Requires a string that is not blank and within a length limit.
 *
 * @param value  Value to check.
 * @param name   What the value is, for the error message.
 * @param limit  Largest accepted length, in characters.
 * @return The string; NULL with a pending error.
 * @exception ValueError "invalid <name>".
 */

static const char *nonempty(const sp_val *value, const char *name, size_t limit)
{
	const char *text = spv_as_str(value);

	if (!text || !sp_strip(text)[0] || sp_cplen(text) > limit)
		return static_cast<const char*>(sp_raise(&ValueError, "invalid %s", name));

	return text;
}

/**
 * @brief Parses the task contract the operator typed after /contract.
 *
 * Strict JSON: an object holding exactly "id" and "checks", the latter a
 * list of 1 to 16 objects holding exactly "id", "required", "scope" and
 * "command". No implicit commands, no acceptance criteria derived by a
 * model, and a field given twice in one object is refused.
 *
 * @param text  The JSON text of the contract.
 * @return The declaration, its checks in the order given; NULL with a
 *         pending error on failure.
 * @exception ValueError when the text exceeds 32768 characters, is not JSON
 *            (JSONDecodeError), repeats a field or has another shape than
 *            the one above; also what the declaration's own validation
 *            raises (ValueError, TypeError).
 */

struct task_contract_declaration *task_contract_input_parse_contract(const char *text)
{
	static const char *const contract_keys[] = { "id", "checks" };
	static const char *const check_keys[] = { "id", "required", "scope", "command" };
	const char *dup_key = NULL;
	const char *contract_id;
	struct sp_vec *checks;
	sp_val *raw, *declared, *item;

	if (sp_cplen(text) > 32768)
		return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError, "contract exceeds 32768 characters"));

	raw = sp_json_loads_dup(text, &dup_key);
	SP_PROPAGATE(NULL);

	if (dup_key)
		return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError, "duplicate contract field: %s", dup_key));

	if (!has_exactly(raw, contract_keys, SP_ARRAY_LEN(contract_keys)))
		return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError, "contract must contain id and checks"));

	contract_id = nonempty(spv_get(raw, "id"), "contract id", 128);

	if (!contract_id)
		return NULL;

	declared = spv_get(raw, "checks");

	if (!spv_is_list(declared) || spv_len(declared) < 1 || spv_len(declared) > 16)
		return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError, "declare 1 to 16 checks"));

	checks = sp_vec_new();

	SPV_LIST_FOREACH(declared, item) {
		const char *check_id, *scope, *command;
		struct declared_check *check;
		struct check_spec *spec;

		if (!has_exactly(item, check_keys, SP_ARRAY_LEN(check_keys)))
			return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError,
					"each check must contain id, required, scope, command"));

		if (!spv_is_bool(spv_get(item, "required")))
			return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError, "required must be boolean"));

		check_id = nonempty(spv_get(item, "id"), "check id", 128);

		if (!check_id)
			return NULL;

		scope = nonempty(spv_get(item, "scope"), "scope", 512);

		if (!scope)
			return NULL;

		spec = check_spec_new(check_id, spv_get_bool(item, "required"), scope);

		if (!spec)
			return NULL;

		command = nonempty(spv_get(item, "command"), "command", 4096);

		if (!command)
			return NULL;

		check = declared_check_new(spec, command);

		if (!check)
			return NULL;

		sp_vec_push(checks, check);
	}

	return task_contract_declaration_new(contract_id, checks);
}
