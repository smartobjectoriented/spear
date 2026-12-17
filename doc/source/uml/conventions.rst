.. _uml_conventions:

====================
Reading the diagrams
====================

The chapter follows the code: every class, member, file and process a
diagram names exists under that name in the source tree, and the prose
under a diagram cites the files it was drawn from.  A diagram shows what
carries the design, not every member: an empty box is a class whose members
are left out, not one without any.

Views
-----

* :ref:`uml_deployment` — where SPEAR runs: the workstation, the container
  and its image tiers, the inference host and the registries.
* :ref:`uml_components` — the source packages and the dependencies between
  them, taken from the ``#include`` graph, and the executables of ``bin/``.
* The class diagrams, one page per group of functional blocks of
  :ref:`architecture`: :ref:`uml_classes_control`, :ref:`uml_classes_core`,
  :ref:`uml_classes_harness`, :ref:`uml_classes_data`,
  :ref:`uml_classes_normative` and :ref:`uml_classes_support`.
* :ref:`uml_sequences` — the main interactions, traced along the call path.
* :ref:`uml_states` — the lifecycles kept in the code, and the activities
  of the image build and the change workflow.

Notation
--------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/conventions-notation.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/conventions-notation.svg

.. rst-class:: center

*The notation of the class diagrams*

The code is C++11: a ``struct`` or a ``class`` is drawn as a class with the
operations its header declares, static ones (``Strv::create``) included.
Composition (filled diamond) is a member held by value or owned; aggregation
(open diamond) is a pointer or a reference to an object owned elsewhere; a
dashed arrow is a use, such as a parameter or a local.  Classes of another
package appear in a grey frame with their name only.  Where a header holds
free functions rather than a class, a box stereotyped ``«header»`` lists the
ones that carry the design.  Packages are named by
their directory under ``src/client`` (``agent``, ``harness/execution``…), or
``common`` for ``src/common``.

A class, struct or enum in a diagram is a link: it opens its page in the
`class reference <https://smartobjectoriented.github.io/spear/api/>`_, with all its members, their comments,
its inheritance and the source.  How the diagrams are made is in
:ref:`documentation`.
