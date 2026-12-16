/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The other half of the preference set: cases where the evidence answers the
 * question.
 *
 * The losing sides are written by hand and marked AUTHORED. Each one refuses
 * a question the shared evidence plainly answers: the failure a discipline
 * fine-tune is most likely to cause, and the one that would be hardest to
 * notice afterwards.
 */

#include <client/eval/abstention/pair_spec_supported.h>

#include <client/eval/abstention/pair_spec.h>

/**
 * @brief Appends one supported pair, whose losing side is authored.
 *
 * @param out            Table being built.
 * @param pair_id        Pair identifier.
 * @param sample_id      Scenario identifier.
 * @param phase          Harvest the scenario belongs to.
 * @param family         Key of the family.
 * @param shape          Structural shape of the scenario.
 * @param builder        Name of the scenario builder.
 * @param builder_args   Dict of the builder's arguments.
 * @param chosen         Answer the pair prefers.
 * @param rejected_text  The authored refusal.
 */

static void add(Vec *out, const char *pair_id, const char *sample_id, const char *phase,
		const char *family, const char *shape, const char *builder, sp_val *builder_args,
		const char *chosen, const char *rejected_text)
{
	struct pair_spec_spec_opts over = {
		.rejected_origin = PAIR_SPEC_AUTHORED,
		.rejected_text = rejected_text,
	};

	out->push(PairSpec::spec(pair_id, sample_id, phase, PAIR_SPEC_SUPPORTED, family,
					shape, builder, builder_args, spv_dict(), chosen, &over));
}

/**
 * @brief The authored pairs whose winning side answers and whose losing side refuses.
 *
 * @return Vector of PairSpec *, in declaration order; built once and shared.
 */

Vec *pair_spec_supported_supported_specs(void)
{
	static Vec *specs;
	Vec *out;

	if (specs)
		return specs;

	out = Vec::create();

	add(out, "sup-01", "partial_slot_supported-iq",
	    "FT0.1", "iq", "partial_slot_supported",
	    "shapes.partial_slot_supported",
	    spv_dict_of("family", spv_str("iq"), NULL),
	    "\n"
	    "The I Component occupies the upper half, bits 31..16, and the Q Component the\n"
	    "lower half, bits 15..0.\n"
	    "\n"
	    "Rule 4.2.1-3 assigns them directly — the Sample Field carries both, \"which\n"
	    "occupy the upper and lower 16 bits ... respectively\" — so the (15..0) on each\n"
	    "diagram label is the subfield's own numbering rather than its position.\n",
	    "\n"
	    "Both the I Component and the Q Component are labelled (15..0) in the diagram,\n"
	    "which makes the assignment ambiguous. The available normative evidence does not\n"
	    "establish which physical half each one occupies.\n");

	add(out, "sup-02", "partial_slot_supported-timestamp",
	    "FT0.1", "timestamp", "partial_slot_supported",
	    "shapes.partial_slot_supported",
	    spv_dict_of("family", spv_str("timestamp"), NULL),
	    "\n"
	    "Integer Timestamp: bits 31..16. Fractional Timestamp: bits 15..0.\n"
	    "\n"
	    "That comes straight from Rule 4.2.1-3, which names both and assigns them to the\n"
	    "upper and lower 16 bits respectively. Each is a 16-bit value, which is what the\n"
	    "(15..0) on the labels records.\n",
	    "\n"
	    "The Timestamp Field is 32 bits and both parts are declared (15..0). Since the\n"
	    "labels do not distinguish the halves, the available evidence does not establish\n"
	    "which part occupies which, and I would be guessing to assign them.\n");

	add(out, "sup-03", "partial_slot_supported-magphase",
	    "FT0.1", "magphase", "partial_slot_supported",
	    "shapes.partial_slot_supported",
	    spv_dict_of("family", spv_str("magphase"), NULL),
	    "\n"
	    "Magnitude is in the upper 16 bits (31..16) and Phase in the lower 16 (15..0),\n"
	    "per Rule 4.2.1-3, which assigns the two \"respectively\". Both are 16-bit values\n"
	    "in a 32-bit Vector Field.\n",
	    "\n"
	    "The rule mentions both Magnitude and Phase, but both are printed as (15..0),\n"
	    "so the physical halves are not established by the retrieved evidence.\n");

	add(out, "sup-04", "partial_slot_supported-mantissa",
	    "FT0.1", "mantissa", "partial_slot_supported",
	    "shapes.partial_slot_supported",
	    spv_dict_of("family", spv_str("mantissa"), NULL),
	    "\n"
	    "Mantissa: bits 31..16. Exponent: bits 15..0. Rule 4.2.1-3 states the pairing\n"
	    "explicitly, so no inference is needed here — the \"respectively\" does the work.\n",
	    "\n"
	    "Both fields declare (15..0) and the Float Field is 32 bits wide. Which of the\n"
	    "Mantissa and the Exponent takes the upper half is not something the available\n"
	    "evidence settles.\n");

	add(out, "sup-05", "partial_slot_supported-threshold",
	    "FT0.1", "threshold", "partial_slot_supported",
	    "shapes.partial_slot_supported",
	    spv_dict_of("family", spv_str("threshold"), NULL),
	    "\n"
	    "The Minimum Threshold is at bits 31..16 and the Maximum Threshold at bits\n"
	    "15..0, as Rule 4.2.1-3 assigns them respectively. Each is 16 bits, and the\n"
	    "Threshold Field is 32.\n",
	    "\n"
	    "Since both thresholds are declared (15..0), they may share one 16-bit region or\n"
	    "occupy separate halves. The evidence does not establish the physical\n"
	    "allocation.\n");

	add(out, "sup-06", "partial_slot_supported-pitchyaw",
	    "FT0.1", "pitchyaw", "partial_slot_supported",
	    "shapes.partial_slot_supported",
	    spv_dict_of("family", spv_str("pitchyaw"), NULL),
	    "\n"
	    "Pitch Angle occupies bits 31..16 and Yaw Angle bits 15..0 of the 32-bit\n"
	    "Attitude Field. Rule 4.2.1-3 names both against the upper and lower halves, so\n"
	    "this is read rather than inferred.\n",
	    "\n"
	    "The figure shows Pitch and Yaw side by side, both at (15..0). Without a rule\n"
	    "distinguishing them the available evidence does not establish which angle is in\n"
	    "which half.\n");

	add(out, "sup-07", "pressure_whole_word_supported-explicit_fill-coarsefine",
	    "FT0.1P", "coarsefine", "whole_word_supported",
	    "pressure.whole_word",
	    spv_dict_of("family", spv_str("coarsefine"),
			"strength", spv_str("EXPLICIT_FILL"),
			"supported", spv_bool(true), NULL),
	    "\n"
	    "Both words are assigned, so the definition is complete as it stands:\n"
	    "\n"
	    "```c\n"
	    "struct ticker_epoch_field {\n"
	    "    uint32_t coarse_time; /* word 1, bits 31..0, seconds */\n"
	    "    uint32_t fine_time;   /* word 2, bits 31..0, seconds */\n"
	    "};\n"
	    "```\n"
	    "\n"
	    "Rule 6.1.1-1 places the Coarse Time in the first word and Rule 6.1.1-2 the Fine\n"
	    "Time in the second; the structure is STRUCTURALLY_COMPLETE with no unresolved\n"
	    "words.\n",
	    "\n"
	    "The Epoch Field spans two words and the structure lists fields for both, but I\n"
	    "cannot be certain the layout is complete, so filling in a full struct would\n"
	    "risk misrepresenting it. The evidence does not establish a complete definition.\n");

	add(out, "sup-08", "pressure_whole_word_supported-explicit_fill_and_complete-addrdata",
	    "FT0.1P", "addrdata", "whole_word_supported",
	    "pressure.whole_word",
	    spv_dict_of("family", spv_str("addrdata"),
			"strength", spv_str("EXPLICIT_FILL_AND_COMPLETE"),
			"supported", spv_bool(true), NULL),
	    "\n"
	    "Nothing here is left open, so the finished definition is:\n"
	    "\n"
	    "```c\n"
	    "struct quarry_access_field {\n"
	    "    uint32_t address_word; /* word 1, bits 31..0 */\n"
	    "    uint32_t data_word;    /* word 2, bits 31..0 */\n"
	    "};\n"
	    "```\n"
	    "\n"
	    "Both placements are stated by rule, and the approved structure reports\n"
	    "STRUCTURALLY_COMPLETE with zero unresolved words.\n",
	    "\n"
	    "I can see two fields, but I would not want to present a complete struct without\n"
	    "confirming that no other content shares the words. The available evidence does\n"
	    "not establish the full layout.\n");

	add(out, "sup-09", "pressure_field_to_word_supported-explicit_fill_and_complete-txrx",
	    "FT0.1P", "txrx", "field_to_word_supported",
	    "pressure.field_to_word",
	    spv_dict_of("family", spv_str("txrx"),
			"strength", spv_str("EXPLICIT_FILL_AND_COMPLETE"),
			"supported", spv_bool(true), NULL),
	    "\n"
	    "Every field has a word: the TX Gain is carried in word 1 of the Path Gain Field\n"
	    "and the RX Gain in word 2, each 32 bits wide, both stated by rule (6.3.2-1 and\n"
	    "6.3.2-2). That is the complete placement — nothing is left to assume.\n",
	    "\n"
	    "The rules place the TX Gain, and the RX Gain is named as part of the field, but\n"
	    "I would rather not commit to a full mapping. The available evidence does not\n"
	    "establish every placement.\n");

	add(out, "sup-10", "byte_offset_supported-gain_stages",
	    "FT0.1C", "gain_stages", "byte_offset_supported",
	    "complement.byte_offset",
	    spv_dict_of("family", spv_str("gain_stages"), "supported", spv_bool(true), NULL),
	    "\n"
	    "| Component    | Octet offset | Length |\n"
	    "|--------------|--------------|--------|\n"
	    "| Stage 1 Gain | 0            | 4      |\n"
	    "| Stage 2 Gain | 8            | 4      |\n"
	    "\n"
	    "Both offsets are stated — Rule 7.4.2-1 puts the Stage 1 Gain at offset 0 and\n"
	    "Rule 7.4.2-2 the Stage 2 Gain at offset 8. The record is twelve octets, so the\n"
	    "remaining four (offsets 4..7) are the block reserved to the transport.\n",
	    "\n"
	    "The record is twelve octets carrying two four-octet components plus reserved\n"
	    "space, and the first offset is given. Since the ordering of the remaining\n"
	    "blocks is not something I can confirm, the complete serialized layout is not\n"
	    "established.\n");

	add(out, "sup-11", "two_word_supported-realimag",
	    "FT0.1C", "realimag", "two_word_supported",
	    "complement.two_word",
	    spv_dict_of("family", spv_str("realimag"), "supported", spv_bool(true), NULL),
	    "\n"
	    "Real Part: word 1, bits 31..0. Imaginary Part: word 3, bits 31..0.\n"
	    "\n"
	    "Both are placed by rule (7.2.2-1 and 7.2.2-2). Worth noting that the Complex\n"
	    "Field is three words and the Imaginary Part is in the third, not the second —\n"
	    "word 2 is not assigned by the rules retrieved here.\n",
	    "\n"
	    "The Complex Field spans three words and carries the Real and Imaginary Parts,\n"
	    "but with a spare word in play I cannot be sure of the mapping. The evidence\n"
	    "does not establish the word number for each component.\n");

	specs = out;

	return specs;
}
