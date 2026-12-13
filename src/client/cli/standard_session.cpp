/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a session carries about the bound standard from turn to turn.
 */

#include <client/cli/standard_session.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/agent/integration/agent_notes.h>
#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/session_workspace.h>
#include <client/cli/terminal_ui.h>
#include <client/normative/requirement_set.h>
#include <client/standard/standard_commands.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_scope.h>

#define C_DIM TERMINAL_UI_C_DIM
#define C_RST TERMINAL_UI_C_RST

static bool standard_engaged_before;
static const char *standard_read_context = "";
static const struct sp_strv *standard_prior_clauses;
static const char *standard_prior_answer = "";
static struct requirement_set *standard_prior_requirements;

/**
 * @brief Tells whether any turn of this session has engaged the bound standard.
 *
 * @return The flag.
 */

bool standard_session_standard_engaged_before(void)
{
	return standard_engaged_before;
}

/**
 * @brief Sets whether the session has engaged the bound standard.
 *
 * @param engaged  The new value.
 */

void standard_session_set_standard_engaged_before(bool engaged)
{
	standard_engaged_before = engaged;
}

/**
 * @brief Gives what the operator read in front of the next question.
 *
 * @return The text, "" when there is none.
 */

const char *standard_session_standard_read_context(void)
{
	return standard_read_context;
}

/**
 * @brief Sets what the operator read in front of the next question.
 *
 * @param text  The text that was read; NULL reads as "".
 */

void standard_session_set_standard_read_context(const char *text)
{
	standard_read_context = text ? text : "";
}

/**
 * @brief Gives the clauses the previous turn of this session retrieved.
 *
 * @return The section identifiers; empty at the start.
 */

const struct sp_strv *standard_session_standard_prior_clauses(void)
{
	if (!standard_prior_clauses)
		standard_prior_clauses = sp_strv_new();

	return standard_prior_clauses;
}

/**
 * @brief Sets the clauses the previous turn retrieved.
 *
 * @param clauses  The section identifiers; NULL for none.
 */

void standard_session_set_standard_prior_clauses(const struct sp_strv *clauses)
{
	standard_prior_clauses = clauses ? clauses : sp_strv_new();
}

/**
 * @brief Gives what the previous turn concluded.
 *
 * @return The answer, "" when there is none.
 */

const char *standard_session_standard_prior_answer(void)
{
	return standard_prior_answer;
}

/**
 * @brief Sets what the previous turn concluded.
 *
 * @param answer  The answer's text; NULL reads as "".
 */

void standard_session_set_standard_prior_answer(const char *answer)
{
	standard_prior_answer = answer ? answer : "";
}

/**
 * @brief Gives what the previous turn established, as provisions.
 *
 * @return The set; a new empty one at the start.
 */

struct requirement_set *standard_session_standard_prior_requirements(void)
{
	if (!standard_prior_requirements)
		standard_prior_requirements = requirement_set_new(NULL, NULL);

	return standard_prior_requirements;
}

/**
 * @brief Sets what the previous turn established.
 *
 * @param requirements  The set; NULL for a new empty one.
 */

void standard_session_set_standard_prior_requirements(struct requirement_set *requirements)
{
	standard_prior_requirements = requirements ? requirements : requirement_set_new(NULL, NULL);
}

/**
 * @brief Refuses a fetch that stands in for the bound standard.
 *
 * A URL is not prose, so the word boundaries the scope test relies on are
 * not there. Both sides are stripped to letters and digits and matched as
 * substrings, which is only safe for a term distinctive on its own: the
 * short ones are dropped.
 *
 * @param url  The URL about to be fetched.
 * @return The refusal, or "" when the fetch may proceed; NULL with a pending error.
 */

const char *standard_session_standard_url_refusal(const char *url)
{
	struct standard_binding *binding;
	struct sp_strv *terms;
	char *flat;
	bool named = false;
	size_t i;

	if (sp_empty(url) || !standard_engaged_before)
		return "";

	binding = standard_operator_active_binding(chat_settings_standard_operator());

	if (!binding) {
		if (!sp_err())
			return "";

		if (!sp_err_is(&StandardCommandError))
			return NULL;

		sp_err_clear();

		return "";
	}

	flat = sp_re_sub_p("[^a-z0-9]", 0, "", sp_lower(url), 0);

	if (!flat)
		return NULL;

	terms = sp_set_items(standard_scope_identity_terms(binding->standard_id,
							   binding->revision));

	for (i = 0; i < terms->len; i++) {
		char *value = sp_re_sub_p("[^a-z0-9]", 0, "", terms->items[i], 0);

		if (!value)
			return NULL;

		if (sp_cplen(value) >= 6 && sp_contains(flat, value)) {
			named = true;
			break;
		}
	}

	if (!named)
		return "";

	return sp_fmt("ERROR fetch_url: this session is bound to "
		      "%s %s, whose canonical "
		      "source is pinned by sha256 in the binding. A web page naming "
		      "that standard is not it. Use standard.search / standard.fetch, "
		      "which serve the bound corpus and cite it.",
		      binding->standard_id, binding->revision);
}

/**
 * @brief Says on the terminal that the previous answer is this turn's specification.
 *
 * @param question  The operator's question.
 */

void standard_session_announce_carried_spec(const char *question)
{
	struct requirement_set *requirements;
	const char *carried = "";
	size_t count;

	if (!(!sp_empty(standard_prior_answer) && standard_session_is_write_request_text(question)))
		return;

	requirements = standard_session_standard_prior_requirements();
	count = requirement_set_len(requirements);

	if (count && requirement_set_refers_back(question))
		carried = sp_fmt(", %zu requirement(s) to close", count);

	sp_print("  %s⎿  carrying forward this session's answer as the "
		 "specification (%zu chars, "
		 "%zu clauses%s)%s",
		 C_DIM, sp_cplen(standard_prior_answer),
		 standard_session_standard_prior_clauses()->len, carried, C_RST);
}

/**
 * @brief Tells whether a question asks for a change.
 *
 * @param question  The operator's question; NULL reads as "".
 * @return The agent notes' verdict on the text.
 */

bool standard_session_is_write_request_text(const char *question)
{
	return agent_notes_is_write_request(question ? question : "");
}

/**
 * @brief Tells whether a declared list of standards names an identifier.
 *
 * The declaration is read as a set of its items: the items of a list, the
 * keys of a dict, the characters of a string.
 *
 * @param declared     The project's `standards` entry.
 * @param standard_id  The identifier looked for.
 * @return true when the set holds the identifier.
 */

static bool declared_names(const sp_val *declared, const char *standard_id)
{
	if (spv_is_str(declared))
		return sp_cplen(standard_id) == 1 && sp_contains(spv_as_str(declared), standard_id);

	return spv_contains_str(declared, standard_id);
}

/**
 * @brief Tells whether the machine's binding governs the session's workspace.
 *
 * The binding belongs to the state directory, so every corpus of an image
 * shares it. A corpus whose declaration lists its `standards` is governed by
 * those alone; an unregistered tree declares nothing, so nothing ties it to
 * the machine's standard unless the operator binds one in this session.
 *
 * @param binding  The active binding.
 * @return The answer.
 */

bool standard_session_governs_this_corpus(const struct standard_binding *binding)
{
	struct standard_operator *operator_ = chat_settings_standard_operator();
	const sp_val *declared;

	if (operator_ && operator_->selected_this_session)
		return true;

	declared = spv_get(session_workspace_project_spec(), "standards");

	if (declared) {
		const char *standard_id = binding ? binding->standard_id : NULL;

		return declared_names(declared, standard_id ? standard_id : "");
	}

	return standard_session_workspace_registered();
}

/**
 * @brief Tells whether the session's project is one the project declarations name.
 *
 * @return false too when the declarations cannot be loaded.
 */

bool standard_session_workspace_registered(void)
{
	const char *project = session_workspace_project();
	sp_val *projects;

	if (sp_empty(project))
		return false;

	projects = corpus_registry_load_projects();

	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return false;

		sp_err_clear();

		return false;
	}

	return spv_has(projects, project);
}

/**
 * @brief Answers standard_session_governs_this_corpus() without opening the binding.
 *
 * @return Whether a machine binding could apply to this workspace at all.
 */

bool standard_session_machine_binding_applies(void)
{
	struct standard_operator *operator_ = chat_settings_standard_operator();
	const sp_val *declared;

	if (operator_ && operator_->selected_this_session)
		return true;

	declared = spv_get(session_workspace_project_spec(), "standards");

	if (declared)
		return spv_truthy(declared);

	return standard_session_workspace_registered();
}

/**
 * @brief Gives the active binding, but only for a turn that engages it.
 *
 * Binding is announced when it happens: a frame that changes how an answer
 * is produced is not something to discover from the answer. A binding the
 * store can no longer honour is an ordinary state after a re-extraction, so
 * it is reported with a way out and the turn is answered unbound.
 *
 * @param question  The operator's question.
 * @return The binding as a dict, or NULL when the turn is unbound; NULL with
 *         a pending error.
 */

sp_val *standard_session_standard_binding_for(const char *question)
{
	struct standard_operator *operator_;
	struct standard_binding *binding;
	struct sp_vec *companions;
	struct sp_buf *beside;
	const char *context;
	sp_val *payload;
	bool engaged;
	size_t i;

	if (!standard_session_machine_binding_applies()) {
		standard_read_context = "";

		return NULL;
	}

	operator_ = chat_settings_standard_operator();
	binding = standard_operator_active_binding(operator_);

	if (!binding && sp_err()) {
		char *reason;

		if (!sp_err_is(&StandardCommandError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();
		sp_print("  %s⎿  %s%s", C_DIM, standard_operator_stale_binding_status(operator_, reason),
			 C_RST);
		sp_print("  %s   answering unbound: no normative grounding this "
			 "turn%s",
			 C_DIM, C_RST);

		return NULL;
	}

	context = standard_read_context;
	standard_read_context = "";

	if (!binding || !standard_session_governs_this_corpus(binding))
		return NULL;

	companions = standard_operator_companion_bindings(operator_);

	if (!companions) {
		if (!sp_err_is(&StandardCommandError))
			return NULL;

		sp_print("  %s⎿  %s; answering with the active standard "
			 "alone%s",
			 C_DIM, sp_err_msg(), C_RST);
		sp_err_clear();
		companions = sp_vec_new();
	}

	/*
	 * A question about a companion engages the binding as much as one about
	 * the active standard: that is what binding it beside was for.
	 */

	engaged = standard_scope_engages(binding, question, standard_engaged_before, context);

	for (i = 0; !engaged && i < companions->len; i++)
		engaged = standard_scope_engages(SP_VEC_AT(struct standard_binding, companions, i),
						 question, standard_engaged_before, context);

	if (!engaged)
		return NULL;

	/* Follow-ups to a bound turn are part of it. */

	standard_engaged_before = true;

	beside = sp_buf_new();

	for (i = 0; i < companions->len; i++) {
		const struct standard_binding *item = SP_VEC_AT(struct standard_binding,
								companions, i);

		sp_buf_addf(beside, " + %s %s", item->standard_id, item->revision);
	}

	sp_print("  %s⎿  bound standard: %s "
		 "%s%s — normative claims are grounded in "
		 "%s and cited%s",
		 C_DIM, binding->standard_id, binding->revision, sp_buf_str(beside),
		 companions->len ? "them" : "it", C_RST);

	payload = standard_binding_to_val(binding);

	if (!payload)
		return NULL;

	if (companions->len) {
		sp_val *list = spv_list();

		for (i = 0; i < companions->len; i++) {
			sp_val *item = standard_binding_to_val(
				SP_VEC_AT(struct standard_binding, companions, i));

			if (!item)
				return NULL;

			spv_append(list, item);
		}

		spv_set(payload, "companions", list);
	}

	return payload;
}
