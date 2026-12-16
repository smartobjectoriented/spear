.. _uml_classes_support:

=======================================================
Classes: common library, training, evaluation and tools
=======================================================

The packages on this page are not on the request path of a coding task.
``src/common`` is the foundation every other package is built on; the
others turn recorded sessions into training data (``training``), measure
the agent (``eval``, ``benchmarks``), build the documentation and the
images (``src/tools``), and encode texts on the server
(``src/server/embed``).

Two drawing conventions are used below besides plain UML. A box marked
**H** with the stereotype ``«header»`` (or ``«program»``) stands for the free
functions of a header or a source file, which the coding conventions keep
where a type would add nothing (see :ref:`coding_conventions`). A class
stereotyped with a ``.cpp`` file name is declared in that source file
rather than in a header. Boxes in a frame named after another package are
references, drawn by name only.

The following boxes are shown without members, deliberately: ``cp_ids``,
``blake2b``, ``sp_atomic_opts``, ``sp_copytree_opts``, ``sp_disk_usage``,
``sp_args_arg`` (only forward-declared in its header),
``render_illustration_colours`` (same fields as
``generate_diagrams_colours``), ``entailment_facts_for_opts``,
``trajectory_episodes_episode_from_row_opts``, ``ServerTokenizer``,
``ServerChatTemplate`` and ``encode_job``.

Common library
--------------

``src/common`` (headers in ``src/include/common``, all included by
``<common/sp.h>``) is a C++11 runtime modelled on the parts of the Python
standard library that SPEAR needs. Its types are plain classes whose
constructor is a static ``create()``; objects live on the garbage-collected
heap, and failures are reported through a per-thread pending exception
rather than C++ exceptions.

.. _uml_classes_support_core:

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-common-core.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-common-core.svg

.. rst-class:: center

*Core of the common library: Object, exceptions, strings, collections and sp_val*

``Object`` (``sp_core.h``) is the root of every polymorphic class in SPEAR:
its ``operator new`` allocates on the collected heap. An exception type is
an ``sp_exc_type`` record chained to its base, so ``sp_err_is()`` tests a
subclass the way Python's ``except`` does; ``sp_raise()`` sets the pending
error, and the caller returns ``NULL`` or ``-1``. The collections are
``Strv`` (strings), ``Vec`` (pointers), ``Map`` (string keys, insertion
order) and ``Set``, which is a ``Map`` by value. ``sp_val`` is the dynamic
value — JSON-shaped, with a list or dict held in a ``Vec`` or ``Map`` — that
nearly every interface between packages passes; ``sp_json_loads()`` and
``sp_json_dumps()`` live with it in ``sp_val.h``.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-common-text.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-common-text.svg

.. rst-class:: center

*Regular expressions, sequence matching and text wrapping*

``Re`` wraps a compiled PCRE2 pattern with the ``re`` module's interface;
every search returns a ``Match`` that points back at its ``Re``. The
``_p`` statics compile through the cache of ``Re::compile()`` and search
in one call. ``Matcher``
(``sp_difflib.h``) is ``difflib.SequenceMatcher``: it owns its matching
blocks and opcodes, which come back as small arrays of plain structs.
``sp_text_wrap_opts`` configures ``sp_text_fill()`` in ``sp_text.h``.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-common-values.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-common-values.svg

.. rst-class:: center

*Time, URLs, hashing and random numbers*

These value classes have no relations among themselves. ``Datetime`` is a
value type (returned by value, not allocated); ``Url`` holds the six parts
of a split URL with the quoting and query-string helpers as statics.
``Hash`` and ``Hmac`` wrap OpenSSL; ``Hash`` embeds a ``blake2b`` state
for its own BLAKE2b, keyed or not; ``Random`` is a seeded
Mersenne Twister, kept apart from the ``sp_token_*`` secrets functions.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-common-system.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-common-system.svg

.. rst-class:: center

*Files, processes and threads*

File access is almost entirely free functions in ``sp_fs.h``, with option
and result structs (``sp_stat``, ``sp_walk_entry``, ``sp_atomic_opts``…)
instead of long parameter lists. ``Popen`` owns two ``stream`` buffers for
the child's standard output and error; ``sp_proc_run()`` is the one-shot
form that returns an ``sp_proc_result``. The thread primitives follow
Python's ``threading`` module; most operations are statics taking the
object first, so that they accept a ``NULL`` object as the conventions
require.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-common-net.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-common-net.svg

.. rst-class:: center

*HTTP client and server, IP addresses, SQLite and the embedding wire format*

The HTTP client is a request object passed to ``sp_http_request()``;
streaming answers go through callbacks on ``HttpReq``, and ``Sse`` parses
server-sent events from them. ``Httpd`` serves each connection by calling
one handler with an ``HttpdReq`` and an ``HttpdResp``. ``Sql`` and
``SqlCursor`` mirror ``sqlite3``, with rows as ``sp_val``. ``EmbedProtocol``
is the shared wire format of the embedding worker and its clients
(:ref:`embedding-offload`); it has only statics, so both sides encode and
decode with the same code.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-common-app.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-common-app.svg

.. rst-class:: center

*Program entry, argument parsing, logging and the terminal*

``sp_app_run_commands()`` dispatches a multi-command program on a table of
``sp_command`` records and returns the subcommand's status;
``spear-tools`` is built that way (see :ref:`uml_classes_support_tools`), and
so is ``spear-chat``, whose command groups are tables of their own.
``sp_app_list_commands()`` prints a table for ``-h``, and an entry that reads
its own arguments answers ``-h`` through ``sp_app_help()`` before anything
else. A program with one entry calls ``sp_app_init()`` and returns the entry's
status from ``main()``, which ``SP_PROGRAM`` makes weak so that a test linking
the same library brings its own. ``sp_app_config_dir()`` and
``sp_app_state_dir()`` give the per-user configuration and state
directories (``SPEAR_CONFIG_DIR``, ``SPEAR_STATE_DIR``, else the XDG ones),
apart from the checkout that ``sp_app_root()`` names.
``Args`` is ``argparse``: it owns three
``ArgsGroup`` objects (positionals, optionals, subparsers), and the parsed
namespace is an ``sp_val`` dict read with ``Args::get_str()`` and its
siblings. ``Logger`` is obtained by name from ``sp_log_get()``.
``TermSpinner`` drives its animation through a ``TermTicker`` thread.
``sp_shlex.h`` and ``sp_test.h`` declare no type and are not drawn.

Training
--------

``training`` (``src/client/training``) is the offline training path
described in :ref:`training`: it records each task as an episode, derives
SFT and preference datasets from the episodes, checks that they are ready,
freezes a bundle and runs an Axolotl job on a remote host.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-training-capture.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-training-capture.svg

.. rst-class:: center

*Episode capture: the recorder, the store and the episode model*

``TrainingRecorder`` (``training_data.h``) is fed by the task loop: a
model turn is opened and closed around each model call, and each tool
result is attached to it. ``finalize()`` asks ``TrainingEligibilityPolicy``
for a ``training_eligibility`` and builds the ``TrainingEpisode``, which
``TrainingStore`` writes under its ``episodes`` directory. An episode is
composed of ``TrainingTurn`` objects, each composed of ``TrainingToolCall``
objects. Every record goes through ``TrainingRedactionPolicy`` before it is
stored.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-training-import.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-training-import.svg

.. rst-class:: center

*Governance of episodes and import of external trajectories*

``TrainingDataGovernancePolicy`` (``training_governance.h``) decides per
episode whether it may be trained on, and which split group it belongs to;
its ``GovernanceDecision`` carries the reasons. ``trajectory_episodes.h``
converts rows of an external trajectory file into episodes, and
``training_promotion_promote()`` uses it to promote one row, with the
outcome in a ``PromotionDecision``.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-training-sft.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-training-sft.svg

.. rst-class:: center

*Supervised fine-tuning dataset*

``SftDatasetBuilder`` (``sft_dataset.h``) reads the store, lets
``SftSelectionPolicy`` pick the turns worth imitating, and returns an
``SftBuildResult`` of ``SftSample`` objects; ``materialize()`` writes them
to disk. ``SplitConfiguration`` (``training_splits.h``) assigns each split
group to train, validation or test, so that turns of one group never cross
splits.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-training-preference.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-training-preference.svg

.. rst-class:: center

*Preference dataset: paired and unpaired samples*

``PreferenceDatasetBuilder`` (``preference_dataset.h``) labels each turn
with ``OutcomeLabelPolicy`` and records it as a ``TurnObservation`` in its
``DecisionContextIndex``. A chosen and a rejected completion of the same
decision context become a ``PreferenceCandidate`` (the ``paired_dpo``
profile); a single labelled completion becomes an
``OutcomePreferenceSample`` (the ``unpaired_outcome`` profile).

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-training-readiness.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-training-readiness.svg

.. rst-class:: center

*Readiness of the data for each training stage*

``TrainingReadinessEvaluator`` (``training_readiness.h``) runs both dataset
builders against the thresholds of ``TrainingReadinessPolicy`` and returns
a ``TrainingReadinessReport`` with one ``TrainingStageReadiness`` per stage
(SFT, unpaired and paired preference). ``TrainingReadinessIndex`` is the
incremental summary the task controller updates as each episode is saved.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-training-bundle.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-training-bundle.svg

.. rst-class:: center

*Freezing a training bundle*

``TrainingBundleBuilder::freeze()`` (``training_bundle.h``) re-checks
readiness, validates the samples against the model's chat template through
a ``TrainingBundleTokenizer``, writes the Axolotl configurations produced
by ``AxolotlConfigGenerator`` and records a ``FrozenDatasetSnapshot`` of
what went in. ``TrainingBundleConfiguration`` aggregates the model,
Axolotl, readiness, governance and split settings. ``TrainingBundleTokenizer``
is abstract; ``ServerTokenizer`` implements it over the HTTP API of a model
server.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-training-jobs.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-training-jobs.svg

.. rst-class:: center

*Training control, jobs and launchers*

``TrainingController`` (``training_controller.h``) is the façade the CLI
calls: ``prepare()`` freezes a bundle, ``start()`` launches a job, and
``doctor()`` checks the local and remote hosts through the ``models``
package. ``TrainingJobStore`` persists ``TrainingJob`` records and their
status transitions. ``TrainingLauncher`` is the abstract launcher;
``SshTrainingLauncher`` implements it by running commands on the training
host through a ``TrainingLauncherCommandRunner``. ``TrainingResourceHandoff``
stops the inference service on the shared GPU before a job and restores it
afterwards, holding a ``TrainingResourceLease`` meanwhile.

The entry points ``training_main.h``, ``training_export.h`` and
``preference_export.h`` declare only a ``main`` function each and are not
drawn.

Evaluation
----------

``eval`` (``src/client/eval``) holds the offline evaluations: the
abstention corpus and the benches of capabilities, knowledge, model tool
use, skill gating and embedders. Most of ``eval/abstention`` is free
functions (``assemble.h``, ``harvest.h``, ``pressure.h``, ``shapes.h``,
``validate.h`` and the others declare no type); only its types are drawn.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-eval-abstention.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-eval-abstention.svg

.. rst-class:: center

*Abstention corpus: scenarios, synthetic tools and preference pairs*

A ``Scenario`` (``eval/abstention/corpus.h``) is a question over synthetic
standard text: ``Unit`` and ``Structure`` objects it aggregates, the facts
it supports and the facts that must remain unresolved. ``SyntheticTools``
answers the model's search, fetch and cite calls from one scenario, so a
run never touches a real corpus. A ``PairSpec`` names the
``build_pairs_builder`` that generates the scenario of a preference pair
from a ``Family``; ``BuildPairsTokenizer`` renders the pairs with the
model's chat template.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-eval-benches.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-eval-benches.svg

.. rst-class:: center

*Benches of capabilities, knowledge, model tool use, skill gating and embedders*

The benches are classes of statics, each with its own ``main()``.
``CapabilitiesBench`` and ``KnowledgeBench`` measure token cost, discovery
and latency against a served model, from the cases of ``Catalog`` and of
``knowledge_bench_case``. ``ModeluseHarness`` runs questions through a real
``ToolRegistry``. The skill-gate bench compares requests to ``Skill``
triggers with the ``StoreEmbedder``, and ``bench_embedders.h`` scores
candidate embedding models over a ``VectorStore`` collection.
``run_eval.h`` declares only an entry point.

Benchmarks
----------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-benchmarks.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-benchmarks.svg

.. rst-class:: center

*Coding benchmarks: tasks, ablation configurations and scores*

``benchmarks`` (``src/client/benchmarks``) runs coding tasks end to end
under ablation settings. A ``BenchmarkTask`` (``tasks.h``) carries its
fixture files, expectations and optional ``MemoryFixture`` objects, whose
scope is a ``memory_scope`` of the ``state`` package. ``runner_run_one()``
runs one task under one ``AblationConfig``; ``scoring_score_task()``
checks the result, including the acceptance tests, into a ``TaskScore``.
``benchmarks.h`` declares only functions, as does ``acceptance_child.h``,
the entry of ``spear-chat acceptance-child``.

.. _uml_classes_support_tools:

Tools
-----

``spear-tools`` (``src/tools/spear-tools/tools.cpp``) is one executable with
a table of eleven ``sp_command`` entries; each entry calls the ``main()`` of
a design or docker tool.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-tools-design.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-tools-design.svg

.. rst-class:: center

*spear-tools design commands*

The design tools (``src/tools/design``, headers in
``src/include/tools/design``) are classes of statics. ``GenerateDiagrams``
lays out and renders the architecture diagrams from their specification
(see :ref:`doc-diagrams`), ``RenderIllustration`` renders the
architecture illustration, ``CheckDocs`` is the offline documentation
preflight, which calls ``GenerateDiagrams::main()`` with ``--check`` in the
same process, and ``GenIdentity`` and ``IdentityProof`` emit the logo and its
proof page.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-tools-docker.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-tools-docker.svg

.. rst-class:: center

*spear-tools docker commands*

The docker tools (``src/tools/docker``) stage what an image contains: the
corpora, standards, knowledge, rules and skills, the exported index
collections and the derived project registry. They are free functions
around two types: ``StageCorporaExcluder`` filters the paths of a corpus
tree, and ``stage_standards_document`` pairs a standard's path with its
parsed body.

Embedding worker
----------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_support-embed.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_support-embed.svg

.. rst-class:: center

*The embedding worker spear-embed-server*

``EmbedServer`` (``src/server/embed/worker.cpp``, header
``src/include/server/embed/worker.h``) reads one ``EmbedProtocol`` request
on standard input, encodes the texts through the host's
OpenAI-compatible ``/v1/embeddings`` endpoint, and writes the vectors on
standard output. It only chooses the device and the endpoint: the model,
prefix, sequence cap and normalisation come in the request. The batches of
one request are shared between threads through an ``encode_job``. On the
client side, ``embedding_protocol_request()`` and
``embedding_protocol_response()`` in ``retrieval`` speak the same format.
