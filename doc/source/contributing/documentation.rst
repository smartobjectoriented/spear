.. _documentation:

Documentation
#############

How this manual is laid out, built, published and illustrated.

Layout
******

::

   doc/
     README                         the shared configuration and what differs
     Makefile                       make html | latexpdf | clean | …
     source/
       index.rst                    the landing page
       <section>/*.rst              the chapters, one directory per section
       _static/theme_overrides.css  small readability overrides
       img/
         spear.drawio               editable pages generated from the spec
         SPEAR-<Page>.svg           vector figures used by the manual
     design/diagrams.json           canonical detailed diagram specifications
     design/architecture_overview.svg  canonical hand-laid-out overview
     design/generate_diagrams.[ch]  deterministic renderer and freshness check
     design/check_docs.[ch]         the offline preflight (spear-tools check-docs)
     requirements.txt               the Sphinx toolchain (local and CI)
     Doxyfile                       the class reference, built into api/
     utils/uml.py                   renders the UML chapter's diagrams
     utils/plantuml.jar             PlantUML, which uml.py runs
     source/uml/diagrams/*.puml     the UML chapter's diagrams
     source/uml/svg/*.svg           their renders, versioned with them
     source/conf.py                 Sphinx configuration
     source/rstFlatTable.py         the ``flat-table`` directive

``doc/build/`` is generated: never edit it, never index it.

The generator is the one exception to the C++ code base: Sphinx, its
configuration and its local extension are Python, laid out as in the sibling
projects' manuals.

The Sphinx configuration is the one shared by the sibling projects' manuals,
taken verbatim so they build and look the same; ``doc/README`` lists the few
places where SPEAR's differs.  Do not add project-specific styling or options.

Writing a page
**************

* Every page carries a label (``.. _name:`` above its title), so a reference
  to it can be a ``:ref:`` that breaks the build if its target disappears.
* Cross-references are absolute (``:doc:`/harness/sandbox```), and so are
  image paths (``/img/SPEAR-Layout.svg``): a relative reference changes
  meaning with the directory of the page that writes it.
* ``index.rst`` follows the shared landing page: the logotype, one hidden
  numbered toctree, a centred title, and sections that list ``:ref:`` links.
  Prose belongs in the chapters.

Building
********

.. code-block:: console

   $ cd ~/spear/doc
   $ make html                 # -> build/html/index.html
   $ make latexpdf             # -> build/latex/SPEAR.pdf
   $ xdg-open build/html/index.html

Every target runs ``sphinx-build``; ``doc/requirements.txt`` is the toolchain
it needs (``pip install -r doc/requirements.txt``, in a virtual environment).
The documentation reads no project code, so the toolchain and a checkout are
all a build needs.

Warnings are errors
===================

An incremental build skips the consistency check, so existing warnings do not
reappear without a clean build.  The strict build — the one CI runs, and the
one a release must pass — is:

.. code-block:: console

   $ rm -rf doc/build && sphinx-build -W --keep-going -b html doc/source doc/build/html

``-W`` turns every warning into an error: an extension that cannot reach its
native tool only logs a warning and drops the node, so without ``-W`` the
build succeeds while the diagrams are missing from the pages.  ``--keep-going``
reports every warning of the run instead of stopping at the first.

Publishing
==========

``.github/workflows/docs.yml`` runs the strict build on every push to ``main`` and on every pull request, and
publishes the result to GitHub Pages from ``main`` only: the published site is
the documentation of the current ``main``, and a pull request builds the
documentation without publishing it.

The version string
==================

``doc/source/conf.py`` takes ``release`` from ``scripts/spearversion.sh``, the helper
behind the entry points' release banner, so the documentation is never bumped
by hand (:ref:`release_process`).

.. _doc-diagrams:

Diagrams
********

The architecture figures are defined in ``doc/design/diagrams.json``.
Each page has a title, subtitle, typed boxes, grid positions, directed edges
and a scope note. The renderer produces both the editable multipage
``source/img/spear.drawio`` and the matching SVG figures. This keeps the
diagram source and Sphinx output synchronized without a GUI or a font
installation. The old PNG exports are superseded by the SVG figures.

.. code-block:: console

   $ spear-tools generate-diagrams
   $ spear-tools generate-diagrams --check
   $ spear-tools check-docs

Edit the JSON specification and regenerate both formats in the same change.
The draw.io pages remain editable for inspection and design exploration;
transfer any manual changes back into the canonical specification before
regenerating. Check the rendered diagrams in the Sphinx HTML output.
The offline preflight checks XML, freshness, explicit references, toctree reachability and basic diagram geometry. It does not replace the strict Sphinx build or establish semantic accuracy.
The optional LaTeX/PDF build may require an SVG converter on the build host.

The pages cover the overview, infrastructure, deployment, request routing,
runtime components, harness, security, sandbox, network, resources, source
layout, testing, bound workflow, evidence, MIXED, exploration and supervision.
The old standalone raster overview is retained as a historical asset but is
not used as the current architecture.
The opening Architecture illustration,
``SPEAR-Architecture-Illustration-01.png``, is the approved generated raster
image. Its 32 functional directory labels were checked against the actual
source package map. It is not regenerated by the diagram renderer: when the
architecture changes, edit the raster in its own style, at the same width,
in the same change as the spec. Its
tracked, editable source is ``doc/design/illustration_spec.json``, rendered
to the vector form ``SPEAR-Architecture-Illustration-01.svg`` by
``spear-tools render-illustration`` (``--check`` verifies freshness); edit
the spec and re-render in the same change. The earlier untracked base64
installer that first shipped the raster is not the source of truth and is no
longer referenced.
The technical overview ``SPEAR-Architecture-01.svg`` is copied from the
canonical vector source ``doc/design/architecture_overview.svg`` by that
renderer and remains in the Source architecture section. The detailed
package map remains editable in the multipage draw.io file. The earlier
``SPEAR-Architecture-Illustration.png`` is retained as a historical asset.
The raster illustration is explanatory; the technical diagrams and source
code are authoritative for exact control flows.

When a component is added, renamed or moved, update the source architecture
map, the overview's directory labels and the Directory layout chapter in
the same change. The offline preflight checks that the overview and package
map name exactly the same nonempty source directories.

UML diagrams
************

The UML chapter (:ref:`part_uml`) is written in PlantUML: one file per
diagram under ``doc/source/uml/diagrams/``, which starts with
``!include style.iuml`` for the shared look.  ``doc/utils/uml.py`` renders
them all in one PlantUML run (Java and graphviz's ``dot``), into
``doc/source/uml/svg/``, and adds to every class, struct and enum a link to
its page in the class reference; the pages embed those files, so Sphinx
itself runs no PlantUML and the links work:

.. code-block:: console

   $ doc/utils/uml.py            # after changing a diagram
   $ doc/utils/uml.py --check    # what CI runs: is every render current?

A diagram names classes, members and files as the code does, so a change
that renames or moves one updates the diagram, and its render, in the same
change.  The page shows it with three ``raw`` blocks, as the existing
ones do, and an image for the PDF.

The class reference is Doxygen's (``doc/Doxyfile``), from the comments every
function and class already carries.  CI builds it into ``api/`` next to the
manual, and the diagrams link to that published copy, so that they work from
a local build as well.  To build it locally:

.. code-block:: console

   $ doxygen doc/Doxyfile        # -> doc/build/html/api/index.html
