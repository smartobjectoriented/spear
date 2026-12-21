.. SPEARKA documentation master file.

.. image:: img/spearka-logo.svg
   :align: center
   :width: 336px
   :alt: SPEARKA

.. toctree::
   :maxdepth: 3
   :numbered:
   :hidden:

   start/index
   overview/index
   uml/index
   using/index
   reasoning/index
   harness/harness
   model/model
   operations/index
   contributing/index

|


.. rst-class:: center

Specification-driven Platform for Embedded Agentic Reasoning with Knowledge and Adaptation
##########################################################################################

.. image:: img/REDS-HEIG-VD.png
   :align: center
   :width: 190px
   :target: https://reds.heig-vd.ch

|

SPEARKA is an engineering agent for specified systems. It keeps apart the agent
that changes code, the :term:`control plane` that confines it, the evidence of what it
did, the normative reasoning about a bound standard, and the compliance
evidence that judges a change — and computes its verdicts from that evidence on
the :term:`final source state`. Each turn is given the context of its own workspace —
rules, skills, knowledge, project metadata and external capabilities — selected
deterministically by workspace and request class.

.. rst-class:: left

Getting started
***************

- :ref:`Getting started <part_start>`: :ref:`Getting started <getting_started>`, :ref:`Running the images <container_run>`, :ref:`Using VS Code <vscode>`, :ref:`Installation <installation>`, :ref:`Containerised environment <container>`

.. rst-class:: left

Overview
********

- :ref:`Overview <part_overview>`: :ref:`Introduction <introduction>`, :ref:`Architecture <architecture>`, :ref:`Glossary <glossary>`

.. rst-class:: left

UML model
*********

- :ref:`UML model <part_uml>`: :ref:`Reading the diagrams <uml_conventions>`, :ref:`Deployment <uml_deployment>`, :ref:`Packages and components <uml_components>`, :ref:`Control plane <uml_classes_control>`, :ref:`Coding core and models <uml_classes_core>`, :ref:`Confined execution path <uml_classes_harness>`, :ref:`Retrieval, context and state <uml_classes_data>`, :ref:`Standards, norms and evidence <uml_classes_normative>`, :ref:`Common library and tools <uml_classes_support>`, :ref:`Interactions <uml_sequences>`, :ref:`States and activities <uml_states>`

.. rst-class:: left

Using SPEARKA
*************

- :ref:`Using SPEARKA <part_using>`: :ref:`spearka-chat <usage>`, :ref:`Projects and corpora <projects>`, :ref:`Retrieval <retrieval>`, :ref:`Context selection <context_selection>`, :ref:`Context <context>`, :ref:`Workspace knowledge <knowledge>`, :ref:`External capabilities <capabilities>`, :ref:`The index as an MCP server <mcp_server>`, :ref:`Supervision <supervision>`, :ref:`Web research <web_research>`, :ref:`Configuration reference <configuration>`

.. rst-class:: left

Request modes and evidence
**************************

- :ref:`Request modes and evidence <part_reasoning>`: :ref:`Implementation mode <implementation_mode>`, :ref:`Normative mode <standards>`, :ref:`Mixed mode <mixed_mode>`, :ref:`Evidence and verdicts <evidence_verdicts>`, :ref:`Normative answer guards <guards>`, :ref:`The bound-session change workflow <workflow>`

.. rst-class:: left

The execution path
******************

- :ref:`The execution path <harness>`: :ref:`Tool execution harness <tool_harness>`, :ref:`Security model <security_model>`, :ref:`Network <network>`, :ref:`Final harness audit <final_harness_audit>`, :ref:`Runtime internals <harness_internals>`, :ref:`Exploration, progress and learning <exploration>`

.. rst-class:: left

The model and its weights
*************************

- :ref:`The model and its weights <model>`: :ref:`Setting up an inference host <inference_host>`, :ref:`Model serving <model_serving>`, :ref:`Model backends <backends>`, :ref:`Rebuilding the runtime <runtime_bootstrap>`, :ref:`Training and fine-tuning <training>`, :ref:`Model history and what it cost <model_history>`

.. rst-class:: left

Operations and reference
************************

- :ref:`Operations and reference <part_operations>`: :ref:`Operations <operations>`, :ref:`Troubleshooting <troubleshooting>`, :ref:`Testing <testing>`, :ref:`Directory layout <directory_layout>`

.. rst-class:: left

Contributing
************

- :ref:`Contributing <part_contributing>`: :ref:`Coding conventions <coding_conventions>`, :ref:`Development flow <dev_flow>`, :ref:`Release process <release_process>`, :ref:`Documentation <documentation>`


To edit the documentation and to use the correct underlying policy, you can read `this documentation style guide <https://documentation-style-guide-sphinx.readthedocs.io/en/latest/style-guide.html>`_.
