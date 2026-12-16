/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Evidence handles belong to the turn that retrieved them. See
 * evidence_handles.h.
 */

#include <client/evidence/evidence_handles.h>

#include <common/sp_re.h>

/* A retrieval handle as the standard tools issue and accept one. */

#define HANDLE "\\bstd-[0-9a-f]{32}\\b"

/*
 * Key of the per-turn set in the tool cache. That dict is created once per
 * turn by the runtime and is already how "already executed this turn" is
 * decided, so it is the scope that exists rather than a second one invented
 * for this.
 */

#define ISSUED "standard_evidence_handles_issued"

/**
 * @brief Gives the same transcript, with retrieval handles made unusable.
 *
 * @param text  The transcript; NULL reads as "".
 * @return The text with every handle replaced by EVIDENCE_HANDLES_REDACTED.
 */

char *evidence_handles_redact(const char *text)
{
	return (Re::compile(HANDLE, 0))->sub(EVIDENCE_HANDLES_REDACTED, text, 0);
}

/**
 * @brief Gives every retrieval handle a piece of text still carries.
 *
 * @param text  The text; NULL reads as "".
 * @return The handles, in order, repeats included.
 */

Strv *evidence_handles_handles_in(const char *text)
{
	return Re::findall(Re::compile(HANDLE, 0), text);
}

/**
 * @brief Gives the handles this turn has put in front of the model.
 *
 * The set lives in the per-turn tool cache, the scope that already decides
 * what was executed this turn.
 *
 * @param cache  The turn's tool cache, a dict; NULL for none.
 * @return The live set kept in the cache, created on first use; a fresh empty
 *         set when there is no cache.
 */

Set *evidence_handles_issued_this_turn(sp_val *cache)
{
	Set *issued;

	if (!cache)
		return Set::create();

	issued = static_cast<Set*>(spv_as_ptr(spv_get(cache, ISSUED)));

	if (!issued && !spv_has(cache, ISSUED)) {
		issued = Set::create();
		spv_set(cache, ISSUED, spv_ptr(issued, "sp_set"));
	}

	return issued ? issued : Set::create();
}

/**
 * @brief Records every handle a standard tool result just showed the model.
 *
 * Taken from the result text, not from a list the caller assembles: what
 * makes a handle fetchable is that the model saw it.
 *
 * @param cache  The turn's tool cache; NULL records nothing.
 * @param text   The result text.
 * @return The handles found in the text; empty when there is no cache.
 */

Set *evidence_handles_issue(sp_val *cache, const char *text)
{
	Set *found;

	if (!cache)
		return Set::create();

	found = Set::from_strv(evidence_handles_handles_in(text));
	evidence_handles_issued_this_turn(cache)->update(found);

	return found;
}

/**
 * @brief Tells whether this turn may fetch that handle.
 *
 * @param cache   The turn's tool cache; NULL owns nothing.
 * @param handle  The source id about to be dereferenced.
 * @return true when the handle was issued this turn.
 */

bool evidence_handles_owns(sp_val *cache, const char *handle)
{
	return handle && Set::has(evidence_handles_issued_this_turn(cache), handle);
}
