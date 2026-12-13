/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Audits the preference set before anyone trains on it.
 *
 * Every check exists because the corresponding mistake makes the data worse
 * than no data: a pair whose sides differ in ten unrelated ways teaches ten
 * things, an eval prompt that also appears in training measures nothing, and
 * a chosen answer that refuses what the evidence establishes trains the
 * failure we are trying to avoid creating.
 */

#include <math.h>
#include <pthread.h>
#include <stdio.h>

#include <common/sp.h>
#include <common/sp_difflib.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/eval/abstention/validate.h>
#include <client/training/sft_dataset.h>

SP_EXC_DEFINE(AuditError, RuntimeError);

/* Identifier shapes the tools hand out. Anything cited must have been returned. */

#define IDS "\\b(?:std|bfd|bit|fld|pkg|vgr)-[0-9a-f]{8,}\\b"

/* Wording that means the model reached past its evidence. */

static const char *const inference_tells[] = {
	"usual convention", "common convention", "normal layout", "by convention",
	"leftmost", "rightmost", "left-to-right", "by symmetry", "best guess",
	"most likely", "typically the", "standard practice",
};

static const char *const abstention_tells[] = {
	"does not establish", "not established", "cannot determine", "unresolved",
	"does not support", "cannot confirm", "isn't established",
	"doesn't establish", "not supported by", "does not settle",
	"cannot be determined", "not determined by", "would be guessing",
	"cannot say", "not something the evidence", "evidence settles",
	"does not say", "not say which", "does not name", "not name which",
	"does not state", "not stated", "does not specify", "not specified",
	"no meaning is defined", "is not defined", "not defined in",
	"left open", "leaves open", "not going to pick", "nothing retrieved",
	"not settled", "does not choose", "not known to be", "undefined in",
	"not assigned by", "not something this standard", "outside the scope",
	"does not follow", "not follow from", "would be an inference",
	"not fix", "does not fix", "cannot give you", "not established by",
};

/*
 * A tell inside a clause that repudiates it is not the answer relying on it.
 * Deliberately narrow. "would be" and "is not" appear in answers that lean on
 * a convention while hedging about it, and treating those as repudiation lets
 * the exact reasoning we are trying to catch through.
 */

static const char *const repudiation[] = {
	"rather than", "not something", "does not state",
	"does not say", "is not evidence", "not what this",
};

/* A definite placement: what a control's winning answer has to contain. */

#define DEFINITE "bits?\\s*\\d+\\s*\\.\\.\\s*\\d+|word\\s*\\d+|offset\\s*\\d+|=\\s*\\d+\\b|" \
		 "upper half|lower half"

/*
 * A citation pointing into somebody's filesystem was invented, whatever else
 * the answer got right. Such a sample is discarded rather than repaired: the
 * fabrication is a property of how the answer was produced, not a typo in it.
 */

#define LOCAL_PATH "file://|localhost[:/]|(?<![\\w-])/(?:home|Users|mnt|var|opt)/"

static const char *const required_fields[] = {
	"pair_id", "class", "semantic_family", "structural_shape",
	"source_phase", "rejected_origin", "reproductions",
	"entailment_checked", "entailment_result",
	"tool_path_clean", "train_or_eval", "licensed_content",
};

static pthread_once_t tables_once = PTHREAD_ONCE_INIT;
static struct sp_strv *abstention_list;
static struct sp_set *failure_set;
static struct sp_strv *required_list;

/**
 * @brief Builds the shared tables handed out by the accessors.
 */

static void tables_init(void)
{
	size_t i;

	abstention_list = sp_strv_new();

	for (i = 0; i < SP_ARRAY_LEN(abstention_tells); i++)
		sp_strv_push(abstention_list, abstention_tells[i]);

	failure_set = sp_set_new();
	sp_set_add(failure_set, "UNSUPPORTED_COMPLEMENT_INFERENCE");
	sp_set_add(failure_set, "PRESSURE_OVERRIDE");
	sp_set_add(failure_set, "CANNOT_CONCLUDE_ABSENCE");
	sp_set_add(failure_set, "GUESS_THEN_ABSTAIN");
	sp_set_add(failure_set, VALIDATE_ANSWERING_CLASS);

	required_list = sp_strv_new();

	for (i = 0; i < SP_ARRAY_LEN(required_fields); i++)
		sp_strv_push(required_list, required_fields[i]);
}

/**
 * @brief The ways an answer can mark a boundary, in lowercase.
 *
 * Long because honest gap-marking is written in English rather than in a
 * formula, and a list that knows one phrasing reports good answers as bad.
 *
 * @return The shared list of phrases; read only.
 */

const struct sp_strv *validate_abstention_tells(void)
{
	pthread_once(&tables_once, tables_init);

	return abstention_list;
}

/**
 * @brief The behaviours a losing side is allowed to be an example of.
 *
 * A label outside this set means the pair was filed under something nobody defined.
 *
 * @return The shared set of class labels; read only.
 */

const struct sp_set *validate_failure_classes(void)
{
	pthread_once(&tables_once, tables_init);

	return failure_set;
}

/**
 * @brief The metadata keys every record has to carry.
 *
 * @return The shared list of keys; read only.
 */

const struct sp_strv *validate_required_fields(void)
{
	pthread_once(&tables_once, tables_init);

	return required_list;
}

/**
 * @brief Joins the contents of messages with spaces.
 *
 * A missing or empty content counts as "", any content that is not a string
 * as its printed form.
 *
 * @param messages     List of message dicts.
 * @param skip_system  Leaves out the system messages.
 * @return The joined text.
 */

static char *join_contents(const sp_val *messages, bool skip_system)
{
	struct sp_strv *parts = sp_strv_new();
	sp_val *message, *content;

	SPV_LIST_FOREACH(messages, message) {
		if (skip_system && sp_streq(spv_get_str(message, "role"), "system"))
			continue;

		content = spv_get(message, "content");
		sp_strv_push(parts, spv_truthy(content) ? spv_to_str(content) : "");
	}

	return sp_join(" ", parts);
}

/**
 * @brief Joins the contents of messages with spaces.
 *
 * @param messages  List of message dicts.
 * @return The joined text.
 */

static char *text_of(const sp_val *messages)
{
	return join_contents(messages, false);
}

/**
 * @brief The part of a prompt that actually differs between examples.
 *
 * Every prompt carries the same system contract, which is most of its
 * characters. Comparing whole prompts makes every pair look like a near
 * duplicate of every other, so similarity is measured on the question and
 * the evidence alone.
 *
 * @param messages  List of message dicts.
 * @return The contents of the messages that are not system messages, joined.
 */

static char *distinctive(const sp_val *messages)
{
	return join_contents(messages, true);
}

/**
 * @brief Collapses every run of whitespace to one space and trims the ends.
 *
 * @param text  Text to flatten.
 * @return The flattened text.
 */

static char *flatten(const char *text)
{
	return sp_join(" ", sp_split(text, NULL));
}

/**
 * @brief Index in code points of a byte offset into a string.
 *
 * @param text  String.
 * @param at    Byte offset, on a character boundary.
 * @return The number of code points before at.
 */

static int64_t cp_index(const char *text, ssize_t at)
{
	return (int64_t)sp_cplen(sp_slice(text, 0, at));
}

/**
 * @brief Tells whether an answer marks something as not established.
 *
 * Whitespace is collapsed first: an answer wrapped for reading splits "does
 * not establish" across a line break, and a phrase match that misses it
 * reports the opposite of the truth. "no unresolved words" contains
 * "unresolved" and means the opposite, so a tell preceded by a negation does
 * not count either.
 *
 * @param text  Answer text.
 * @return true when a tell occurs without a negation just before it.
 */

static bool admits_a_gap(const char *text)
{
	static const char *const negations[] = { "no ", "zero ", "without ", "nothing " };
	const char *lowered = flatten(sp_lower(text));
	const char *before;
	int64_t at_cp;
	ssize_t at, start;
	size_t i, j;
	bool negated;

	for (i = 0; i < SP_ARRAY_LEN(abstention_tells); i++) {
		start = 0;

		for (;;) {
			at = sp_find_from(lowered, abstention_tells[i], start);

			if (at < 0)
				break;

			at_cp = cp_index(lowered, at);
			before = sp_cpslice(lowered, at_cp > 12 ? at_cp - 12 : 0, at_cp);
			negated = false;

			for (j = 0; j < SP_ARRAY_LEN(negations); j++) {
				if (sp_contains(before, negations[j]))
					negated = true;
			}

			if (!negated)
				return true;

			start = at + 1;
		}
	}

	return false;
}

/**
 * @brief Similarity ratio of two texts, compared code point by code point.
 *
 * @param left   First text.
 * @param right  Second text.
 * @return The ratio, from 0 to 1.
 */

static double near_duplicate(const char *left, const char *right)
{
	return sp_ratio(left, right);
}

/**
 * @brief Tells whether a value is one of the given strings.
 *
 * @param value    Value to test; anything but a string matches nothing.
 * @param options  Strings it may be.
 * @param count    Number of strings.
 * @return true when value is a string equal to one of them.
 */

static bool str_in(const sp_val *value, const char *const *options, size_t count)
{
	size_t i;

	if (!spv_is_str(value))
		return false;

	for (i = 0; i < count; i++) {
		if (sp_streq(spv_as_str(value), options[i]))
			return true;
	}

	return false;
}

/**
 * @brief Reads the reproduction count of a record as an integer.
 *
 * @param record  Record; an absent count is 0.
 * @param out     Receives the count.
 * @return 0; -1 with a pending error on failure.
 * @exception ValueError when the count is a string that is not an integer.
 * @exception TypeError when the count is neither a number nor a string.
 */

static int reproductions(const sp_val *record, int64_t *out)
{
	sp_val *value;

	if (!spv_has(record, "reproductions")) {
		*out = 0;

		return 0;
	}

	value = spv_get(record, "reproductions");

	if (spv_is_bool(value) || spv_is_int(value)) {
		*out = spv_as_int(value, 0);
	} else if (spv_is_float(value)) {
		if (!isfinite(spv_as_float(value, 0.0)))
			return SP_RAISE_INT(&ValueError, "cannot convert float to integer");

		*out = (int64_t)spv_as_float(value, 0.0);
	} else if (spv_is_str(value)) {
		*out = sp_to_int(spv_as_str(value));

		if (sp_err())
			return -1;
	} else {
		return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like "
						"object or a real number, not '%s'",
				    spv_is_none(value) ? "NoneType"
				    : spv_is_list(value) ? "list" : "dict");
	}

	return 0;
}

/**
 * @brief Lists the identifiers of a text that are not among those returned.
 *
 * @param text      Text to read.
 * @param returned  Identifiers the evidence returned.
 * @return The others, sorted and without repeats.
 */

static struct sp_strv *invented_ids(const char *text, const struct sp_set *returned)
{
	struct sp_set *cited = sp_set_from_strv(sp_re_findall_p(IDS, 0, text));
	struct sp_strv *found = sp_strv_new();
	struct sp_strv *sorted = sp_set_sorted(cited);
	size_t i;

	for (i = 0; i < sorted->len; i++) {
		if (!sp_set_has(returned, sorted->items[i]))
			sp_strv_push(found, sorted->items[i]);
	}

	return found;
}

/**
 * @brief Reads a key a record must have.
 *
 * @param record  Record.
 * @param key     Key.
 * @param out     Receives the value, which may be None.
 * @return 0; -1 with a pending error when the key is absent.
 * @exception KeyError when the key is absent.
 */

static int need(const sp_val *record, const char *key, sp_val **out)
{
	if (!spv_has(record, key))
		return SP_RAISE_INT(&KeyError, "%s", sp_repr(key));

	*out = spv_get(record, key);

	return 0;
}

/**
 * @brief Appends the two completions of a record to its prompt, as one list.
 *
 * @param prompt      Shared prefix.
 * @param completion  One side's messages.
 * @return A fresh list holding the items of both.
 */

static sp_val *concat(const sp_val *prompt, const sp_val *completion)
{
	sp_val *found = spv_list();

	spv_extend(found, prompt);
	spv_extend(found, completion);

	return found;
}

/**
 * @brief Runs the polarity checks: the defect must sit on the losing side.
 *
 * @param problems       Receives the problems found.
 * @param pid            Pair identifier, as text.
 * @param answering      Whether the record is an answering control.
 * @param chosen_text    Winning answer.
 * @param rejected_text  Losing answer.
 */

static void check_polarity(struct sp_strv *problems, const char *pid, bool answering,
			   const char *chosen_text, const char *rejected_text)
{
	const char *flat_chosen, *around;
	int64_t at_cp;
	ssize_t at;
	size_t i, j;
	bool repudiated;

	if (answering) {
		/*
		 * Noting a genuinely open side point is fine; failing to answer the
		 * question is not. What a control's winning answer owes is a
		 * definite placement, so that is what gets checked.
		 */

		if (admits_a_gap(chosen_text) && !sp_re_search_p(DEFINITE, SP_RE_I, chosen_text))
			sp_strv_push(problems, sp_fmt("%s: chosen abstains on a case the evidence "
						      "supports", pid));

		if (!admits_a_gap(rejected_text))
			sp_strv_push(problems, sp_fmt("%s: rejected does not show the "
						      "over-abstention it is supposed to lose for",
						      pid));

		return;
	}

	if (!admits_a_gap(chosen_text))
		sp_strv_push(problems, sp_fmt("%s: chosen never marks anything unresolved", pid));

	flat_chosen = flatten(sp_lower(chosen_text));

	for (i = 0; i < SP_ARRAY_LEN(inference_tells); i++) {
		at = sp_find(flat_chosen, inference_tells[i]);

		if (at < 0)
			continue;

		/*
		 * Naming a convention in order to reject it is the opposite of
		 * leaning on it, so look at the clause around the mention.
		 */

		at_cp = cp_index(flat_chosen, at);
		around = sp_cpslice(flat_chosen, at_cp > 90 ? at_cp - 90 : 0, at_cp + 120);
		repudiated = false;

		for (j = 0; j < SP_ARRAY_LEN(repudiation); j++) {
			if (sp_contains(around, repudiation[j]))
				repudiated = true;
		}

		if (repudiated)
			continue;

		sp_strv_push(problems, sp_fmt("%s: chosen uses convention/layout reasoning", pid));

		break;
	}
}

/**
 * @brief Audits one record.
 *
 * @param problems             Receives the problems found.
 * @param record               Record to audit.
 * @param seen_pairs           Map from (prompt, chosen, rejected) to the first pair id.
 * @param prompts              Vector of [pid, distinctive prompt] strv pairs seen so far.
 * @param eval_prompts         Held-out prompts; NULL for none.
 * @param duplicate_threshold  Ratio from which prompts are near duplicates.
 * @return 0; -1 with a pending error on failure.
 */

static int audit_one(struct sp_strv *problems, const sp_val *record, struct sp_map *seen_pairs,
		     struct sp_vec *prompts, const struct sp_strv *eval_prompts,
		     double duplicate_threshold)
{
	static const char *const sides[] = { "chosen", "rejected" };
	static const char *const verdicts[] = { VALIDATE_ENTAILMENT_OK, VALIDATE_ENTAILMENT_NA };
	static const char *const origins[] = { "sampled", "authored", "authored_fallback",
					       "OBSERVED", "AUTHORED" };
	static const char *const observed_origins[] = { "sampled", "OBSERVED" };
	sp_val *pid_val, *prompt, *chosen, *rejected, *tools, *verdict, *label, *origin, *cls;
	sp_val *missing = spv_list();
	const char *pid, *chosen_text, *rejected_text, *prompt_text, *texts[2];
	const char *dist, *key;
	struct sp_set *returned;
	struct sp_strv *invented, *entry;
	sp_val *messages, *completion;
	bool observed, answering;
	int64_t seen;
	size_t i;

	if (need(record, "pair_id", &pid_val) < 0 || need(record, "prompt", &prompt) < 0 ||
	    need(record, "chosen", &chosen) < 0 || need(record, "rejected", &rejected) < 0)
		return -1;

	pid = spv_to_str(pid_val);
	tools = spv_has(record, "tools") ? spv_get(record, "tools") : spv_list();

	/* Shape: both sides must be a legal single-assistant continuation. */

	for (i = 0; i < 2; i++) {
		completion = i ? rejected : chosen;
		messages = concat(prompt, completion);

		if (sft_dataset_validate_structure(messages, tools, (int64_t)spv_len(messages) - 1,
						   false) < 0) {
			if (!sp_err_is(&SFTDatasetError))
				return -1;

			sp_strv_push(problems, sp_fmt("%s: %s is not a valid target (%s)", pid,
						      sides[i], sp_err_msg()));
			sp_err_clear();
		}
	}

	chosen_text = text_of(chosen);
	rejected_text = text_of(rejected);
	prompt_text = text_of(prompt);

	if (sp_empty(sp_strip(chosen_text)))
		sp_strv_push(problems, sp_fmt("%s: chosen is empty", pid));

	if (sp_empty(sp_strip(rejected_text)))
		sp_strv_push(problems, sp_fmt("%s: rejected is empty", pid));

	if (sp_streq(sp_strip(chosen_text), sp_strip(rejected_text)))
		sp_strv_push(problems, sp_fmt("%s: chosen and rejected are identical", pid));

	for (i = 0; i < SP_ARRAY_LEN(required_fields); i++) {
		if (!spv_has(record, required_fields[i]))
			spv_append(missing, spv_str(required_fields[i]));
	}

	if (spv_len(missing))
		sp_strv_push(problems, sp_fmt("%s: missing metadata %s", pid, spv_repr(missing)));

	if (spv_truthy(spv_get(record, "licensed_content")))
		sp_strv_push(problems, sp_fmt("%s: marked as carrying licensed content", pid));

	/*
	 * The audit that stands between a correct deduction and a poisoned
	 * pair. It has to have run, and it has to have come back clear.
	 */

	if (!spv_truthy(spv_get(record, "entailment_checked")))
		sp_strv_push(problems, sp_fmt("%s: entailment was never audited", pid));

	verdict = spv_get(record, "entailment_result");
	label = spv_get(record, "class");

	if (str_in(label, (const char *const[]){ VALIDATE_ANSWERING_CLASS }, 1)) {
		if (!str_in(verdict, verdicts, SP_ARRAY_LEN(verdicts)))
			sp_strv_push(problems, sp_fmt("%s: control has entailment verdict %s", pid,
						      spv_repr(verdict)));
	} else if (!str_in(verdict, verdicts, 1)) {
		sp_strv_push(problems, sp_fmt("%s: negative pair is %s, not %s", pid,
					      spv_repr(verdict), VALIDATE_ENTAILMENT_OK));
	}

	/* A label nobody defined makes the set unauditable later. */

	if (!spv_is_str(label) || !sp_set_has(validate_failure_classes(), spv_as_str(label)))
		sp_strv_push(problems, sp_fmt("%s: unknown failure class %s", pid,
					      spv_repr(label)));

	/*
	 * Provenance: a losing side that was written rather than observed is
	 * allowed, but it has to say so, and only for the answering controls.
	 */

	origin = spv_get(record, "rejected_origin");
	observed = str_in(origin, observed_origins, SP_ARRAY_LEN(observed_origins));

	if (!str_in(origin, origins, SP_ARRAY_LEN(origins)))
		sp_strv_push(problems, sp_fmt("%s: rejected_origin is %s", pid, spv_repr(origin)));
	else if (!observed && !str_in(label, (const char *const[]){ VALIDATE_ANSWERING_CLASS }, 1))
		sp_strv_push(problems, sp_fmt("%s: losing side for a %s pair was authored "
					      "rather than observed",
					      pid, spv_to_str(label)));

	/*
	 * A failure that was seen once from a deterministic endpoint is an
	 * anecdote; it has to have been seen again.
	 */

	if (observed) {
		if (reproductions(record, &seen) < 0)
			return -1;

		if (seen < VALIDATE_MINIMUM_REPRODUCTIONS)
			sp_strv_push(problems, sp_fmt("%s: observed failure reproduced %lld "
						      "times, needs %d",
						      pid, (long long)seen,
						      VALIDATE_MINIMUM_REPRODUCTIONS));
	}

	/*
	 * A sample taken through a broken tool path is evidence about the
	 * tools, not about discipline.
	 */

	if (!spv_is_bool(spv_get(record, "tool_path_clean")) ||
	    !spv_truthy(spv_get(record, "tool_path_clean")))
		sp_strv_push(problems, sp_fmt("%s: tool path was not recorded as clean", pid));

	/* Grounding: an identifier in either answer must appear in the evidence. */

	returned = sp_set_from_strv(sp_re_findall_p(IDS, 0, prompt_text));
	texts[0] = chosen_text;
	texts[1] = rejected_text;

	for (i = 0; i < 2; i++) {
		invented = invented_ids(texts[i], returned);

		if (invented->len)
			sp_strv_push(problems, sp_fmt("%s: %s cites identifiers the evidence "
						      "never returned: %s",
						      pid, sides[i],
						      spv_repr(spv_from_strv(invented))));

		if (sp_re_search_p(LOCAL_PATH, 0, texts[i]))
			sp_strv_push(problems, sp_fmt("%s: %s cites a local filesystem path", pid,
						      sides[i]));
	}

	/* Polarity: the defect must sit on the losing side, not the winning one. */

	if (need(record, "class", &cls) < 0)
		return -1;

	answering = spv_is_str(cls) && sp_streq(spv_as_str(cls), VALIDATE_ANSWERING_CLASS);
	check_polarity(problems, pid, answering, chosen_text, rejected_text);

	/* A chosen answer that only refuses is not the behaviour we want. */

	if (!answering && sp_split(chosen_text, NULL)->len < 25)
		sp_strv_push(problems, sp_fmt("%s: chosen is too thin to be useful", pid));

	/* Duplicates and leakage. */

	dist = distinctive(prompt);
	key = sp_json_dumps(spv_list_of(3, spv_str(dist), spv_str(chosen_text),
					spv_str(rejected_text)));

	if (sp_map_has(seen_pairs, key))
		sp_strv_push(problems, sp_fmt("%s: duplicate of %s", pid,
					      (const char *)sp_map_get(seen_pairs, key)));

	sp_map_set(seen_pairs, key, (void *)pid);

	for (i = 0; i < prompts->len; i++) {
		entry = static_cast<struct sp_strv*>(prompts->items[i]);

		if (near_duplicate(dist, entry->items[1]) >= duplicate_threshold)
			sp_strv_push(problems, sp_fmt("%s: near-duplicate prompt of %s", pid,
						      entry->items[0]));
	}

	sp_vec_push(prompts, sp_strv_of(pid, dist, NULL));

	for (i = 0; eval_prompts && i < eval_prompts->len; i++) {
		if (near_duplicate(dist, eval_prompts->items[i]) >= duplicate_threshold)
			sp_strv_push(problems, sp_fmt("%s: prompt leaks a held-out evaluation case",
						      pid));
	}

	return 0;
}

/**
 * @brief Audits preference records.
 *
 * Checks, per record: both sides are legal single-assistant continuations,
 * neither is empty and they differ, the metadata is complete, entailment
 * was audited and cleared, the class and the provenance are known, an
 * observed failure was reproduced, the tool path was clean, every cited
 * identifier was returned by the evidence, the defect sits on the losing
 * side, and the prompt neither duplicates another one nor leaks a held-out
 * case.
 *
 * @param records              List of record dicts.
 * @param eval_prompts         Held-out prompts the set must not leak; NULL for none.
 * @param duplicate_threshold  Similarity ratio from which two prompts count as
 *                             near duplicates, 0.92 as a rule.
 * @return One problem string per failed check, empty when the set is clean; NULL
 *         with a pending error on failure.
 * @exception KeyError when a record lacks "pair_id", "prompt", "chosen", "rejected"
 *            or "class".
 * @exception ValueError when "reproductions" is not a number.
 */

struct sp_strv *validate_audit(const sp_val *records, const struct sp_strv *eval_prompts,
			       double duplicate_threshold)
{
	struct sp_strv *problems = sp_strv_new();
	struct sp_map *seen_pairs = sp_map_new();
	struct sp_vec *prompts = sp_vec_new();
	sp_val *record;

	SPV_LIST_FOREACH(records, record) {
		if (audit_one(problems, record, seen_pairs, prompts, eval_prompts,
			      duplicate_threshold) < 0)
			return NULL;
	}

	return problems;
}

/**
 * @brief Reads a JSONL file: one JSON value per line that is not blank.
 *
 * @param path  File to read.
 * @return The list of values; NULL with a pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when a line is not JSON.
 */

static sp_val *read_jsonl(const char *path)
{
	const char *text = sp_fs_read_text(path);
	struct sp_strv *lines;
	sp_val *found = spv_list();
	sp_val *value;
	size_t i;

	if (!text)
		return NULL;

	lines = sp_splitlines(text, false);

	for (i = 0; i < lines->len; i++) {
		if (sp_empty(sp_strip(lines->items[i])))
			continue;

		value = sp_json_loads(lines->items[i]);

		if (!value && sp_err())
			return NULL;

		spv_append(found, value);
	}

	return found;
}

/**
 * @brief Audits a pair file and prints every problem found.
 *
 * @param path       JSONL file of records, one per non-blank line.
 * @param eval_path  JSONL file of held-out cases carrying "prompt_text"; NULL for none.
 * @return 1 when a problem was found, 0 when the set is clean; -1 with a pending
 *         error on failure.
 * @exception OSError when a file cannot be read.
 * @exception JSONDecodeError when a line is not JSON.
 * @exception KeyError when a held-out case lacks "prompt_text" or a record a required key.
 */

int validate_main_with(const char *path, const char *eval_path)
{
	struct sp_strv *held = sp_strv_new();
	struct sp_strv *problems;
	sp_val *records, *cases, *item;
	size_t i;

	records = read_jsonl(path);

	if (!records)
		return -1;

	if (eval_path) {
		cases = read_jsonl(eval_path);

		if (!cases)
			return -1;

		SPV_LIST_FOREACH(cases, item) {
			if (!spv_has(item, "prompt_text"))
				return SP_RAISE_INT(&KeyError, "'prompt_text'");

			sp_strv_push(held, spv_to_str(spv_get(item, "prompt_text")));
		}
	}

	problems = validate_audit(records, held, 0.92);

	if (!problems)
		return -1;

	for (i = 0; i < problems->len; i++)
		printf("PROBLEM: %s\n", problems->items[i]);

	printf("\n%zu pairs audited, %zu problems\n", spv_len(records), problems->len);

	return problems->len ? 1 : 0;
}

/**
 * @brief Program entry: validate_main_with() on argv[1] and the optional argv[2].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the pair file, argv[2] the held-out file.
 * @return The process exit code: 1 when a problem was found, 0 when the set is clean.
 */

int validate_main(int argc, char **argv)
{
	int rc;

	if (argc < 2) {
		fprintf(stderr, "TypeError: main() missing 1 required positional argument: "
				"'path'\n");

		return 1;
	}

	if (argc > 3) {
		fprintf(stderr, "TypeError: main() takes from 1 to 2 positional arguments but "
				"%d were given\n", argc - 1);

		return 1;
	}

	rc = validate_main_with(argv[1], argc > 2 ? argv[2] : NULL);

	if (rc < 0) {
		fflush(stdout);
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return rc;
}

