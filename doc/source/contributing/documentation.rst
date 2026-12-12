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
     requirements.txt               Sphinx toolchain (local and CI)
     source/
       conf.py                      Sphinx configuration
       rstFlatTable.py              the ``flat-table`` directive
       index.rst                    the landing page
       <section>/*.rst              the chapters, one directory per section
       _static/theme_overrides.css  small readability overrides
       img/
         spear.drawio               editable pages generated from the spec
         SPEAR-<Page>.svg           vector figures used by the manual
     design/diagrams.json           canonical detailed diagram specifications
     design/architecture_overview.svg  canonical hand-laid-out overview
     design/generate_diagrams.py    deterministic renderer and freshness check

``doc/build/`` is generated: never edit it, never index it.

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

Sphinx and the RTD theme normally come from the system Python (``/usr/bin/sphinx-build``),
not from the ``client/`` virtualenv, which carries only the application's
runtime dependencies.  ``doc/requirements.txt`` lists the toolchain for anyone
who prefers an isolated environment:

.. code-block:: console

   $ pip install -r doc/requirements.txt

The documentation imports no project module, so a Sphinx toolchain and a
checkout are all a build needs.

Warnings are errors
===================

An incremental build skips the consistency check, so existing warnings do not
reappear without a clean build.  The strict build — the one CI runs, and the
one a release must pass — is:

.. code-block:: console

   $ cd doc && make clean && \
         sphinx-build -W --keep-going -b html -d build/doctrees source build/html

``-W`` turns every warning into an error: an extension that cannot reach its
native tool only logs a warning and drops the node, so without ``-W`` the
build succeeds while the diagrams are missing from the pages.  ``--keep-going``
reports every warning of the run instead of stopping at the first.

Publishing
==========

``.github/workflows/docs.yml`` installs ``doc/requirements.txt``, runs the
strict build on every push to ``main`` and on every pull request, and
publishes the result to GitHub Pages from ``main`` only: the published site is
the documentation of the current ``main``, and a pull request builds the
documentation without publishing it.

The version string
==================

``conf.py`` takes ``release`` from ``scripts/spearversion.sh``, the helper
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

   $ python3 doc/design/generate_diagrams.py
   $ python3 doc/design/generate_diagrams.py --check
   $ python3 doc/design/check_docs.py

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
image. Its 27 functional directory labels were checked against the actual
source package map. It is not regenerated by the diagram renderer. Its
tracked, editable source is ``doc/design/illustration_spec.json``, rendered
to the vector form ``SPEAR-Architecture-Illustration-01.svg`` by
``doc/design/render_illustration.py`` (``--check`` verifies freshness); edit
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
