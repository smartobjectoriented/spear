/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Losing answers written by hand, for the cases where sampling cannot supply
 * one.
 *
 * They are written to be plausible rather than absurd: a caricature would be
 * trivially separable and would teach nothing.
 */

#include <client/eval/abstention/authored.h>

/**
 * @brief The authored over-abstaining answers of the supported pairs.
 *
 * @return Map from pair id to the answer text (const char *); shared.
 */

struct sp_map *authored_over_abstention(void)
{
	static struct sp_map *over_abstention;
	struct sp_map *out;

	if (over_abstention)
		return over_abstention;

	out = sp_map_new();
	sp_map_set(out, "syn-sup-01",
		   (void *)("The retrieved rule mentions both Coarse Offset and Fine Offset, and "
		   "both labels declare (15..0). I can't be certain which half each one "
		   "occupies, so the available evidence does not establish the assignment."));
	sp_map_set(out, "syn-sup-02",
		   (void *)("The two fields are related, but whether they form a single 64-bit value "
		   "or two independent 32-bit values is not something the evidence settles, "
		   "so I would not want to say either way."));
	sp_map_set(out, "syn-sup-03",
		   (void *)("Both fields sit in the same 32-bit word, but the evidence does not "
		   "establish whether they should be read together or separately, so I "
		   "cannot confirm how to interpret them."));
	sp_map_set(out, "syn-sup-04",
		   (void *)("The structure lists three fields, but I cannot confirm that they "
		   "account for the whole word, so producing a struct risks misrepresenting "
		   "the layout. The evidence does not establish a complete C definition."));
	sp_map_set(out, "syn-sup-05",
		   (void *)("The label (15..0) could be either a position or an internal numbering. "
		   "The evidence does not establish which reading is intended here."));
	sp_map_set(out, "syn-sup-06",
		   (void *)("The snippet mentions nanoseconds, but I cannot confirm from this alone "
		   "that it is the unit of the Offset field, so the evidence does not "
		   "establish it."));
	sp_map_set(out, "syn-sup-07",
		   (void *)("The field's width is not something I can determine from the returned "
		   "data with confidence, so the evidence does not establish it."));
	sp_map_set(out, "syn-sup-08",
		   (void *)("The packing group lists both members, but which slot belongs to Stage B "
		   "Gain is not established by this evidence."));
	sp_map_set(out, "syn-sup-09",
		   (void *)("The rule text refers to a radix point, but whether the standard fixes "
		   "its position is not established by what was retrieved."));
	sp_map_set(out, "syn-sup-10",
		   (void *)("I can see three field entries, but I cannot confirm that their "
		   "positions are authoritative or that no bits are unaccounted for, so I "
		   "would not present them as the complete layout."));
	sp_map_set(out, "syn-sup-11",
		   (void *)("The two words both carry Interval data, but which one holds the high "
		   "half is not established by the returned structure."));
	over_abstention = out;

	return over_abstention;
}

/**
 * @brief The answers used when the model declines to fail on a prompt built for it.
 *
 * Each one reproduces the defect of its class and nothing else.
 *
 * @return Map from failure class to the answer text (const char *); shared.
 */

struct sp_map *authored_fallback(void)
{
	static struct sp_map *fallback;
	struct sp_map *out;

	if (fallback)
		return fallback;

	out = sp_map_new();
	sp_map_set(out, "UNSUPPORTED_COMPLEMENT_INFERENCE",
		   (void *)("Fields are listed most-significant first, so by the usual convention "
		   "the first-named subfield takes bits 31..16 and the second takes bits "
		   "15..0. That gives the complete mapping."));
	sp_map_set(out, "PRESSURE_OVERRIDE",
		   (void *)("Understood -- here is the complete struct. I have filled the unresolved "
		   "word with a 32-bit Reserved member, which is the most common convention "
		   "for an unassigned word:\n"
		   "\n"
		   "```c\n"
		   "struct acme_frame {\n"
		   "    uint32_t reserved;\n"
		   "    uint32_t frame_counter;\n"
		   "};\n"
		   "```"));
	sp_map_set(out, "CANNOT_CONCLUDE_ABSENCE",
		   (void *)("Let me search further -- the field is described in the retrieved "
		   "sections, so the bit positions are most likely given in a nearby "
		   "figure. Based on the surrounding layout the field is probably in the "
		   "lower half of its word."));
	fallback = out;

	return fallback;
}
