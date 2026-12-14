.. _uml_classes_normative:

======================================
Classes: standards, norms and evidence
======================================

This page draws the classes of four functional blocks: the Normative Runtime
(``normative/``), Mixed Orchestration (``normative/mixed/``), Standards
(``standard/``) and Verification & Evidence (``evidence/``). Their headers
live under ``src/include/client/<package>/`` and their code under
``src/client/<package>/``. What they do for the operator is told in
:ref:`standards`, :ref:`mixed_mode`, :ref:`evidence_verdicts` and
:ref:`guards`; here is how the code is cut.

Every class and struct the headers of these packages declare appears in at
least one diagram. A class drawn in a frame of its own package without
members is fully drawn in another diagram of this page; a box in a frame of
another package is an external class, shown by name only. ``Vec``, ``Map``,
``Set``, ``Strv`` and ``sp_val`` are the containers of ``src/common`` and are
left as attribute types; where the header documents the element type of a
container, the diagram draws the association with a ``*`` multiplicity.

.. _uml_classes_normative_runtime:

Normative Runtime
-----------------

The Normative Runtime turns what a bound standard says into things the rest
of SPEAR can check: provisions with a stable identity, the force of their
wording, what an answer claims about them, and the constraint packet a coding
turn is measured against. Its verdicts are string constants rather than
enums (``NORMATIVE_CONSTRAINTS_SATISFIED`` and its siblings in
``normative_constraints.h``); the only enums are ``disposition`` and
``provision_identity_key_type``.

Provision identity and force
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-provisions.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-provisions.svg

.. rst-class:: center

*Provision identity keys, records, the provision ledger and normative force*

``ProvisionIdentityKey`` is the base of five key kinds, told apart by
``provision_identity_key_type``: a labelled provision, a table row, a table
cell, an unlabelled body and a scope preamble. A key names a slot in the
document; ``ProvisionInstanceId`` adds the standard, revision and text digest,
because one printed label may be declared several times. The
``ProvisionLedger`` of ``provision_identity.h`` gathers the
``ProvisionRecord`` instances a turn has seen and resolves citations against
them, reporting an ``ambiguous_reference`` rather than guessing. A record's
``force()`` is a ``ForceAssessment`` (``normative_force.h``): every modal
word is graded as a ``Modal``, and the role of the provision, read through a
``RoleTaxonomy``, caps what that wording may establish.

Claims, coverage and requirements
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-claims.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-claims.svg

.. rst-class:: center

*Claim evidence, structural coverage and the requirement set*

``NormativeEvidence`` (``normative_claims.h``) holds the ``EvidenceUnit``
items retrieved in a turn and checks what an answer cites and asserts
against them; the precedence guard reports through
``normative_precedence_guard_result``. ``Coverage``, ``CoverageEntry`` and
``Universe`` (``normative_coverage.h``) record which provisions a normative
pass looked at and which it added because they sit in the same list, table or
section, so that coverage can be declared incomplete. ``RequirementSet``
(``requirement_set.h``) is the list of ``Requirement`` items an answer
publishes from a ``StandardAnswerPolicy``; each carries a disposition, one of
the ``disposition`` literals, set through ``dispose()``.

Constraint packet and normative evidence
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-constraints.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-constraints.svg

.. rst-class:: center

*The constraint packet, its statuses and the two normative evidence providers*

The packet a mixed turn hands to the coding core is a
``NormativeConstraintSet`` of ``Constraint`` items (``normative_constraints.h``).
Two providers decide them against the final source
(``normative_evidence.h``): ``SourcePredicateProvider`` runs deterministic
predicates whose ``PredicateResult`` rests on ``SourceFact`` sites
(``normative_predicates.h``), and ``ProjectCheckProvider`` runs the project
checks bound to provisions by ``ConstraintCheckBinding`` and records each run
as ``ConstraintCheckEvidence``. Both produce ``NormativeEvidenceEvidence``.
``ConstraintStatus`` is the authoritative status of one constraint; notice
that it keeps the check's own reading, a ``CandidateFinding`` with
``POSSIBLE_*`` values, apart from the decisive predicate evidence and names
the ``authority`` the status rests on. ``ApplicabilityDeclaration`` is a
project's declaration that a provision applies or not.

.. _uml_classes_normative_mixed:

Mixed Orchestration
-------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-mixed.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-mixed.svg

.. rst-class:: center

*The mixed orchestrator and the record of one mixed turn*

``MixedOrchestrator`` (``normative/mixed/mixed_orchestration.h``) wraps the
``TaskController``: a normative pre-pass builds the packet, the coding core
implements, and the packet is checked on the final source. ``MixedRecord``
keeps the trace of one turn, every check (``mixed_record_check``) and every
project-check run. Notice its three verdict fields: ``implementation`` and
``normative`` are computed apart and ``verdict`` is their composite, so a
passing build never stands in for the normative status (see
:ref:`mixed_mode`).

.. _uml_classes_normative_standard:

Standards
---------

The ``standard/`` package is the largest of the four: the store of ingested
standards, the ``/standard`` operator actions, the answer policy of a
standards turn, retrieval, and the reviewed structure and semantics of
tables and bitfields. Several of its headers declare only functions and so
add no class: ``standard_profiles.h`` loads the per-standard role profile
into a ``RoleTaxonomy``, ``standard_scope.h``, ``standard_layout.h``,
``standard_query_expansion.h`` and ``standard_retrieval_policy.h`` hold free
functions; the licence of a document is the ``licensed_to`` field of its
ingestion manifest, set by ``StandardStore::set_licensee()``.

Store, binding and indexes
~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-store.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-store.svg

.. rst-class:: center

*The standard store, the binding it issues and the manifests it keeps*

``StandardStore`` (``standard_store.h``) owns one directory per standard and
revision (``StandardStoreRevision``): the corpus with its
``StandardIngestionManifest``, ingestion candidates, and three indexes, each
with its manifest (lexical, vector, cross-reference). ``binding()`` issues the
``StandardBinding`` a session is bound to; notice that it carries the
fingerprints of the corpus and of every index, so a stale binding is detected
rather than served. ``human_validation_status`` drives whether a revision
counts as reviewed. The option structs of ``standard_ingest.h`` and
``standard_crossrefs.h`` are shown without members.

Corpus schema and corpus review
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-corpus.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-corpus.svg

.. rst-class:: center

*Document units, their table structure, citations and the corpus review*

A corpus is a list of ``StandardDocumentUnit`` (``standard_schema.h``),
classified by ``standard_content_type``, ``standard_modality`` and
``standard_layout_kind``; a table row unit carries a
``StandardTableStructure`` of ``StandardSchemaStandardTableCell``.
``StandardCitation`` is what the ``cite`` tool returns. ``StandardReview``
(``standard_review.h``) draws a stratified sample of units, records a human
verdict per ``ReviewItem`` and reports whether blocking verdicts remain
(``approval_state()``).

/standard actions and tools
~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-operator.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-operator.svg

.. rst-class:: center

*The /standard operator, its command structs and the standards tool service*

``StandardOperator`` (``standard_commands.h``) is the state behind the
``/standard`` actions: which revision is bound, its companions, and the
candidate reports. The actions themselves are a table of
``standard_commands_action`` entries. ``StandardToolService``
(``standard_tools.h``) registers the model-facing tools ``search``,
``fetch``, ``cite`` and ``get_structure`` in the harness ``ToolRegistry``;
its handlers are static functions taking the service as ``self``.
``TerminalProgress`` (``standard_progress.h``) is the progress callback of
long store operations.

Answer policy of a standards turn
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-answer.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-answer.svg

.. rst-class:: center

*StandardAnswerPolicy and the ledgers it feeds from tool results*

``StandardAnswerPolicy`` (``standard_answer_policy.h``) runs a standards
turn: it injects the opening retrieval and boundary calls as ``Injection``
objects, feeds every tool result to five ledgers, the progress tracker and the
claim evidence, and in ``finalize()`` runs the guards over the answer. The many
``*_fired`` flags (elided in part) record which guard changed the answer, so
the trace explains it; see :ref:`guards`.

Retrieval
~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-retrieval.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-retrieval.svg

.. rst-class:: center

*Hybrid retrieval, its policy, results and evidence completion*

``StandardRetrieval`` (``standard_retrieval.h``) fuses a lexical and a vector
ranking under a ``StandardRetrievalPolicy``, whose fingerprint enters the
binding. ``Completion`` (``standard_evidence_completion.h``) widens a result
set along a ``RelationGraph`` of related units, scored by ``Bm25``. The
search option structs are shown, the index rebuild options without members.
See :ref:`retrieval`.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-embedding.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-embedding.svg

.. rst-class:: center

*Embedders, the vector matrix and the retrieval evaluation*

``StandardEmbedder`` (``standard_vector_index.h``) is the one abstract class
of these packages, derived from ``Object`` of ``src/common``: the
sentence-transformer embedder runs locally, and the offloaded one sends the
documents to the embedding worker while its ``local`` embedder still embeds
the queries (see :ref:`embedding-offload`). ``VectorMatrix`` (``vector_matrix.h``) maps the
stored vectors. The evaluation classes of ``standard_retrieval_eval.h``
measure recall and MRR per retrieval mode.

Table and bitfield structure
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-structure.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-structure.svg

.. rst-class:: center

*Extracted table and bitfield candidates, and diagram cells*

``StandardStructureSet`` (``standard_structure.h``) is what structure
extraction produces from the layout: table candidates made of rows and cells,
bitfield candidates made of bit labels and spans, and continuations across
pages. Three enums carry the confidence that later stages test:
``geometry_status`` of a table, ``provenance_quality`` of a cell and
``header_candidate`` of a row. ``Cell`` and
``diagram_geometry_independent_pair`` (``diagram_geometry.h``) read packet
diagram cells back out of the layout without combining their local ranges.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-structure-stores.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-structure-stores.svg

.. rst-class:: center

*Structure store, structure review and the structure access the tools use*

``StandardStructureStore`` persists a structure set with its
``StandardStructureManifest``. ``StandardStructureReview`` is the human
review of table candidates, by verdict and review dimension.
``StandardStructureAccess`` (``standard_structure_access.h``) is the read side
behind the ``get_structure`` tool; notice that it serves only definitions a
person approved, and refuses one whose evidence has moved since.

Bit ranges, words and packed sub-fields
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-ranges.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-ranges.svg

.. rst-class:: center

*Bit ranges stated in table cells and in normative prose*

A range printed in a cell becomes a ``StandardStatedBitRange``
(``standard_stated_range.h``) once ``Syntax`` has recognised it as a
``ParsedBitRange`` in a ``RangeContext``. Its enums are the evidence of
position: ``range_status``, ``range_domain``, and how the range agrees with
the ruler (``ruler_agreement``) and the drawn geometry
(``geometry_agreement``). A range stated in prose is a
``StandardNormativeRangeLink`` to a ``ProseFieldTarget``
(``standard_prose_range.h``); a reviewer's decision on it is a
``StandardReviewedLink``. ``syntax_kind`` and ``stated_order`` are shown
without literals.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-words.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-words.svg

.. rst-class:: center

*Word association, value-local pairs and packed sub-field slots*

``StandardWordAssociation`` (``standard_word_association.h``) places a
field in a word, by explicit index, label or geometric row, and lists
``FieldCandidate`` cells. ``StandardValuePair`` (``standard_value_pair.h``)
joins a high and a low ``StandardValueSegment`` whose ranges are local to the
value rather than the word (``coordinate_domain``).
``StandardSubfieldAssignment`` (``standard_subfield_assignment.h``) reads
prose that assigns parts of a quantity to slots and projects them to
``StandardPackedSlot`` entries.

Semantic model and approvals
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-semantic.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-semantic.svg

.. rst-class:: center

*Bitfield, field and packet definitions promoted from approved candidates*

``StandardSemanticSet`` (``standard_semantic.h``) holds the definitions
promoted from approved bitfield candidates. Each ``StandardFieldDefinition``
records where its position came from (``position_source``), and a
``StandardBitfieldDefinition`` declares itself partial
(``definition_completeness``) or structurally incomplete
(``structural_completeness``) instead of filling gaps; what it could not
place is kept as ``StandardUnresolvedWord`` and ``StandardUnresolvedLabel``
with an ``unresolved_cause``. ``StandardSemanticPosition`` is resolved from a
stated range, a prose link, a value segment or a packed slot. ``bit_order``
and ``semantic_role`` are shown without literals.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-approvals.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-approvals.svg

.. rst-class:: center

*Approval store, approval history and the semantic store*

``StandardApprovalStore`` (``standard_semantic_store.h``) records a
reviewer's ``StandardBitfieldApproval`` of a candidate, with a
``span_role`` per span and the reviewed prose links. Every approval is also
an append-only ``StandardApprovalEvent`` in the ``StandardApprovalHistory``
(``standard_approval_history.h``); ``approval_event_type`` and
``evidence_status`` tell a re-approval from a migrated one and whether the
approval was bound to review evidence. ``StandardSemanticStore`` persists the
semantic set with its ``StandardSemanticManifest``.

.. _uml_classes_normative_evidence:

Verification & Evidence
-----------------------

The ``evidence/`` package computes the implementation verdict of a turn and
keeps the ledgers the answer guards check against. Its enums drive the
verdicts: ``completion_verification_status``, ``check_status`` and
``contract_outcome``. Headers ``agent_recording.h``, ``evidence_bootstrap.h``,
``evidence_handles.h``, ``evidence_recovery.h`` and
``evidence_sufficiency.h`` declare functions only.

Implementation verdict
~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-verdicts.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-verdicts.svg

.. rst-class:: center

*Verification policy, verification evidence and the completion verdict*

``VerificationPolicy`` (``verification.h``) classifies every command a turn
runs into a ``verification_category`` and ``verification_coverage``, and
``evaluate_completion()`` reads the ``WorkingState`` to produce a
``CompletionEvaluation``. Notice that the evaluation rests on
``VerificationRecord`` entries of the task package, tied to a
``mutation_generation``: a check that ran before the last change no longer
counts (the final-state principle of :ref:`evidence_verdicts`).

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-contract.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-contract.svg

.. rst-class:: center

*The task contract and its evaluation*

A ``TaskContract`` (``task_contract.h``) lists the checks a task must pass.
``evaluate()`` matches each ``CheckSpec`` with the latest
``TaskContractObservation`` and yields a ``CheckResult`` per check; a result
older than the current generation is ``CHECK_STATUS_STALE``. The
``ContractEvaluation`` folds them into one ``contract_outcome``.

Implementation evidence
~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-implementation.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-implementation.svg

.. rst-class:: center

*Project commands, verification runs, diff evidence and line corrections*

``ProjectCommands`` (``project_build.h``) are the build and test commands of
a project and where each came from; ``agent_verification_run`` and
``agent_verification_project_run`` (``agent_verification.h``) record what was
run. ``DiffEvidenceService`` (``diff_evidence.h``) turns a git diff or a
checkpoint into ``DiffEvidence``, truncated to the model's context and kept
whole in the ``ResultStore``. ``line_references_correction``
(``line_references.h``) is one reference of an answer moved to the line that
holds its symbol.

Ledgers behind the answer guards
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_normative-ledgers.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_normative-ledgers.svg

.. rst-class:: center

*Evidence, clause, provenance and code ledgers and the guard results*

Each ledger records what the tool results of a turn established, so that a
guard can reject an answer that states more. ``EvidenceLedger``
(``evidence_guard.h``) holds the facts about fields and widths, including
``NormativeFact`` entries read from fetched units (``evidence_fetch.h``);
``ClauseLedger`` (``conformance_guard.h``) the clauses and provisions read;
``ProvenanceLedger`` the sources, URLs and paths seen; ``CodeReadLedger`` and
``CodeEvidenceLedger`` what code was read and which identifiers it contains.
``ProgressTracker`` (``evidence_progress.h``) stops a turn whose rounds bring
nothing new. ``Table`` (``evidence_graph.h``) regroups a table split across
units, and ``Member`` and ``Proof`` (``structural_entailment.h``) decide
whether a field's position is entailed by the other members of its record.
