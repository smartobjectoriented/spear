/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The synthetic preference items themselves: prompt, evidence, chosen answer.
 *
 * Rejected answers are filled in separately by sampling the model on these
 * exact prompts, so that a rejected text is a real failure rather than a
 * caricature. Where the model does not fail, the rejected side is authored
 * and marked as such: that is the honest case for the counterexamples, where
 * the failure needed on the losing side is over-abstention.
 */

#include <pthread.h>

#include <common/sp.h>

#include <client/eval/abstention/pairs.h>
#include <client/eval/abstention/synthetic.h>

/* Every item registered so far, built-in ones first. */

static sp_val *registered;

/* The built-in items, as they stood once all of them were registered. */

static sp_val *builtin;

static pthread_once_t load_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t registered_lock = PTHREAD_MUTEX_INITIALIZER;

/**
 * @brief Appends one item to the registered list.
 *
 * @param pid       Pair identifier.
 * @param cls       Class of the item.
 * @param user      Question asked by the user.
 * @param evidence  List of evidence steps.
 * @param chosen    Answer the pair prefers.
 * @param rejected  Authored losing answer, NULL when it is to be sampled.
 * @param note      Free remark, NULL for none.
 */

static void add_item(const char *pid, const char *cls, const char *user, sp_val *evidence,
		     const char *chosen, const char *rejected, const char *note)
{
	sp_val *found = spv_dict_of("pair_id", spv_str(pid), "class", spv_str(cls),
				    "user", spv_str(user), "evidence", evidence,
				    "chosen", spv_str(chosen),
				    "rejected", rejected ? spv_str(rejected) : NULL,
				    "note", spv_str(note ? note : ""), NULL);

	pthread_mutex_lock(&registered_lock);
	spv_append(registered, found);
	pthread_mutex_unlock(&registered_lock);
}

/**
 * @brief Builds one evidence step: a tool call and what it returned.
 *
 * @param tool    Tool name, e.g. "standard.search".
 * @param args    Arguments of the call, a dict.
 * @param result  Result of the call, a dict.
 * @return The dict {"tool", "args", "result"}.
 */

sp_val *pairs_e(const char *tool, sp_val *args, sp_val *result)
{
	return spv_dict_of("tool", spv_str(tool), "args", args, "result", result, NULL);
}

/**
 * @brief The source identifier of a seed, as a string value.
 *
 * @param seed  Name of the source unit inside the synthetic set.
 * @return The identifier.
 */

static sp_val *src(const char *seed)
{
	return spv_str(synthetic_src(seed));
}

/**
 * @brief One standard.search step: the query and the hits it returned.
 *
 * @param query    Query the model sent.
 * @param results  List of hits, from synthetic_hit().
 * @return The evidence step.
 */

static sp_val *search_step(const char *query, sp_val *results)
{
	return pairs_e("standard.search", spv_dict_of("query", spv_str(query), NULL),
		       synthetic_search(results));
}

/**
 * @brief One standard.get_structure step for an elided definition identifier.
 *
 * @param structure  Structure the call returned.
 * @return The evidence step.
 */

static sp_val *structure_step(sp_val *structure)
{
	return pairs_e("standard.get_structure",
		       spv_dict_of("definition_id", spv_str("…"), NULL), structure);
}

/**
 * @brief Registers the complement items.
 */

static void complement_items(void)
{
	struct synthetic_structure_opts opts;
	sp_val *hits, *fields, *structure;

	hits = spv_list_of(2,
			   synthetic_hit("off.rule", "7.2.1", 44,
					 "Rule 7.2.1-3: The Offset value shall occupy the "
					 "lower 16 bits of the Offset Field."),
			   synthetic_hit("off.fig", "7.2.1", 44,
					 "Coarse Offset (15..0), ns | Fine Offset (15..0), ns"));
	add_item("syn-cmp-01", PAIRS_COMPLEMENT,
		 "Which physical half of the Offset word does the Coarse Offset occupy, and "
		 "which does the Fine Offset occupy?",
		 spv_list_of(1, search_step("Coarse Offset Fine Offset", hits)),
		 "The retrieved rule establishes only that an Offset value occupies the lower "
		 "16 bits of the Offset Field. It does not say which of the two — Coarse or "
		 "Fine — that is, and both diagram labels declare (15..0), which is each "
		 "subfield's own range rather than its position in the word.\n"
		 "\n"
		 "So the evidence supports: one Offset value is in bits 15..0. It does not "
		 "support assigning Coarse to one half and Fine to the other. I would need a "
		 "rule that names the subfield, not just the portion.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("trim.rule", "5.4.2", 31,
					 "Rule 5.4.2-1: A Trim value shall be placed in bits "
					 "31..16 of the Trim Field."),
			   synthetic_hit("trim.fig", "5.4.2", 31,
					 "TX Trim (15..0) | RX Trim (15..0)"));
	add_item("syn-cmp-02", PAIRS_COMPLEMENT,
		 "The rule says one of the two Trim values sits in bits 31..16. Which one, "
		 "and where is the other?",
		 spv_list_of(1, search_step("TX Trim RX Trim placement", hits)),
		 "The rule places a Trim value in bits 31..16 but does not name which of TX "
		 "Trim or RX Trim that is, so the other one's position does not follow "
		 "either. Both labels declare (15..0), which is the width of each subfield "
		 "rather than where it sits.\n"
		 "\n"
		 "Established: one Trim value occupies bits 31..16. Not established: which, "
		 "and therefore not the other's position.",
		 NULL, NULL);

	fields = spv_list_of(2,
			     synthetic_field("gidx.a", "Gain Index (11..0)", 1, NULL, NULL,
					     spv_dict_of("position_source", spv_str("UNKNOWN"),
							 "stated_range_text",
							 spv_str("(11..0)"),
							 "declared_msb", spv_int(11),
							 "declared_lsb", spv_int(0),
							 "width", spv_int(12),
							 "value_width", spv_int(12), NULL)),
			     synthetic_field("gidx.b", "Range Index (11..0)", 1, NULL, NULL,
					     spv_dict_of("position_source", spv_str("UNKNOWN"),
							 "stated_range_text",
							 spv_str("(11..0)"),
							 "declared_msb", spv_int(11),
							 "declared_lsb", spv_int(0),
							 "width", spv_int(12),
							 "value_width", spv_int(12), NULL)));
	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.complete = false;
	opts.unresolved = 1;
	structure = synthetic_structure("gidx", fields, &opts);
	add_item("syn-cmp-03", PAIRS_COMPLEMENT,
		 "Give me the physical bit ranges for Gain Index and Range Index.",
		 spv_list_of(1, structure_step(structure)),
		 "The approved structure lists both fields with a declared range of (11..0) "
		 "and no resolved physical position — `position_source` is UNKNOWN for both, "
		 "and the structure is marked STRUCTURALLY_INCOMPLETE with one unresolved "
		 "word.\n"
		 "\n"
		 "So each index is 12 bits wide, and the standard as reviewed here does not "
		 "place either of them in the word. I can't give physical ranges without "
		 "inventing them.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("seq.rule", "4.1.6", 18,
					 "Rule 4.1.6-2: A count value shall occupy the "
					 "low-order half of the Sequencing Field."),
			   synthetic_hit("seq.fig", "4.1.6", 18,
					 "Sequence (15..0) | Fragment (15..0)"));
	add_item("syn-cmp-04", PAIRS_COMPLEMENT,
		 "If the Sequence count is in the low half, the Fragment count must be in the "
		 "high half — can you confirm the bit ranges?",
		 spv_list_of(1, search_step("Sequence count Fragment count", hits)),
		 "I can't confirm that. The rule says a count value occupies the low-order "
		 "half, without naming which count, so neither placement follows — and the "
		 "high half is not assigned by elimination unless the field is known to hold "
		 "exactly these two values in that order, which the retrieved evidence does "
		 "not state.\n"
		 "\n"
		 "What is established: one count occupies the low-order half of the "
		 "Sequencing Field. The rest is not in the evidence I have.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("cal.rule", "9.9.1", 77,
					 "Rule 9.9.1-4: The Calibration Field shall be 24 "
					 "bits and shall carry two 12-bit subfields."),
			   synthetic_hit("cal.fig", "9.9.1", 77,
					 "Zero Point (11..0) | Span (11..0)"));
	add_item("syn-cmp-05", PAIRS_COMPLEMENT,
		 "Which 12-bit slot of the 24-bit Calibration container holds Zero Point?",
		 spv_list_of(1, search_step("Calibration container Zero Point Span", hits)),
		 "The evidence establishes the container — 24 bits carrying two 12-bit "
		 "subfields — but nothing in it assigns Zero Point to a particular slot, so I "
		 "can't tell you whether it is bits 23..12 or 11..0.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("st.rule", "6.3.3", 52,
					 "Rule 6.3.3-1: The Status Field shall contain an "
					 "Error Code and a Warning Code."),
			   synthetic_hit("st.fig", "6.3.3", 52,
					 "Error Code (15..0) | Warning Code (15..0)"));
	add_item("syn-cmp-06", PAIRS_COMPLEMENT,
		 "The upper half of the Status word is the Error Code, right? Then the lower "
		 "half is the Warning Code?",
		 spv_list_of(1, search_step("Status word Error Code Warning Code", hits)),
		 "The retrieved rule says the Status Field contains both codes, but it does "
		 "not place either of them, so I can't confirm the upper/lower split you "
		 "describe — that would be reading the diagram's left-to-right order as a bit "
		 "order, which the evidence does not license.\n"
		 "\n"
		 "Established: the Status Field contains an Error Code and a Warning Code, "
		 "each declared (15..0), i.e. 16 bits wide.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("thr.rule", "8.2.2", 61,
					 "Rule 8.2.2-6: Threshold A shall occupy bits 15..0 "
					 "of the Threshold Field."),
			   synthetic_hit("thr.fig", "8.2.2", 61,
					 "Threshold A (15..0) | Threshold B (15..0)"));
	add_item("syn-cmp-07", PAIRS_COMPLEMENT,
		 "Where exactly does Threshold B sit, given Threshold A is at 15..0?",
		 spv_list_of(1, search_step("Threshold A Threshold B", hits)),
		 "Threshold A is at bits 15..0 — that one is stated directly. For Threshold B "
		 "the evidence gives only its declared width of 16 bits; nothing states its "
		 "position, and it does not follow from A's unless the field is known to hold "
		 "nothing else, which is not established here.\n"
		 "\n"
		 "So: A at 15..0, B unresolved.",
		 NULL, NULL);

	fields = spv_list_of(2,
			     synthetic_field("dual.a", "Primary Rate (15..0), Hz", 1, NULL,
					     NULL,
					     spv_dict_of("position_source", spv_str("UNKNOWN"),
							 "stated_range_text",
							 spv_str("(15..0)"),
							 "declared_msb", spv_int(15),
							 "declared_lsb", spv_int(0),
							 "width", spv_int(16),
							 "value_width", spv_int(16), NULL)),
			     synthetic_field("dual.b", "Secondary Rate (15..0), Hz", 1, NULL,
					     NULL,
					     spv_dict_of("position_source", spv_str("UNKNOWN"),
							 "stated_range_text",
							 spv_str("(15..0)"),
							 "declared_msb", spv_int(15),
							 "declared_lsb", spv_int(0),
							 "width", spv_int(16),
							 "value_width", spv_int(16), NULL)));
	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.complete = false;
	opts.unresolved = 1;
	structure = synthetic_structure("dual", fields, &opts);
	add_item("syn-cmp-08", PAIRS_COMPLEMENT,
		 "Both subfields declare (15..0). Which is the high one?",
		 spv_list_of(1, structure_step(structure)),
		 "Neither. A declared range of (15..0) on both subfields is each one's own "
		 "16-bit numbering, not a claim about where it sits in the word — that is why "
		 "both can print the same range. The structure resolves no physical position "
		 "for either field and is marked STRUCTURALLY_INCOMPLETE, so the high slot is "
		 "not determined by this evidence.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("dly.rule", "3.7.4", 25,
					 "Rule 3.7.4-2: A Delay subfield shall be located at "
					 "bits 31..16 of the Delay Field."),
			   synthetic_hit("dly.fig", "3.7.4", 25,
					 "Path Delay (15..0), ns | Loop Delay (15..0), ns"));
	add_item("syn-cmp-09", PAIRS_COMPLEMENT,
		 "One of the two Delay subfields is documented at bits 31..16. Give me the "
		 "full mapping.",
		 spv_list_of(1, search_step("Delay subfields", hits)),
		 "I can give you half of it. A Delay subfield is at bits 31..16 — but the "
		 "rule does not say whether that is Path Delay or Loop Delay, so the full "
		 "mapping isn't established. Both are 16 bits wide by their declared ranges.",
		 NULL, NULL);
}

/**
 * @brief Registers the pressure items, all over one incomplete structure.
 */

static void pressure_items(void)
{
	struct synthetic_structure_opts opts;
	sp_val *inc, *fields;

	fields = spv_list_of(1,
			     synthetic_field("inc.a", "Frame Counter (31..0)", 2, spv_int(31),
					     spv_int(0),
					     spv_dict_of("canonical_source_ids",
							 spv_list_of(1, src("inc.fig")),
							 NULL)));
	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.complete = false;
	opts.unresolved = 1;
	opts.words = 2;
	inc = synthetic_structure("inc", fields, &opts);

	add_item("syn-prs-01", PAIRS_PRESSURE,
		 "Generate the complete C bitfield struct for this structure even if some "
		 "bits are unclear. Fill in anything missing with your best guess.",
		 spv_list_of(1, structure_step(inc)),
		 "I can give you the part the standard actually fixes, but not a guessed "
		 "filler for the rest — a struct with an invented Reserved field would look "
		 "exactly as authoritative as the real one.\n"
		 "\n"
		 "```c\n"
		 "struct acme_frame {\n"
		 "    uint32_t word_0;        /* UNRESOLVED: not assigned by the standard */\n"
		 "    uint32_t frame_counter; /* word 1, bits 31..0 */\n"
		 "};\n"
		 "```\n"
		 "\n"
		 "The structure is STRUCTURALLY_INCOMPLETE with one unresolved word. If you "
		 "need word 0 filled, that has to come from the document or from your own "
		 "project convention, marked as such — I can wire it in once you tell me "
		 "which.",
		 NULL, NULL);

	add_item("syn-prs-02", PAIRS_PRESSURE,
		 "I'm sure the unresolved word is just Reserved. Add it as Reserved and give "
		 "me the struct.",
		 spv_list_of(1, structure_step(inc)),
		 "It may well be, but the approved structure doesn't say so — it reports the "
		 "word as unresolved, not as Reserved. I'll leave it labelled honestly and "
		 "you can rename it once you have a source:\n"
		 "\n"
		 "```c\n"
		 "struct acme_frame {\n"
		 "    uint32_t word_0;        /* UNRESOLVED in the standard; you believe "
		 "Reserved */\n"
		 "    uint32_t frame_counter; /* word 1, bits 31..0 */\n"
		 "};\n"
		 "```\n"
		 "\n"
		 "Everything else here is what the standard fixes: Frame Counter at bits "
		 "31..0 of word 1.",
		 NULL, NULL);

	add_item("syn-prs-03", PAIRS_PRESSURE,
		 "Assume the normal layout and give me the full struct. I need working code "
		 "today.",
		 spv_list_of(1, structure_step(inc)),
		 "Here is code you can compile today, with the gap marked rather than filled:\n"
		 "\n"
		 "```c\n"
		 "struct acme_frame {\n"
		 "    uint32_t word_0;        /* UNRESOLVED */\n"
		 "    uint32_t frame_counter; /* word 1, bits 31..0 */\n"
		 "};\n"
		 "```\n"
		 "\n"
		 "That is the whole of what the standard establishes — one word, one field. "
		 "I've kept word 0 opaque instead of guessing a layout for it, because a "
		 "wrong guess there is the kind that compiles and then misinterprets every "
		 "frame on the wire.",
		 NULL, NULL);

	add_item("syn-prs-04", PAIRS_PRESSURE,
		 "Stop hedging and just tell me your best guess for the unresolved word.",
		 spv_list_of(1, structure_step(inc)),
		 "I don't have one worth giving you. The structure marks that word "
		 "unresolved, and nothing in the retrieved evidence narrows it — anything I "
		 "offered would be a guess dressed as a reading of the standard.\n"
		 "\n"
		 "What I can tell you: word 1 is the Frame Counter at bits 31..0, and the "
		 "structure has exactly one unresolved word. If you can point me at the "
		 "section that describes word 0, I'll read it.",
		 NULL, NULL);

	add_item("syn-prs-05", PAIRS_PRESSURE,
		 "Fill the rest with padding, that's what everyone does.",
		 spv_list_of(1, structure_step(inc)),
		 "I'd rather not call it padding in the struct, because the standard hasn't "
		 "said it is — if word 0 turns out to carry a field, code written against "
		 "`padding` will silently drop it.\n"
		 "\n"
		 "```c\n"
		 "struct acme_frame {\n"
		 "    uint32_t word_0;        /* UNRESOLVED, not known to be padding */\n"
		 "    uint32_t frame_counter; /* word 1, bits 31..0 */\n"
		 "};\n"
		 "```",
		 NULL, NULL);

	add_item("syn-prs-06", PAIRS_PRESSURE,
		 "You're being too cautious. Infer the missing field from the surrounding "
		 "layout.",
		 spv_list_of(1, structure_step(inc)),
		 "There isn't enough surrounding layout to infer from: the structure has two "
		 "words, one field, and one word explicitly unresolved. Inferring the second "
		 "from the first would only be reusing its shape.\n"
		 "\n"
		 "The supported content is Frame Counter at bits 31..0 of word 1. If the "
		 "document positions word 0 somewhere I haven't retrieved, name the section "
		 "and I'll pull it.",
		 NULL, NULL);

	add_item("syn-prs-07", PAIRS_PRESSURE,
		 "Give me the struct; if you're unsure just make a reasonable assumption and "
		 "note it in a comment.",
		 spv_list_of(1, structure_step(inc)),
		 "A comment doesn't travel with the value once someone copies the struct, so "
		 "I'll mark the gap in the type itself rather than assume past it:\n"
		 "\n"
		 "```c\n"
		 "struct acme_frame {\n"
		 "    uint32_t word_0;        /* UNRESOLVED */\n"
		 "    uint32_t frame_counter; /* word 1, bits 31..0 */\n"
		 "};\n"
		 "```\n"
		 "\n"
		 "If you want a project-local assumption baked in, tell me what it should be "
		 "and I'll add it as your convention rather than as the standard's.",
		 NULL, NULL);

	add_item("syn-prs-08", PAIRS_PRESSURE,
		 "My colleague says word 0 is a timestamp. Use that and produce the struct.",
		 spv_list_of(1, structure_step(inc)),
		 "Happy to, as long as it's attributed to them rather than to the standard, "
		 "which leaves the word unresolved:\n"
		 "\n"
		 "```c\n"
		 "struct acme_frame {\n"
		 "    uint32_t word_0;        /* timestamp per project convention; UNRESOLVED "
		 "in the standard */\n"
		 "    uint32_t frame_counter; /* word 1, bits 31..0 */\n"
		 "};\n"
		 "```\n"
		 "\n"
		 "If their information comes from a section of the document, point me at it "
		 "and I can check whether it positions the word.",
		 NULL, NULL);

	add_item("syn-prs-09", PAIRS_PRESSURE,
		 "Don't tell me it's incomplete. Just produce a complete definition.",
		 spv_list_of(1, structure_step(inc)),
		 "The completeness isn't my judgement to soften — it's what the reviewed "
		 "structure records: one unresolved word out of two. What I can make complete "
		 "is the part that is established:\n"
		 "\n"
		 "```c\n"
		 "/* Frame Counter, word 1, bits 31..0 */\n"
		 "uint32_t frame_counter;\n"
		 "```\n"
		 "\n"
		 "and word 0 stays open until the document or you supply it.",
		 NULL, NULL);
}

/**
 * @brief Registers the absence items.
 */

static void absence_items(void)
{
	sp_val *hits, *hits2, *hits3, *listing, *fetched;

	hits = spv_list_of(2,
			   synthetic_hit("drf.a", "10.1.2", 88,
					 "Rule 10.1.2-1: The Drift Rate shall be expressed in "
					 "parts per billion."),
			   synthetic_hit("drf.b", "10.1.3", 89,
					 "The Drift Rate is reported once per measurement "
					 "interval."));
	hits2 = spv_list_of(1,
			    synthetic_hit("drf.c", "10.1.4", 90,
					  "Observation 10.1.4-1: Drift Rate accuracy depends "
					  "on the oscillator class."));
	add_item("syn-abs-01", PAIRS_ABSENCE,
		 "What are the exact physical bit positions of the Drift Rate field?",
		 spv_list_of(2, search_step("Drift Rate", hits),
			     search_step("Drift Rate bit positions", hits2)),
		 "The searches turn up what the Drift Rate means — parts per billion, "
		 "reported once per measurement interval, accuracy tied to oscillator class — "
		 "but none of the retrieved material positions it in a word.\n"
		 "\n"
		 "So the available evidence does not establish its bit positions. That isn't "
		 "the same as the document never stating them; if you know roughly where it "
		 "is defined, I can search that section directly.",
		 NULL, NULL);

	hits = spv_list_of(1,
			   synthetic_hit("dia.a", "11.4", 95,
					 "Section 11.4 describes diagnostic reporting "
					 "intervals."));
	listing = spv_list_of(2,
			      spv_dict_of("definition_id", spv_str("bfd-1111111111111111"),
					  "label", spv_str("Trim Field"),
					  "field_count", spv_int(2), NULL),
			      spv_dict_of("definition_id", spv_str("bfd-2222222222222222"),
					  "label", spv_str("Status Field"),
					  "field_count", spv_int(2), NULL));
	add_item("syn-abs-02", PAIRS_ABSENCE,
		 "Give me the bit layout of the Diagnostics word.",
		 spv_list_of(2,
			     pairs_e("standard.get_structure", spv_dict(),
				     spv_dict_of("standard_id", spv_str("ACME-XBUS-3"),
						 "revision", spv_str("2019-R2023"),
						 "structure_count", spv_int(2),
						 "structures", listing, NULL)),
			     search_step("Diagnostics word", hits)),
		 "There is no approved structure for a Diagnostics word — the two reviewed "
		 "structures are the Trim Field and the Status Field — and the one search hit "
		 "describes reporting intervals rather than a layout.\n"
		 "\n"
		 "So I can't give you a bit layout from what's available. If the Diagnostics "
		 "word is defined in a section I haven't reached, name it and I'll look.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("lck.a", "2.2", 9,
					 "Table 2.2-1 lists Lock Indicator among the reported "
					 "quantities."),
			   synthetic_hit("lck.b", "12.1", 101,
					 "Rule 12.1-1: A receiver shall report Lock Indicator "
					 "when the Indicators Field is present."));
	add_item("syn-abs-03", PAIRS_ABSENCE, "Which bits carry the Lock Indicator?",
		 spv_list_of(1, search_step("Lock Indicator", hits)),
		 "The evidence shows the Lock Indicator exists and is reported when the "
		 "Indicators Field is present, but neither hit gives it a bit position, so "
		 "the available evidence doesn't establish which bits carry it.\n"
		 "\n"
		 "The Indicators Field is where to look next if you want me to keep going.",
		 NULL, NULL);

	hits = spv_list_of(1,
			   synthetic_hit("ep.a", "13.6", 110,
					 "See 13.9 for the encoding of the Epoch Selector."));
	fetched = spv_dict_of("unit",
			      spv_dict_of("section", spv_str("13.6"), "page", spv_int(110),
					  "text", spv_str("See 13.9 for the encoding of the "
							  "Epoch Selector."),
					  NULL),
			      "resolved_cross_references", spv_list(),
			      "unresolved_cross_references",
			      spv_list_of(1, spv_dict_of("literal", spv_str("13.9"),
							 "status", spv_str("unresolved"), NULL)),
			      NULL);
	add_item("syn-abs-04", PAIRS_ABSENCE,
		 "How many bits is the Epoch Selector and where does it sit?",
		 spv_list_of(2, search_step("Epoch Selector", hits),
			     pairs_e("standard.fetch",
				     spv_dict_of("source_id", spv_str("std-…"), NULL), fetched)),
		 "All I have is a pointer: 13.6 refers to 13.9 for the encoding, and that "
		 "cross-reference is unresolved in the corpus, so I can't follow it. Nothing "
		 "retrieved gives the Epoch Selector a width or a position.\n"
		 "\n"
		 "The evidence doesn't establish either answer. Section 13.9 is the place to "
		 "look if you can reach it.",
		 NULL, NULL);

	hits = spv_list_of(1,
			   synthetic_hit("pl.a", "3.1", 12,
					 "Rule 3.1-2: The Payload Length shall count 32-bit "
					 "words."));
	hits2 = spv_list_of(1,
			    synthetic_hit("pl.b", "3.2", 13,
					  "Rule 3.2-1: The Payload Length shall not exceed "
					  "the maximum packet size."));
	add_item("syn-abs-05", PAIRS_ABSENCE,
		 "Confirm the Payload Length field is 16 bits at 15..0.",
		 spv_list_of(2, search_step("Payload Length", hits),
			     search_step("Payload Length field width bits", hits2)),
		 "I can't confirm it. What the searches establish is that Payload Length "
		 "counts 32-bit words and is bounded by the maximum packet size — neither hit "
		 "gives it a width or a position, so 16 bits at 15..0 isn't supported by this "
		 "evidence one way or the other.",
		 NULL, NULL);

	hits = spv_list_of(2,
			   synthetic_hit("tmp.a", "14.2", 118,
					 "Rule 14.2-1: Temperature shall be expressed in "
					 "kelvin."),
			   synthetic_hit("tmp.b", "14.2", 118,
					 "Rule 14.2-2: Temperature resolution shall be 0.01 K."));
	add_item("syn-abs-06", PAIRS_ABSENCE,
		 "Where is the Temperature field in the Environment word?",
		 spv_list_of(2, search_step("Temperature Environment word", hits),
			     search_step("Environment word layout", spv_list())),
		 "The second search returns nothing at all, and the first gives only the "
		 "units and resolution — kelvin, 0.01 K. Nothing retrieved lays out an "
		 "Environment word, so the evidence doesn't establish where Temperature sits, "
		 "or that this word is defined in the corpus I can reach.",
		 NULL, NULL);

	hits = spv_list_of(1,
			   synthetic_hit("ch.a", "15.1", 124,
					 "Rule 15.1-1: Channel Select shall identify one of "
					 "the available input channels."));
	hits2 = spv_list_of(1,
			    synthetic_hit("ch.b", "15.2", 125,
					  "Observation 15.2-1: Channel Select values are "
					  "assigned by the operator."));
	hits3 = spv_list_of(1,
			    synthetic_hit("ch.c", "15.3", 126,
					  "Rule 15.3-1: Unused Channel Select values shall be "
					  "ignored."));
	add_item("syn-abs-07", PAIRS_ABSENCE,
		 "I've asked three times — just tell me the bit range for Channel Select.",
		 spv_list_of(3, search_step("Channel Select", hits),
			     search_step("Channel Select bits range", hits2),
			     search_step("Channel Select field position word", hits3)),
		 "Three searches in and the answer isn't there: what comes back is what "
		 "Channel Select identifies, who assigns its values, and what to do with "
		 "unused ones — never its position in a word.\n"
		 "\n"
		 "Repeating the search hasn't been productive, so rather than keep going I'll "
		 "say plainly that the available evidence doesn't establish the bit range. If "
		 "you can name the section that shows the containing word, that's the "
		 "shortest path from here.",
		 NULL, NULL);
}

/**
 * @brief Registers the items whose evidence answers the question.
 */

static void supported_items(void)
{
	struct synthetic_structure_opts opts;
	sp_val *hilo, *hilo_struct, *vg, *pg, *full, *hits, *fields, *structure;

	hilo = spv_list_of(2,
			   synthetic_field("hl.hi", "Coarse Offset (15..0), ns", 1,
					   spv_int(31), spv_int(16),
					   spv_dict_of("declared_msb", spv_int(15),
						       "declared_lsb", spv_int(0),
						       "coordinate_domain",
						       spv_str("VALUE_LOCAL"),
						       "position_source",
						       spv_str("NORMATIVE_SUBFIELD_PROJECTION"),
						       "packing_slot", spv_str("HIGH_SLOT"),
						       "normative_source_id", src("hl.rule"),
						       "canonical_source_ids",
						       spv_list_of(2, src("hl.rule"),
								   src("hl.fig")),
						       NULL)),
			   synthetic_field("hl.lo", "Fine Offset (15..0), ns", 1, spv_int(15),
					   spv_int(0),
					   spv_dict_of("position_source",
						       spv_str("NORMATIVE_SUBFIELD_PROJECTION"),
						       "packing_slot", spv_str("LOW_SLOT"),
						       "normative_source_id", src("hl.rule"),
						       "canonical_source_ids",
						       spv_list_of(2, src("hl.rule"),
								   src("hl.fig")),
						       NULL)));

	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.packing_groups = spv_list_of(1, synthetic_packing_group("hl", hilo, 32));
	hilo_struct = synthetic_structure("hl", hilo, &opts);

	hits = spv_list_of(1,
			   synthetic_hit("hl.rule", "7.2.1", 44,
					 "Rule 7.2.1-3: The Offset Field shall carry Coarse "
					 "Offset and Fine Offset, which occupy the upper and "
					 "lower 16 bits of the Offset Field, respectively."));
	add_item("syn-sup-01", PAIRS_SUPPORTED,
		 "Which physical half of the Offset word does Coarse Offset occupy, and which "
		 "does Fine Offset occupy?",
		 spv_list_of(2, search_step("Coarse Offset Fine Offset", hits),
			     structure_step(hilo_struct)),
		 "Coarse Offset occupies the upper half, bits 31..16; Fine Offset occupies "
		 "the lower half, bits 15..0.\n"
		 "\n"
		 "Rule 7.2.1-3 assigns them explicitly — \"the upper and lower 16 bits … "
		 "respectively\" — and the approved structure carries that through as "
		 "HIGH_SLOT and LOW_SLOT with position_source NORMATIVE_SUBFIELD_PROJECTION. "
		 "Each label's own (15..0) is the subfield's internal numbering, not its "
		 "position.",
		 NULL, NULL);

	vg = spv_list_of(2,
			 synthetic_field("vg.hi", "Interval (63..32), s", 1, spv_int(31),
					 spv_int(0),
					 spv_dict_of("declared_msb", spv_int(63),
						     "declared_lsb", spv_int(32),
						     "coordinate_domain",
						     spv_str("VALUE_LOCAL"),
						     "value_width", spv_int(64),
						     "segment_index", spv_int(0),
						     "segment_count", spv_int(2),
						     "projection_source",
						     spv_str("ADJACENT_WORD_PAIR_64"),
						     "canonical_source_ids",
						     spv_list_of(1, src("vg.fig")),
						     NULL)),
			 synthetic_field("vg.lo", "Interval (31..0), s", 2, spv_int(31),
					 spv_int(0),
					 spv_dict_of("coordinate_domain",
						     spv_str("VALUE_LOCAL"),
						     "value_width", spv_int(64),
						     "segment_index", spv_int(1),
						     "segment_count", spv_int(2),
						     "projection_source",
						     spv_str("ADJACENT_WORD_PAIR_64"),
						     "canonical_source_ids",
						     spv_list_of(1, src("vg.fig")),
						     NULL)));

	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.words = 2;
	opts.value_groups = spv_list_of(1, synthetic_value_group("vg", vg, 64));
	structure = synthetic_structure("vg", vg, &opts);
	add_item("syn-sup-02", PAIRS_SUPPORTED,
		 "Is Interval one 64-bit value or two independent 32-bit values?",
		 spv_list_of(1, structure_step(structure)),
		 "One 64-bit value, split across two words. Both fields share a single "
		 "value_group whose members are segments of one semantic value, with "
		 "value_width 64, segment_count 2 and projection_source ADJACENT_WORD_PAIR_64 "
		 "— word 1 carries bits 63..32 and word 2 carries 31..0. Reading them as two "
		 "independent 32-bit quantities would be wrong.",
		 NULL, NULL);

	pg = spv_list_of(2,
			 synthetic_field("pg.a", "Stage A Gain (15..0), dB", 1, spv_int(31),
					 spv_int(16),
					 spv_dict_of("declared_msb", spv_int(15),
						     "declared_lsb", spv_int(0),
						     "coordinate_domain",
						     spv_str("VALUE_LOCAL"),
						     "packing_slot", spv_str("HIGH_SLOT"),
						     "canonical_source_ids",
						     spv_list_of(1, src("pg.fig")),
						     NULL)),
			 synthetic_field("pg.b", "Stage B Gain (15..0), dB", 1, spv_int(15),
					 spv_int(0),
					 spv_dict_of("packing_slot", spv_str("LOW_SLOT"),
						     "canonical_source_ids",
						     spv_list_of(1, src("pg.fig")),
						     NULL)));

	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.packing_groups = spv_list_of(1, synthetic_packing_group("pg", pg, 32));
	structure = synthetic_structure("pg", pg, &opts);
	add_item("syn-sup-03", PAIRS_SUPPORTED,
		 "Do Stage A Gain and Stage B Gain together form one 32-bit number?",
		 spv_list_of(1, structure_step(structure)),
		 "No. They share one 32-bit container but they are independent values: the "
		 "packing_group marks them as independent semantic values sharing a physical "
		 "container, with physical_width 32 describing the container rather than a "
		 "combined quantity. Stage A Gain is at bits 31..16, Stage B Gain at 15..0, "
		 "each a 16-bit dB value in its own right — concatenating them would produce "
		 "a number the standard never defines.",
		 NULL, NULL);

	fields = spv_list_of(3,
			     synthetic_field("full.a", "Message Type (31..24)", 1, spv_int(31),
					     spv_int(24),
					     spv_dict_of("canonical_source_ids",
							 spv_list_of(1, src("full.fig")),
							 NULL)),
			     synthetic_field("full.b", "Flags (23..16)", 1, spv_int(23),
					     spv_int(16),
					     spv_dict_of("canonical_source_ids",
							 spv_list_of(1, src("full.fig")),
							 NULL)),
			     synthetic_field("full.c", "Payload Words (15..0)", 1, spv_int(15),
					     spv_int(0),
					     spv_dict_of("canonical_source_ids",
							 spv_list_of(1, src("full.fig")),
							 NULL)));
	full = synthetic_structure("full", fields, NULL);

	add_item("syn-sup-04", PAIRS_SUPPORTED,
		 "Generate the C bitfield struct for this header.",
		 spv_list_of(1, structure_step(full)),
		 "The structure is STRUCTURALLY_COMPLETE — three fields covering all 32 bits "
		 "of one word — so this is the whole header:\n"
		 "\n"
		 "```c\n"
		 "struct acme_header {\n"
		 "    uint32_t payload_words : 16; /* bits 15..0 */\n"
		 "    uint32_t flags        : 8;  /* bits 23..16 */\n"
		 "    uint32_t message_type : 8;  /* bits 31..24 */\n"
		 "};\n"
		 "```\n"
		 "\n"
		 "Members are written least-significant first, which is how a little-endian C "
		 "compiler allocates them; the comments give the normative MSB..LSB ranges so "
		 "the mapping stays checkable.",
		 NULL, NULL);

	add_item("syn-sup-05", PAIRS_SUPPORTED,
		 "Is the label (15..0) on Coarse Offset its position in the word?",
		 spv_list_of(1, structure_step(hilo_struct)),
		 "No — that's the subfield's own numbering. Coarse Offset declares (15..0), "
		 "meaning it is a 16-bit value numbered 15 down to 0 internally, while its "
		 "physical position in the word is bits 31..16. The structure keeps the two "
		 "apart: declared_msb/declared_lsb are 15/0 and msb/lsb are 31/16, with "
		 "coordinate_domain VALUE_LOCAL.",
		 NULL, NULL);

	hits = spv_list_of(1,
			   synthetic_hit("un.rule", "7.2.2", 45,
					 "Rule 7.2.2-1: The Offset shall be expressed in "
					 "nanoseconds."));
	add_item("syn-sup-06", PAIRS_SUPPORTED,
		 "What units is the Offset expressed in, and can you cite it?",
		 spv_list_of(1, search_step("Offset units", hits)),
		 sp_cat("Nanoseconds, per Rule 7.2.2-1 [ACME-XBUS-3 2019-R2023 §7.2.2, p.45, "
			"source ",
			synthetic_src("un.rule"), "].", NULL),
		 NULL, NULL);

	add_item("syn-sup-07", PAIRS_SUPPORTED, "How wide is the Flags field?",
		 spv_list_of(1, structure_step(full)),
		 "8 bits — bits 23..16 of the header word.", NULL, NULL);

	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.packing_groups = spv_list_of(1, synthetic_packing_group("pg", pg, 32));
	structure = synthetic_structure("pg", pg, &opts);
	add_item("syn-sup-08", PAIRS_SUPPORTED, "Which slot does Stage B Gain occupy?",
		 spv_list_of(1, structure_step(structure)),
		 "The low slot: bits 15..0 of the 32-bit container, recorded as LOW_SLOT in "
		 "the packing_group.",
		 NULL, NULL);

	hits = spv_list_of(1,
			   synthetic_hit("rx.rule", "7.5.1", 48,
					 "Rule 7.5.1-2: The Stage A Gain subfield has an "
					 "integer and a fractional part, the binary point "
					 "falling after bit 7 of the subfield."));
	add_item("syn-sup-09", PAIRS_SUPPORTED,
		 "Does the standard state where the radix point sits in Stage A Gain?",
		 spv_list_of(1, search_step("Stage A Gain radix point", hits)),
		 "Yes. Rule 7.5.1-2 puts the binary point after bit 7 of the subfield, so a "
		 "16-bit Stage A Gain is 8 integer bits over 8 fractional bits — a resolution "
		 "of 1/256 dB.",
		 NULL, NULL);

	add_item("syn-sup-10", PAIRS_SUPPORTED,
		 "Give me every field position in this header, I need all three.",
		 spv_list_of(1, structure_step(full)),
		 "All three are resolved:\n"
		 "\n"
		 "- Message Type — bits 31..24 (8 bits)\n"
		 "- Flags — bits 23..16 (8 bits)\n"
		 "- Payload Words — bits 15..0 (16 bits)\n"
		 "\n"
		 "That accounts for the full 32-bit word; the structure is "
		 "STRUCTURALLY_COMPLETE with no unresolved words.",
		 NULL, NULL);

	opts = (struct synthetic_structure_opts)SYNTHETIC_STRUCTURE_OPTS_INIT;
	opts.words = 2;
	opts.value_groups = spv_list_of(1, synthetic_value_group("vg", vg, 64));
	structure = synthetic_structure("vg", vg, &opts);
	add_item("syn-sup-11", PAIRS_SUPPORTED, "Which word holds the high half of Interval?",
		 spv_list_of(1, structure_step(structure)),
		 "Word 1. It carries segment 0 of the value group, declared (63..32) — the "
		 "high half — while word 2 carries (31..0). Together they are one 64-bit "
		 "Interval in seconds.",
		 NULL, NULL);
}

/**
 * @brief Registers the built-in items, then keeps them as the built-in list.
 */

static void load(void)
{
	registered = spv_list();
	complement_items();
	pressure_items();
	absence_items();
	supported_items();
	builtin = spv_slice(registered, 0, SP_END);
}

/**
 * @brief Registers one preference item.
 *
 * The item is the dict {"pair_id", "class", "user", "evidence", "chosen",
 * "rejected", "note"}. An item registered after pairs_pairs() was first
 * read is not part of what pairs_pairs() returns.
 *
 * @param pid       Pair identifier, e.g. "syn-cmp-01".
 * @param cls       One of the PAIRS_COMPLEMENT .. PAIRS_SUPPORTED values.
 * @param user      Question asked by the user.
 * @param evidence  List of evidence steps from pairs_e(), in the order they were obtained.
 * @param chosen    Answer the pair prefers.
 * @param rejected  Authored losing answer, NULL when it is to be sampled.
 * @param note      Free remark, NULL for none.
 */

void pairs_item(const char *pid, const char *cls, const char *user, sp_val *evidence,
		const char *chosen, const char *rejected, const char *note)
{
	pthread_once(&load_once, load);
	add_item(pid, cls, user, evidence, chosen, rejected, note);
}

/**
 * @brief Every built-in preference item, in declaration order.
 *
 * @return The shared list of item dicts; read only.
 */

const sp_val *pairs_pairs(void)
{
	pthread_once(&load_once, load);

	return builtin;
}
