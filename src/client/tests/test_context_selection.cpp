/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks request paths, standard choice, candidate selection and composition. */

#include <common/sp_test.h>

#include <client/context/context_engine.h>
#include <client/context/context_selection.h>

/**
 * @brief Builds a workspace declaring two standards and one family.
 *
 * @return The workspace.
 */

static WorkspaceContext *workspace(void)
{
	WorkspaceContext *w = WorkspaceContext::create();
	struct workspace_context_standard *iso = SP_NEW(struct workspace_context_standard);
	struct workspace_context_standard *iec = SP_NEW(struct workspace_context_standard);

	w->workspace_id = "proj";
	w->registered = true;
	w->root = w->corpus_root = "/tmp";
	iso->id = "ISO-26262";
	iso->revision = "2018";
	iec->id = "IEC-61508";
	iec->revision = "2010";
	w->standards->push(iso);
	w->standards->push(iec);
	w->project_families->push("emb");

	return w;
}

/**
 * @brief Builds a candidate.
 *
 * @param id     Identifier.
 * @param type   Source type.
 * @param text   Text.
 * @param scope  Scope; NULL keeps the workspace scope.
 * @return The candidate.
 */

static struct candidate *cand(const char *id, enum source_type type, const char *text,
			      Strv *scope)
{
	struct candidate *c = candidate_new();

	c->item_id = id;
	c->source_type = type;
	c->source_id = "r";
	c->text = text;

	if (scope)
		c->scope = scope;

	return c;
}

/**
 * @brief Checks the paths read off a request and the standard chosen.
 */

static void test_paths_and_standard(void)
{
	WorkspaceContext *w = workspace();
	StandardChoice *c;

	SP_EXPECT_STR(sp_join("|", ContextSelection::request_paths(
				"fix src/main.c and ./docs/ then README.md, v1.2 and a.b.c foo/bar/")),
		      "src/main.c|docs/|README.md|foo/bar/");
	c = ContextSelection::select_standard(w, "what does iso-26262 say",
					      CONTEXT_SELECTION_NORMATIVE);
	SP_EXPECT_STR(c->reason, "the request names ISO-26262");
	SP_EXPECT(c->standard && !c->ambiguous);
	c = ContextSelection::select_standard(w, "check iec 61508 and iso 26262",
					      CONTEXT_SELECTION_NORMATIVE);
	SP_EXPECT_STR(c->reason, "the request names ISO-26262, IEC-61508");
	c = ContextSelection::select_standard(w, "compare 26262 and 61508",
					      CONTEXT_SELECTION_NORMATIVE);
	SP_EXPECT_STR(c->reason,
		      "the project declares ISO-26262, IEC-61508 and none is named or bound");
	SP_EXPECT(c->ambiguous);
}

/**
 * @brief Checks the selector's reasons and its budget.
 */

static void test_select(void)
{
	Vec *cands = Vec::create();
	struct candidate *d;
	Budget budget = { 50, 10, 10 };
	ContextSelection *s;
	char *reasons = (char*)"";
	size_t i;

	cands->push(cand("a", SOURCE_TYPE_PROJECT_RULE, "AAAA",
				Strv::of("projects", "family:emb", NULL)));
	cands->push(cand("b", SOURCE_TYPE_PROJECT_RULE, "B",
				Strv::of("projects", "other", NULL)));
	cands->push(cand("c", SOURCE_TYPE_RETRIEVED_STANDARD, "C", NULL));
	d = cand("d", SOURCE_TYPE_PROJECT_RULE, sp_repeat("D", 40), Strv::of("generic", NULL));
	d->paths->push("src/**");
	cands->push(d);
	cands->push(cand("e", SOURCE_TYPE_PROJECT_MEMORY, sp_repeat("E", 90), NULL));
	cands->push(cand("f", SOURCE_TYPE_SESSION_CONTEXT, sp_repeat("F", 30), NULL));
	s = (DeterministicContextSelector::create())->select(workspace(), CONTEXT_SELECTION_IMPLEMENTATION, cands, "edit src/x.c", &budget);
	SP_EXPECT_STR(sp_join("|", s->ids()), "a|d");
	SP_EXPECT_STR(sp_join("|", s->dropped_for_budget), "f|e");

	for (i = 0; i < s->decisions->len; i++)
		reasons = sp_cat(reasons, SP_VEC_AT(ContextSelectionDecision, s->decisions,
						    i)->reason, "\n", NULL);

	SP_EXPECT_STR(reasons,
		      "wrong workspace: scoped to other, this is proj\n"
		      "wrong task class: IMPLEMENTATION is not given RETRIEVED_STANDARD\n"
		      "budget: 30 tokens available after the mandatory context and the output "
		      "reservation\n"
		      "budget: 30 tokens available after the mandatory context and the output "
		      "reservation\n"
		      "scoped to family:emb\n"
		      "declared generic; the request names a path under src/**\n");
	SP_EXPECT_INT(SP_VEC_AT(ContextSelectionDecision, s->decisions, 3)->tokens, 31);
}

/**
 * @brief Builds a context item.
 *
 * @param id     Identifier.
 * @param layer  Layer.
 * @param text   Content.
 * @return The item.
 */

static ContextItem *item(const char *id, enum context_layer layer, const char *text)
{
	ContextItem *i = ContextItem::create();

	i->item_id = id;
	i->layer = layer;
	i->source = "x";
	i->content = text;

	return i;
}

/**
 * @brief Checks eviction by group and the truncation of a protected item.
 */

static void test_compose(void)
{
	ContextRequest *req = ContextRequest::create();
	ContextItem *s = item("s", CONTEXT_LAYER_SYSTEM_RULES, sp_repeat("S", 300));
	ContextItem *c1 = item("c1", CONTEXT_LAYER_RECENT_CONVERSATION, sp_repeat("C", 60));
	ContextItem *c2 = item("c2", CONTEXT_LAYER_RECENT_CONVERSATION, sp_repeat("D", 30));
	ContextSnapshot *snap;
	ContextItem *kept;

	s->protected_ = true;
	s->priority = 90;
	c1->eviction_group = c2->eviction_group = "g";
	req->items->push(s);
	req->items->push(c1);
	req->items->push(c2);
	req->items->push(item("t", CONTEXT_LAYER_TOOL_EVIDENCE, sp_repeat("T", 90)));
	req->context_limit = 150;
	req->output_reserve = 40;
	req->safety_margin = 10;
	snap = (ContextEngine::create(NULL))->compose(req);
	SP_EXPECT_INT(snap->selected_items->len, 1);
	SP_EXPECT_INT(snap->excluded_items->len, 3);
	SP_EXPECT_STR(SP_VEC_AT(ExcludedContextItem, snap->excluded_items, 2)->reason,
		      "redundant_tool_evidence_evicted");
	SP_EXPECT_INT(SP_VEC_AT(TruncationDecision, snap->truncation_decisions, 0)
			      ->original_tokens, 101);
	SP_EXPECT_INT(snap->estimated_input_tokens, 100);
	SP_EXPECT_INT(snap->overflow_tokens, 0);
	kept = static_cast<ContextItem*>(snap->selected_items->items[0]);
	SP_EXPECT_INT(sp_cplen(kept->content), 299);
	SP_EXPECT(sp_endswith(kept->content, "SSSSS\n\xE2\x80\xA6[context truncated to fit budget]"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_paths_and_standard);
	SP_RUN(test_select);
	SP_RUN(test_compose);

	return sp_test_report();
}
