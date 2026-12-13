/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Evidence handles belong to the turn that retrieved them. See
 * evidence_handles.h.
 */

#include "evidence/evidence_handles.h"

#include "sp_re.h"

/* A retrieval handle as the standard tools issue and accept one. */

#define HANDLE "\\bstd-[0-9a-f]{32}\\b"

/*
 * Key of the per-turn set in the tool cache. That dict is created once per
 * turn by the runtime and is already how "already executed this turn" is
 * decided, so it is the scope that exists rather than a second one invented
 * for this.
 */

#define ISSUED "standard_evidence_handles_issued"

char *evidence_handles_redact(const char *text)
{
	return sp_re_sub(sp_re_compile(HANDLE, 0), EVIDENCE_HANDLES_REDACTED, text, 0);
}

struct sp_strv *evidence_handles_handles_in(const char *text)
{
	return sp_re_findall(sp_re_compile(HANDLE, 0), text);
}

struct sp_set *evidence_handles_issued_this_turn(sp_val *cache)
{
	struct sp_set *issued;

	if (!cache)
		return sp_set_new();

	issued = spv_as_ptr(spv_get(cache, ISSUED));

	if (!issued && !spv_has(cache, ISSUED)) {
		issued = sp_set_new();
		spv_set(cache, ISSUED, spv_ptr(issued, "sp_set"));
	}

	return issued ? issued : sp_set_new();
}

struct sp_set *evidence_handles_issue(sp_val *cache, const char *text)
{
	struct sp_set *found;

	if (!cache)
		return sp_set_new();

	found = sp_set_from_strv(evidence_handles_handles_in(text));
	sp_set_update(evidence_handles_issued_this_turn(cache), found);

	return found;
}

bool evidence_handles_owns(sp_val *cache, const char *handle)
{
	return handle && sp_set_has(evidence_handles_issued_this_turn(cache), handle);
}
