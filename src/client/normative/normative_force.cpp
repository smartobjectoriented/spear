/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a provision is allowed to establish, and what its words actually say:
 * the printed role is a ceiling on the force of the modal verbs the provision
 * itself imposes.
 */

#include <pthread.h>

#include <client/normative/normative_force.h>
#include <common/sp_re.h>

/*
 * A modal verb and the force it would carry if the provision established it,
 * strongest first so one occurrence is classified once.
 */

static const struct {
	int64_t force;
	const char *pattern;
} modal_patterns[] = {
	{ NORMATIVE_FORCE_REQUIREMENT_FORCE,
	  "\\b(?:shall|must|requires?|required|requirement)\\b" },
	{ NORMATIVE_FORCE_RECOMMENDATION_FORCE, "\\b(?:should|ought to|recommended)\\b" },
	{ NORMATIVE_FORCE_PERMISSION_FORCE, "\\b(?:may|permitted|allowed|optional)\\b" },
};

/*
 * Language that attributes a following clause to some other text. The verb
 * must actually take a clause ("states that", "specifies:"): the bare verbs
 * are nouns three lines down. Citational phrases are deliberately absent,
 * because a provision that cites a section while stating its own obligation
 * is still stating it.
 */

#define ATTRIBUTION                                                              \
	"\\b(?:states?|stated|says?|said|specif(?:y|ies|ied)|provides?|"         \
	"declares?|establishes?|indicates?|indicated|mandates?|implies|implied|" \
	"clarif(?:y|ies)|explains?|notes?)\\s*(?:\\b(?:that|how|which|whether)\\b|:)"

/*
 * A provision label standing as the subject of what follows: immediately
 * before the modal, at most a couple of words away, with no comma between
 * them. Whether a preposition introduces it is decided on the lead word.
 */

#define CITED_SOURCE                                                    \
	"(?:Rule|Recommendation|Permission|Observation|Definition|"     \
	"Requirement)\\s+\\d+(?:\\.\\d+)*-\\d+"
#define CITATION_SUBJECT \
	"(?:(?P<lead>[A-Za-z]+)\\s+)?" CITED_SOURCE "(?:\\s+[A-Za-z]+){0,2}\\s*$"

/* Words that make the citation after them a modifier rather than a subject. */

static const char *const modifier_lead[] = {
	"for", "in", "per", "of", "under", "by", "with", "to", "from", "via",
	"see", "and", "or", "than", "beyond", "within", "against", "unless",
};

/* Quoted material carries the quoted text's force, not the quoting paragraph's. */

#define QUOTED "[\\\"\\u201c\\u2018']([^\\\"\\u201d\\u2019']{3,})[\\\"\\u201d\\u2019']"

#define SENTENCE "(?<=[.!?;:])\\s+"

/* Clause boundaries inside one sentence: an attributing verb governs up to the next. */

#define CLAUSE "[,;]"

static pthread_once_t conventional_once = PTHREAD_ONCE_INIT;
static struct role_taxonomy *conventional;

static pthread_mutex_t taxonomies_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sp_map *taxonomies; /* standard id -> struct role_taxonomy * */

/**
 * @brief Names a force.
 *
 * @param force  One of the NORMATIVE_FORCE_*_FORCE values.
 * @return "informative", "permission", "recommendation" or "requirement"; NULL
 *         for any other value.
 */

const char *normative_force_force_name(int64_t force)
{
	switch (force) {
	case NORMATIVE_FORCE_INFORMATIVE_FORCE:
		return "informative";
	case NORMATIVE_FORCE_PERMISSION_FORCE:
		return "permission";
	case NORMATIVE_FORCE_RECOMMENDATION_FORCE:
		return "recommendation";
	case NORMATIVE_FORCE_REQUIREMENT_FORCE:
		return "requirement";
	default:
		return NULL;
	}
}

/**
 * @brief Names a force, failing on a value that is none.
 *
 * @param force  Force level.
 * @return The name; NULL with a pending error.
 * @exception KeyError when the level has no name.
 */

static const char *force_name_checked(int64_t force)
{
	const char *name = normative_force_force_name(force);

	if (!name)
		return static_cast<const char*>(sp_raise(&KeyError, "%lld", (long long)force));

	return name;
}

/**
 * @brief Finds the force a name stands for.
 *
 * @param name   Force name, in lower case.
 * @param force  Receives the level.
 * @return True when the name is known.
 */

static bool force_by_name(const char *name, int64_t *force)
{
	int64_t level;

	for (level = NORMATIVE_FORCE_INFORMATIVE_FORCE;
	     level <= NORMATIVE_FORCE_REQUIREMENT_FORCE; level++) {
		if (sp_streq(normative_force_force_name(level), name)) {
			*force = level;

			return true;
		}
	}

	return false;
}

/**
 * @brief Maps a printed label onto a role.
 *
 * Spelling only: spaces, underscores, hyphens and case are ignored.
 *
 * @param kind  Label as the document prints it; NULL reads as empty.
 * @return The role, NORMATIVE_FORCE_UNLABELLED when the label names none.
 */

const char *normative_force_role_of(const char *kind)
{
	static const struct {
		const char *printed;
		const char *role;
	} table[] = {
		{ "rule", NORMATIVE_FORCE_RULE },
		{ "requirement", NORMATIVE_FORCE_REQUIREMENT },
		{ "recommendation", NORMATIVE_FORCE_RECOMMENDATION },
		{ "permission", NORMATIVE_FORCE_PERMISSION },
		{ "observation", NORMATIVE_FORCE_OBSERVATION },
		{ "definition", NORMATIVE_FORCE_DEFINITION },
		{ "informative", NORMATIVE_FORCE_INFORMATIVE },
		{ "scopepreamble", NORMATIVE_FORCE_UNLABELLED },
		{ "unlabelledbody", NORMATIVE_FORCE_UNLABELLED },
		{ "tablerow", NORMATIVE_FORCE_UNLABELLED },
		{ "tablecell", NORMATIVE_FORCE_UNLABELLED },
	};
	const char *spelled = sp_lower(sp_re_sub_p("[\\s_-]", 0, "", sp_or(kind, ""), 0));
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(table); i++) {
		if (sp_streq(table[i].printed, spelled))
			return table[i].role;
	}

	return NORMATIVE_FORCE_UNLABELLED;
}

/**
 * @brief Creates a taxonomy with the defaults.
 *
 * @return A taxonomy named "conventional", without ceilings, whose default
 *         ceiling is NORMATIVE_FORCE_REQUIREMENT_FORCE.
 */

struct role_taxonomy *role_taxonomy_new(void)
{
	struct role_taxonomy *self = SP_NEW(struct role_taxonomy);

	self->name = "conventional";
	self->ceilings = spv_dict();
	self->default_ceiling = NORMATIVE_FORCE_REQUIREMENT_FORCE;

	return self;
}

/**
 * @brief Names the type of a value, as an attribute error does.
 *
 * @param value  Any value.
 * @return The type name.
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Reads a force given as a name or as an integer.
 *
 * @param value  Value of a profile.
 * @param force  Receives the level.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the value is a boolean.
 * @exception KeyError when the name is unknown.
 */

static int as_force(const sp_val *value, int64_t *force)
{
	const char *name;

	if (spv_is_bool(value))
		return SP_RAISE_INT(&ValueError, "a force is a name or an integer, not a bool");

	if (spv_is_int(value)) {
		*force = spv_as_int(value, 0);

		return 0;
	}

	name = sp_lower(sp_strip(spv_to_str(value)));

	if (!force_by_name(name, force))
		return SP_RAISE_INT(&KeyError, "%s", sp_repr(name));

	return 0;
}

/**
 * @brief Builds a taxonomy from a stored profile.
 *
 * The profile holds "name", "ceilings" (printed role -> force) and
 * "default_ceiling"; a force is a force name or its integer.
 *
 * @param data  Profile, a dict.
 * @return The taxonomy; NULL with a pending error on failure.
 * @exception ValueError when a force is a boolean.
 * @exception KeyError when a force name is unknown.
 * @exception AttributeError when data or its ceilings is not a dict.
 */

struct role_taxonomy *role_taxonomy_from_mapping(const sp_val *data)
{
	struct role_taxonomy *self;
	sp_val *declared, *ceilings = spv_dict();
	const char *role;
	sp_val *value;
	int64_t force;

	if (!spv_is_dict(data))
		return static_cast<struct role_taxonomy*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
				type_name(data)));

	declared = spv_get(data, "ceilings");

	if (spv_truthy(declared) && !spv_is_dict(declared))
		return static_cast<struct role_taxonomy*>(sp_raise(&AttributeError, "'%s' object has no attribute 'items'",
				type_name(declared)));

	if (spv_truthy(declared)) {
		SPV_DICT_FOREACH(declared, role, value) {
			if (as_force(value, &force) < 0)
				return NULL;

			spv_set_int(ceilings, normative_force_role_of(role), force);
		}
	}

	self = SP_NEW(struct role_taxonomy);
	self->name = spv_has(data, "name") ? spv_to_str(spv_get(data, "name")) : "declared";
	self->ceilings = ceilings;

	if (spv_has(data, "default_ceiling")) {
		if (as_force(spv_get(data, "default_ceiling"), &force) < 0)
			return NULL;
	} else {
		force = NORMATIVE_FORCE_REQUIREMENT_FORCE;
	}

	self->default_ceiling = force;

	return self;
}

/**
 * @brief Gives the strongest force a provision of a role may establish.
 *
 * @param self  Taxonomy.
 * @param role  Role name.
 * @return The role's ceiling, the default ceiling when the role is not named.
 */

int64_t role_taxonomy_ceiling(const struct role_taxonomy *self, const char *role)
{
	if (spv_has(self->ceilings, role))
		return spv_get_int(self->ceilings, role, self->default_ceiling);

	return self->default_ceiling;
}

/**
 * @brief Tells whether a role may establish a force.
 *
 * @param self   Taxonomy.
 * @param role   Role name.
 * @param force  Force to establish.
 * @return True when force does not exceed the role's ceiling.
 */

bool role_taxonomy_may_establish(const struct role_taxonomy *self, const char *role,
				 int64_t force)
{
	return force <= role_taxonomy_ceiling(self, role);
}

/**
 * @brief Builds the conventional taxonomy, once.
 */

static void conventional_init(void)
{
	struct role_taxonomy *self = role_taxonomy_new();
	sp_val *c = self->ceilings;

	spv_set_int(c, NORMATIVE_FORCE_RULE, NORMATIVE_FORCE_REQUIREMENT_FORCE);
	spv_set_int(c, NORMATIVE_FORCE_REQUIREMENT, NORMATIVE_FORCE_REQUIREMENT_FORCE);
	spv_set_int(c, NORMATIVE_FORCE_RECOMMENDATION, NORMATIVE_FORCE_RECOMMENDATION_FORCE);
	spv_set_int(c, NORMATIVE_FORCE_PERMISSION, NORMATIVE_FORCE_PERMISSION_FORCE);
	spv_set_int(c, NORMATIVE_FORCE_OBSERVATION, NORMATIVE_FORCE_INFORMATIVE_FORCE);
	spv_set_int(c, NORMATIVE_FORCE_DEFINITION, NORMATIVE_FORCE_INFORMATIVE_FORCE);
	spv_set_int(c, NORMATIVE_FORCE_INFORMATIVE, NORMATIVE_FORCE_INFORMATIVE_FORCE);
	spv_set_int(c, NORMATIVE_FORCE_UNLABELLED, NORMATIVE_FORCE_REQUIREMENT_FORCE);
	conventional = self;
}

/**
 * @brief Gives the conventional reading of the roles.
 *
 * Rules and Requirements bind; a Recommendation recommends; a Permission
 * permits; an Observation, a Definition and informative prose describe.
 * Unlabelled body text is left at the top, because normative prose is often
 * unnumbered.
 *
 * @return The shared conventional taxonomy; not to be modified.
 */

struct role_taxonomy *normative_force_conventional(void)
{
	pthread_once(&conventional_once, conventional_init);

	return conventional;
}

/**
 * @brief Registers the taxonomy a standard declares for itself.
 *
 * @param standard_id  Standard, or "standard@revision".
 * @param taxonomy     Its taxonomy.
 * @return taxonomy.
 */

struct role_taxonomy *normative_force_register_taxonomy(const char *standard_id,
							 struct role_taxonomy *taxonomy)
{
	pthread_mutex_lock(&taxonomies_lock);

	if (!taxonomies)
		taxonomies = sp_map_new();

	sp_map_set(taxonomies, sp_or(standard_id, "None"), taxonomy);
	pthread_mutex_unlock(&taxonomies_lock);

	return taxonomy;
}

/**
 * @brief Looks up the taxonomy declared for a standard.
 *
 * The revision's own registration wins over the standard's.
 *
 * @param standard_id  Standard; may be NULL.
 * @param revision     Revision; may be NULL.
 * @return The declared taxonomy, else the conventional one.
 */

struct role_taxonomy *normative_force_taxonomy_for(const char *standard_id,
						    const char *revision)
{
	struct role_taxonomy *found = NULL;

	standard_id = standard_id ? standard_id : "None";
	revision = revision ? revision : "None";
	pthread_mutex_lock(&taxonomies_lock);

	if (taxonomies) {
		found = static_cast<struct role_taxonomy*>(sp_map_get(taxonomies, sp_fmt("%s@%s", standard_id, revision)));

		if (!found)
			found = static_cast<struct role_taxonomy*>(sp_map_get(taxonomies, standard_id));
	}

	pthread_mutex_unlock(&taxonomies_lock);

	return found ? found : normative_force_conventional();
}

/**
 * @brief Creates an empty modal occurrence.
 *
 * @return A modal whose why is ""; the other fields are left to the caller.
 */

struct modal *modal_new(void)
{
	struct modal *self = SP_NEW(struct modal);

	self->why = "";

	return self;
}

/**
 * @brief Tells whether the provision itself imposes this modal.
 *
 * @param self  Modal occurrence.
 * @return True when its status is NORMATIVE_FORCE_ESTABLISHED.
 */

bool modal_established(const struct modal *self)
{
	return sp_streq(self->status, NORMATIVE_FORCE_ESTABLISHED);
}

/**
 * @brief Creates a modal occurrence from its fields.
 *
 * @param force     Force the word would carry.
 * @param word      The modal word as written.
 * @param sentence  Sentence it occurs in.
 * @param status    Whether it is imposed or reported.
 * @param why       Why it is reported, "" when imposed.
 * @return The occurrence.
 */

static struct modal *modal_of(int64_t force, const char *word, const char *sentence,
			      const char *status, const char *why)
{
	struct modal *self = modal_new();

	self->force = force;
	self->word = word;
	self->sentence = sentence;
	self->status = status;
	self->why = why;

	return self;
}

/**
 * @brief Finds the quoted spans of a sentence.
 *
 * @param sentence  Sentence to scan.
 * @return Vector of struct sp_match *, group 1 being the quoted text.
 */

static struct sp_vec *quoted_spans(const char *sentence)
{
	return sp_re_finditer_p(QUOTED, 0, sentence);
}

/**
 * @brief Says why a modal is being reported rather than imposed.
 *
 * Deterministic signals only, in the order they are worth trusting: inside a
 * quotation; another provision standing as the subject; language, in the
 * modal's own clause, that attributes the statement to some other text.
 *
 * @param sentence  Sentence the modal sits in.
 * @param position  Byte offset of the modal in the sentence.
 * @return The reason, "" when the provision imposes the modal itself.
 */

static const char *reported_because(const char *sentence, size_t position)
{
	struct sp_vec *spans = quoted_spans(sentence);
	struct sp_strv *clauses;
	struct sp_match *subject;
	const char *before, *lead;
	bool modifier = false;
	size_t i;

	for (i = 0; spans && i < spans->len; i++) {
		const struct sp_match *span = static_cast<const struct sp_match*>(spans->items[i]);

		if (sp_match_start(span, 1) <= (ssize_t)position &&
		    (ssize_t)position < sp_match_end(span, 1))
			return "inside a quotation";
	}

	before = sp_strndup(sentence, position);
	subject = sp_re_search_p(CITATION_SUBJECT, SP_RE_I, before);

	if (subject) {
		lead = sp_lower(sp_or(sp_match_named(subject, "lead"), ""));

		for (i = 0; i < SP_ARRAY_LEN(modifier_lead); i++) {
			if (sp_streq(modifier_lead[i], lead))
				modifier = true;
		}

		if (!modifier)
			return "another provision is the subject of this statement";
	}

	/*
	 * The attribution has to govern the modal, so only the clause the modal
	 * sits in counts: a condition attributed to another text does not make
	 * the obligation that follows it a reported one.
	 */

	clauses = sp_re_split_p(CLAUSE, 0, before, 0);

	if (sp_re_search_p(ATTRIBUTION, SP_RE_I, sp_strv_at(clauses, -1)))
		return "attributed to another text";

	return "";
}

/**
 * @brief Finds every modal occurrence in a text, with why it is or is not imposed.
 *
 * Read sentence by sentence: a provision may state a requirement in one
 * sentence and describe someone else's in the next. A modal is reported when
 * it sits inside a quotation, when another provision is the subject of the
 * statement, or when its clause attributes the statement to another text.
 *
 * @param text  Provision text; NULL reads as empty.
 * @return Vector of struct modal *, in order of sentence, then force from the
 *         strongest, then position.
 */

struct sp_vec *normative_force_modals(const char *text)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_strv *sentences = sp_re_split_p(SENTENCE, 0, sp_or(text, ""), 0);
	size_t s, p, m;

	for (s = 0; s < sentences->len; s++) {
		const char *sentence = sentences->items[s];

		for (p = 0; p < SP_ARRAY_LEN(modal_patterns); p++) {
			struct sp_vec *matches =
				sp_re_finditer_p(modal_patterns[p].pattern, SP_RE_I, sentence);

			for (m = 0; matches && m < matches->len; m++) {
				const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[m]);
				const char *why;

				why = reported_because(sentence,
						       (size_t)sp_match_start(match, 0));
				sp_vec_push(found,
					    modal_of(modal_patterns[p].force,
						     sp_match_group(match, 0), sp_strip(sentence),
						     *why ? NORMATIVE_FORCE_REPORTED :
							    NORMATIVE_FORCE_ESTABLISHED,
						     why));
			}
		}
	}

	return found;
}

/**
 * @brief Creates an empty assessment.
 *
 * @return An assessment with three empty vectors; role and authority are left
 *         to the caller.
 */

struct force_assessment *force_assessment_new(void)
{
	struct force_assessment *self = SP_NEW(struct force_assessment);

	self->lexical = sp_vec_new();
	self->established = sp_vec_new();
	self->reported = sp_vec_new();

	return self;
}

/**
 * @brief Gives the strongest force the provision's own words impose.
 *
 * @param self  Assessment.
 * @return The strongest established force, informative when there is none.
 */

int64_t force_assessment_spoken(const struct force_assessment *self)
{
	int64_t spoken = NORMATIVE_FORCE_INFORMATIVE_FORCE;
	bool any = false;
	size_t i;

	for (i = 0; i < self->established->len; i++) {
		const struct modal *item = static_cast<const struct modal*>(self->established->items[i]);

		if (!any || item->force > spoken)
			spoken = item->force;

		any = true;
	}

	return spoken;
}

/**
 * @brief Gives what the provision may support: its words, capped by its authority.
 *
 * @param self  Assessment.
 * @return The weaker of the authority and the spoken force.
 */

int64_t force_assessment_effective(const struct force_assessment *self)
{
	int64_t spoken = force_assessment_spoken(self);

	return self->authority < spoken ? self->authority : spoken;
}

/**
 * @brief Explains the assessment in one line.
 *
 * @param self  Assessment.
 * @return The role's ceiling, the modal words found, the force supported and,
 *         when there are any, the modals reported rather than imposed.
 */

char *force_assessment_explanation(const struct force_assessment *self)
{
	struct sp_set *words = sp_set_new(), *reported = sp_set_new();
	const char *authority, *effective, *spoken, *found;
	size_t i;

	for (i = 0; i < self->lexical->len; i++) {
		const struct modal *item = static_cast<const struct modal*>(self->lexical->items[i]);

		sp_set_add(words, sp_lower(item->word));
	}

	spoken = sp_join(", ", sp_set_sorted(words));

	if (!*spoken)
		spoken = "none";

	for (i = 0; i < self->reported->len; i++) {
		const struct modal *item = static_cast<const struct modal*>(self->reported->items[i]);

		sp_set_add(reported, sp_fmt("%s (%s)", sp_lower(item->word), item->why));
	}

	authority = force_name_checked(self->authority);

	if (!authority)
		return NULL;

	effective = force_name_checked(force_assessment_effective(self));

	if (!effective)
		return NULL;

	found = sp_fmt("role %s may establish at most %s; words: %s; supports %s", self->role,
		       authority, spoken, effective);

	if (sp_set_len(reported))
		return sp_fmt("%s; reported rather than imposed: %s", found,
			      sp_join(", ", sp_set_sorted(reported)));

	return sp_strdup(found);
}

/**
 * @brief Assesses what a provision with this printed role and this text may support.
 *
 * A modal stronger than the role may impose is graded as reported, whatever
 * its sentence looks like.
 *
 * @param text      Provision text; NULL reads as empty.
 * @param role      Role; NULL or "" derives it from kind.
 * @param kind      Printed label, used when role is not given; may be NULL.
 * @param taxonomy  Taxonomy of the document; NULL takes the conventional one.
 * @return The assessment.
 */

struct force_assessment *normative_force_assess(const char *text, const char *role,
						const char *kind,
						const struct role_taxonomy *taxonomy)
{
	struct force_assessment *self = force_assessment_new();
	struct sp_vec *found;
	int64_t ceiling;
	size_t i;

	if (sp_empty(role))
		role = normative_force_role_of(kind);

	if (!taxonomy)
		taxonomy = normative_force_conventional();

	ceiling = role_taxonomy_ceiling(taxonomy, role);
	found = normative_force_modals(text);

	/*
	 * A modal stronger than this role may impose is not this provision's
	 * statement, whatever the sentence looks like: an Observation that says
	 * "must" is describing an obligation imposed somewhere else.
	 */

	for (i = 0; i < found->len; i++) {
		struct modal *item = static_cast<struct modal*>(found->items[i]);

		if (!sp_streq(item->status, NORMATIVE_FORCE_REPORTED) && item->force > ceiling) {
			const char *name = force_name_checked(item->force);

			if (!name)
				return NULL;

			item = modal_of(item->force, item->word, item->sentence,
					NORMATIVE_FORCE_REPORTED,
					sp_fmt("role %s cannot establish %s", role, name));
		}

		sp_vec_push(self->lexical, item);
		sp_vec_push(modal_established(item) ? self->established : self->reported, item);
	}

	self->role = role;
	self->authority = ceiling;

	return self;
}
