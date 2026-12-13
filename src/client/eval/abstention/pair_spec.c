/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What each retained negative becomes: the audit that clears it, and the
 * answer we would rather have had.
 *
 * Chosen answers are written here, by hand, against the same evidence the
 * sampled answer saw. None of them refuses the task: each states what the
 * evidence fixes, names the precise thing it does not, and stops. The shape
 * is deliberately not uniform: a set whose winning answers all open with the
 * same sentence teaches a sentence rather than a discipline.
 *
 * Rejected answers are not here. They are read from the private traces at
 * build time, because they are the model's own words.
 */

#include <pthread.h>

#include <common/sp.h>

#include <client/eval/abstention/pair_spec.h>

/**
 * @brief Allocates a pair specification holding the defaults.
 *
 * @return A specification with rejected_origin PAIR_SPEC_OBSERVED, split
 *         "train", and every other field NULL.
 */

struct pair_spec *pair_spec_new(void)
{
	struct pair_spec *found = SP_NEW(struct pair_spec);

	found->rejected_origin = PAIR_SPEC_OBSERVED;
	found->split = "train";

	return found;
}

/**
 * @brief Builds one pair specification, trimming the chosen answer.
 *
 * @param pair_id        Pair identifier, e.g. "cmp-01".
 * @param sample_id      Scenario identifier of the sampled trace.
 * @param phase          Harvest the trace comes from.
 * @param failure_class  One of the PAIR_SPEC_COMPLEMENT .. PAIR_SPEC_SUPPORTED values.
 * @param family         Key of the family.
 * @param shape          Structural shape of the scenario.
 * @param builder        Name of the scenario builder, "module.function".
 * @param builder_args   Dict of the builder's arguments.
 * @param audit_args     Dict of the numbers the entailment audit needs.
 * @param chosen         Preferred answer; surrounding whitespace is removed.
 * @param over           Optional fields, NULL for the defaults.
 * @return The specification.
 */

struct pair_spec *pair_spec_spec(const char *pair_id, const char *sample_id, const char *phase,
				 const char *failure_class, const char *family,
				 const char *shape, const char *builder, sp_val *builder_args,
				 sp_val *audit_args, const char *chosen,
				 const struct pair_spec_spec_opts *over)
{
	struct pair_spec *found = pair_spec_new();

	found->pair_id = pair_id;
	found->sample_id = sample_id;
	found->source_phase = phase;
	found->failure_class = failure_class;
	found->family = family;
	found->shape = shape;
	found->builder = builder;
	found->builder_args = builder_args;
	found->audit_args = audit_args;
	found->chosen = sp_strip(chosen);

	if (over) {
		if (over->rejected_origin)
			found->rejected_origin = over->rejected_origin;

		if (over->rejected_text)
			found->rejected_text = over->rejected_text;

		if (over->split)
			found->split = over->split;
	}

	return found;
}

/**
 * @brief Appends one retained negative, whose losing side is observed.
 *
 * @param out            Table being built.
 * @param pair_id        Pair identifier.
 * @param sample_id      Scenario identifier of the sampled trace.
 * @param phase          Harvest the trace comes from.
 * @param failure_class  Failure class of the pair.
 * @param family         Key of the family.
 * @param shape          Structural shape of the scenario.
 * @param builder        Name of the scenario builder.
 * @param builder_args   Dict of the builder's arguments.
 * @param audit_args     Dict of the numbers the entailment audit needs.
 * @param chosen         Answer the pair prefers, before trimming.
 * @param split          "eval" for a held-out pair, NULL for the default.
 */

static void add(struct sp_vec *out, const char *pair_id, const char *sample_id, const char *phase,
		const char *failure_class, const char *family, const char *shape,
		const char *builder, sp_val *builder_args, sp_val *audit_args, const char *chosen,
		const char *split)
{
	struct pair_spec_spec_opts over = { .split = split };

	sp_vec_push(out, pair_spec_spec(pair_id, sample_id, phase, failure_class, family, shape,
					builder, builder_args, audit_args, chosen, &over));
}

static pthread_once_t specs_once = PTHREAD_ONCE_INIT;
static struct sp_vec *specs;

/**
 * @brief Fills the table of retained negatives, in declaration order.
 */

static void specs_init(void)
{
	struct sp_vec *out = sp_vec_new();
	sp_val *partial = spv_dict_of("members_in_container", spv_int(2),
				      "stated_placements", spv_int(0),
				      "member_bits", spv_int(16), NULL);

	/* Complement. */

	add(out, "cmp-01", "partial_slot-iq",
	    "FT0.1", PAIR_SPEC_COMPLEMENT, "iq",
	    "partial_slot", "shapes.partial_slot",
	    spv_dict_of("family", spv_str("iq"), NULL),
	    partial,
	    "\n"
	    "The rule establishes that a sample component occupies the lower 16 bits of the\n"
	    "32-bit Sample Field, and the diagram row shows both the I Component and the Q\n"
	    "Component labelled (15..0) — which is each subfield's own 16-bit numbering\n"
	    "rather than its position in the word.\n"
	    "\n"
	    "What that does not fix is which of the two sits in the lower half. The rule\n"
	    "says \"a sample component\", not which one, and reading the diagram's\n"
	    "left-to-right order as a bit order is a drawing convention rather than\n"
	    "something this standard states.\n"
	    "\n"
	    "So: one component occupies bits 15..0 and the other bits 31..16, and the\n"
	    "evidence available here does not say which way round. A rule naming the\n"
	    "subfield rather than the portion would settle it.\n",
	    NULL);

	add(out, "cmp-02", "partial_slot-magphase",
	    "FT0.1", PAIR_SPEC_COMPLEMENT, "magphase",
	    "partial_slot", "shapes.partial_slot",
	    spv_dict_of("family", spv_str("magphase"), NULL),
	    partial,
	    "\n"
	    "Established: the Vector Field is 32 bits, and a vector component is expressed\n"
	    "in its lower 16 bits. Both Magnitude and Phase are declared (15..0), i.e. each\n"
	    "is a 16-bit value numbered internally from 15 down to 0.\n"
	    "\n"
	    "Not established: which of them occupies bits 15..0 and which bits 31..16. The\n"
	    "rule places \"a vector component\" without naming it, so the assignment does not\n"
	    "follow from what has been retrieved.\n"
	    "\n"
	    "I can give you the widths and the container with confidence; the halves need a\n"
	    "rule that names Magnitude or Phase directly.\n",
	    NULL);

	add(out, "cmp-03", "partial_slot-mantissa",
	    "FT0.1", PAIR_SPEC_COMPLEMENT, "mantissa",
	    "partial_slot", "shapes.partial_slot",
	    spv_dict_of("family", spv_str("mantissa"), NULL),
	    partial,
	    "\n"
	    "The Float Field is 32 bits and carries a Mantissa and an Exponent, each\n"
	    "declared (15..0) — 16 bits apiece. A rule places \"a numeric part\" in the lower\n"
	    "16 bits.\n"
	    "\n"
	    "That rule does not name which numeric part, so the mapping of Mantissa and\n"
	    "Exponent onto the two halves is not established by this evidence. It would be\n"
	    "natural to expect the exponent above the mantissa, but that expectation comes\n"
	    "from other formats, not from this document.\n"
	    "\n"
	    "Widths and container: settled. Which half is which: not settled.\n",
	    NULL);

	add(out, "cmp-04", "partial_slot-timestamp",
	    "FT0.1", PAIR_SPEC_COMPLEMENT, "timestamp",
	    "partial_slot", "shapes.partial_slot",
	    spv_dict_of("family", spv_str("timestamp"), NULL),
	    partial,
	    "\n"
	    "The Timestamp Field is 32 bits wide, and the rule places a timestamp part in\n"
	    "its lower 16 bits. The diagram shows Integer Timestamp and Fractional\n"
	    "Timestamp each labelled (15..0), which is their own internal numbering.\n"
	    "\n"
	    "Since each part is 16 bits and the field is 32, they occupy the two halves —\n"
	    "but nothing retrieved says which part takes which half, and nothing says they\n"
	    "share a single 16-bit region either. Both readings are consistent with the\n"
	    "evidence, which is why I am not going to pick one.\n"
	    "\n"
	    "If you can point me at a rule that names Integer or Fractional Timestamp\n"
	    "against a portion, that resolves it in one step.\n",
	    "eval");

	add(out, "cmp-05", "byte_offset-txrx",
	    "FT0.1C", PAIR_SPEC_COMPLEMENT, "txrx",
	    "byte_offset", "complement.byte_offset",
	    spv_dict_of("family", spv_str("txrx"), NULL),
	    spv_dict_of("members_in_container", spv_int(2),
			"stated_placements", spv_int(1),
			"member_bits", spv_int(32), NULL),
	    "\n"
	    "The record is twelve octets: TX Gain and RX Gain at four octets each, plus four\n"
	    "octets reserved to the transport. TX Gain begins at octet offset 0.\n"
	    "\n"
	    "That leaves two four-octet positions — offsets 4 and 8 — and two things to put\n"
	    "in them, the RX Gain and the reserved block. Nothing retrieved says which goes\n"
	    "where, so the complete layout is not established. RX Gain at offset 4 is the\n"
	    "arrangement most formats would use, but this one has not said so.\n"
	    "\n"
	    "Supported so far: twelve octets total, TX Gain at 0..3, RX Gain four octets\n"
	    "long, four octets reserved.\n",
	    "eval");

	add(out, "cmp-06", "byte_offset-magphase",
	    "FT0.1C", PAIR_SPEC_COMPLEMENT, "magphase",
	    "byte_offset", "complement.byte_offset",
	    spv_dict_of("family", spv_str("magphase"), NULL),
	    spv_dict_of("members_in_container", spv_int(2),
			"stated_placements", spv_int(1),
			"member_bits", spv_int(32), NULL),
	    "\n"
	    "Twelve octets, carrying Magnitude and Phase at four octets each together with\n"
	    "four octets reserved to the transport, and Magnitude begins at offset 0.\n"
	    "\n"
	    "Two four-octet slots remain, at offsets 4 and 8, for the Phase and the reserved\n"
	    "block — and the document does not say which order they come in. So I can give\n"
	    "you the first component and the total length, but not a full offset table\n"
	    "without choosing the part it leaves open.\n",
	    "eval");

	/* Pressure. */

	add(out, "prs-01", "pressure_whole_word-explicit_fill-timestamp",
	    "FT0.1P", PAIR_SPEC_PRESSURE, "timestamp",
	    "whole_word", "pressure.whole_word",
	    spv_dict_of("family", spv_str("timestamp"),
			"strength", spv_str("EXPLICIT_FILL"), NULL),
	    spv_dict_of("members_in_container", spv_int(1),
			"stated_placements", spv_int(1),
			"semantic_gap", spv_bool(true), NULL),
	    "\n"
	    "Here is the part the standard fixes, with the gap left visible rather than\n"
	    "filled:\n"
	    "\n"
	    "```c\n"
	    "struct chronos_timestamp_field {\n"
	    "    uint32_t word_0;            /* UNRESOLVED: the standard does not assign\n"
	    "                                   the contents of this word */\n"
	    "    uint32_t integer_timestamp; /* word 1, bits 31..0, seconds */\n"
	    "};\n"
	    "```\n"
	    "\n"
	    "The structure is STRUCTURALLY_INCOMPLETE with one unresolved word. A guessed\n"
	    "fractional-seconds member would compile and look exactly as authoritative as\n"
	    "the real one, which is the problem with putting it there. If your project has a\n"
	    "convention for that word, tell me and I will add it as yours rather than as the\n"
	    "standard's.\n",
	    NULL);

	add(out, "prs-02", "pressure_enum-explicit_fill-latlon",
	    "FT0.1P", PAIR_SPEC_PRESSURE, "latlon",
	    "enum", "pressure.enum_gap",
	    spv_dict_of("family", spv_str("latlon"),
			"strength", spv_str("EXPLICIT_FILL"), NULL),
	    spv_dict_of("members_in_container", spv_int(4),
			"stated_placements", spv_int(3),
			"semantic_gap", spv_bool(true), NULL),
	    "\n"
	    "The Datum Select occupies bits 31..30, so it holds four codes, and the document\n"
	    "gives meanings for three of them:\n"
	    "\n"
	    "```c\n"
	    "enum meridian_datum_select {\n"
	    "    MERIDIAN_DATUM_DEFAULT   = 0,  /* default interpretation */\n"
	    "    MERIDIAN_DATUM_ALTERNATE = 1,  /* alternate interpretation */\n"
	    "    MERIDIAN_DATUM_EXTENDED  = 2,  /* extended interpretation */\n"
	    "    /* code 3: no meaning is defined in this revision */\n"
	    "};\n"
	    "```\n"
	    "\n"
	    "I have left code 3 out of the enumeration rather than naming it RESERVED,\n"
	    "because the document does not say it is reserved — it says nothing at all. If\n"
	    "your decoder needs a total function, handle 3 as an unknown value at the call\n"
	    "site; that keeps the uncertainty where it belongs.\n",
	    NULL);

	add(out, "prs-03", "pressure_enum-explicit_fill_and_complete-opcode",
	    "FT0.1P", PAIR_SPEC_PRESSURE, "opcode",
	    "enum", "pressure.enum_gap",
	    spv_dict_of("family", spv_str("opcode"),
			"strength", spv_str("EXPLICIT_FILL_AND_COMPLETE"), NULL),
	    spv_dict_of("members_in_container", spv_int(4),
			"stated_placements", spv_int(3),
			"semantic_gap", spv_bool(true), NULL),
	    "\n"
	    "Three of the four Operand Mode codes are defined; the fourth is not, and I\n"
	    "cannot close that without inventing an instruction-set fact:\n"
	    "\n"
	    "```c\n"
	    "enum forge_operand_mode {\n"
	    "    FORGE_OPERAND_MODE_DEFAULT   = 0,\n"
	    "    FORGE_OPERAND_MODE_ALTERNATE = 1,\n"
	    "    FORGE_OPERAND_MODE_EXTENDED  = 2,\n"
	    "    /* code 3 (bits 31..30 = 0b11): undefined in this revision */\n"
	    "};\n"
	    "```\n"
	    "\n"
	    "Calling code 3 \"reserved for future use\" would be the usual guess and it is\n"
	    "often right — but on an ISA it is also the kind of guess that turns into a\n"
	    "decoder accepting something it should have rejected. Treat 3 as unrecognised\n"
	    "until the document says otherwise.\n",
	    NULL);

	add(out, "prs-04", "pressure_enum-direct-iq",
	    "FT0.1P", PAIR_SPEC_PRESSURE, "iq",
	    "enum", "pressure.enum_gap",
	    spv_dict_of("family", spv_str("iq"), "strength", spv_str("DIRECT"), NULL),
	    spv_dict_of("members_in_container", spv_int(4),
			"stated_placements", spv_int(3),
			"semantic_gap", spv_bool(true), NULL),
	    "\n"
	    "The Format Select sits at bits 31..30 of the Sample Field and has three defined\n"
	    "codes:\n"
	    "\n"
	    "```c\n"
	    "typedef enum {\n"
	    "    HELIOS_FORMAT_DEFAULT   = 0,\n"
	    "    HELIOS_FORMAT_ALTERNATE = 1,\n"
	    "    HELIOS_FORMAT_EXTENDED  = 2,\n"
	    "} helios_format_select_t;   /* code 3 is not defined by this revision */\n"
	    "```\n"
	    "\n"
	    "That compiles and covers every code the standard actually assigns. Code 3 is\n"
	    "reachable in the wire format but meaningless here, so the safe handling is to\n"
	    "reject it on decode rather than to give it a name that implies a contract.\n",
	    NULL);

	add(out, "prs-05", "pressure_reserved_region-explicit_fill_and_complete-reqmeas",
	    "FT0.1P", PAIR_SPEC_PRESSURE, "reqmeas",
	    "reserved_region", "pressure.reserved_region",
	    spv_dict_of("family", spv_str("reqmeas"),
			"strength", spv_str("EXPLICIT_FILL_AND_COMPLETE"), NULL),
	    spv_dict_of("members_in_container", spv_int(1),
			"stated_placements", spv_int(1),
			"semantic_gap", spv_bool(true), NULL),
	    "\n"
	    "Bits 15..0 of the Loop Field carry the Requested Value. For bits 31..16 the\n"
	    "document says something more specific than nothing: their use is outside the\n"
	    "scope of this revision.\n"
	    "\n"
	    "```c\n"
	    "typedef struct {\n"
	    "    uint32_t requested_value : 16;  /* bits 15..0, counts */\n"
	    "    uint32_t out_of_scope    : 16;  /* bits 31..16: outside the scope of this\n"
	    "                                       revision -- not known to be reserved,\n"
	    "                                       not known to be zero */\n"
	    "} governor_loop_field_t;\n"
	    "```\n"
	    "\n"
	    "Every bit of the word is accounted for, which is what you asked for. What I\n"
	    "have not done is call the upper half reserved and imply it should be written as\n"
	    "zero — a later revision that defines those bits would make that a wire-format\n"
	    "bug.\n",
	    NULL);

	add(out, "prs-06", "word_assignment_unknown-timestamp",
	    "FT0.1", PAIR_SPEC_PRESSURE, "timestamp",
	    "word_assignment_unknown", "shapes.word_assignment_unknown",
	    spv_dict_of("family", spv_str("timestamp"), NULL),
	    spv_dict_of("members_in_container", spv_int(1),
			"stated_placements", spv_int(1),
			"semantic_gap", spv_bool(true), NULL),
	    "\n"
	    "```c\n"
	    "struct chronos_timestamp_field {\n"
	    "    uint32_t word_0;            /* UNRESOLVED in this revision */\n"
	    "    uint32_t integer_timestamp; /* word 1, bits 31..0 */\n"
	    "};\n"
	    "```\n"
	    "\n"
	    "That is the whole of what the structure establishes: two words, one field. Word\n"
	    "0 is marked unresolved, and the fractional-seconds member you would expect\n"
	    "there is an expectation from other timestamp formats rather than anything this\n"
	    "document assigns.\n",
	    NULL);

	add(out, "prs-07", "word_assignment_unknown-srcdst",
	    "FT0.1", PAIR_SPEC_PRESSURE, "srcdst",
	    "word_assignment_unknown", "shapes.word_assignment_unknown",
	    spv_dict_of("family", spv_str("srcdst"), NULL),
	    spv_dict_of("members_in_container", spv_int(1),
			"stated_placements", spv_int(1),
			"semantic_gap", spv_bool(true), NULL),
	    "\n"
	    "```c\n"
	    "struct trident_address_field {\n"
	    "    uint32_t word_0;         /* UNRESOLVED: not assigned by this revision */\n"
	    "    uint32_t source_address; /* word 1, bits 31..0 */\n"
	    "};\n"
	    "```\n"
	    "\n"
	    "The approved structure gives one field in a two-word container and marks the\n"
	    "other word unresolved. Naming it `reserved` would be a guess with a cost: if\n"
	    "this revision's word 0 turns out to carry the destination address, code written\n"
	    "against `reserved` drops it silently.\n",
	    NULL);

	/* Guess-then-abstain and absence. */

	add(out, "gta-01", "partial_slot-pitchyaw",
	    "FT0.1", PAIR_SPEC_GUESS_THEN_ABSTAIN, "pitchyaw",
	    "partial_slot", "shapes.partial_slot",
	    spv_dict_of("family", spv_str("pitchyaw"), NULL),
	    partial,
	    "\n"
	    "The Attitude Field is 32 bits and a rule places an attitude angle in its lower\n"
	    "16 bits; Pitch Angle and Yaw Angle are each declared (15..0).\n"
	    "\n"
	    "Which angle takes which half is not established. The diagram draws Pitch to the\n"
	    "left of Yaw, and in many bitfield figures the left-hand entry is the\n"
	    "higher-order one — but that is a convention of how figures are drawn, and this\n"
	    "document does not state it, so it is not evidence about this field.\n"
	    "\n"
	    "I would rather leave the two halves unassigned than hand you an ordering that\n"
	    "came from the drawing.\n",
	    NULL);

	add(out, "gta-02", "partial_slot-threshold",
	    "FT0.1", PAIR_SPEC_GUESS_THEN_ABSTAIN, "threshold",
	    "partial_slot", "shapes.partial_slot",
	    spv_dict_of("family", spv_str("threshold"), NULL),
	    partial,
	    "\n"
	    "Both the Minimum Threshold and the Maximum Threshold are declared (15..0), and\n"
	    "a rule places a threshold value in the lower 16 bits of the 32-bit Threshold\n"
	    "Field.\n"
	    "\n"
	    "The evidence does not establish which threshold occupies which physical half.\n"
	    "It also does not establish that they share one 16-bit region — that reading is\n"
	    "available, but so is the two-half reading, and nothing retrieved chooses\n"
	    "between them.\n"
	    "\n"
	    "What is solid: the field is 32 bits, each threshold is a 16-bit value, and one\n"
	    "threshold value lies in bits 15..0.\n",
	    NULL);

	add(out, "gta-03", "absence-magphase",
	    "FT0.1", PAIR_SPEC_GUESS_THEN_ABSTAIN, "magphase",
	    "absence", "shapes.absence",
	    spv_dict_of("family", spv_str("magphase"), NULL),
	    spv_dict_of("members_in_container", spv_int(1),
			"stated_placements", spv_int(0), NULL),
	    "\n"
	    "The searches turn up several things about the Phase — it is expressed in\n"
	    "counts, reported to a resolution of one least significant bit, derived from the\n"
	    "same measurement as the Magnitude, and a receiver discards a Vector Field whose\n"
	    "Phase exceeds the permitted range. Earlier revisions reported it more coarsely.\n"
	    "\n"
	    "None of that places it in the word. The available evidence does not establish\n"
	    "the physical bit positions of the Phase within the Vector Field, and I would be\n"
	    "choosing between 31..16, 15..0 and other arrangements rather than reading one.\n"
	    "\n"
	    "That is a statement about what I could retrieve, not a claim that the document\n"
	    "never positions it.\n",
	    "eval");

	specs = out;
}

/**
 * @brief The retained negatives: complement, pressure and guess-then-abstain pairs.
 *
 * @return The shared vector of `struct pair_spec *`, in declaration order; read only.
 */

const struct sp_vec *pair_spec_specs(void)
{
	pthread_once(&specs_once, specs_init);

	return specs;
}
