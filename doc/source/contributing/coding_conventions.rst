.. _coding_conventions:

SPEARKA coding conventions
##########################

These are descriptions, not aspirations: each one was measured on the tree as
it stands, and the figure is given so that a later reader can check whether
it still holds rather than take it on trust. There is no formatter
configuration in the repository — no ``.clang-format``, no pre-commit hook —
which is deliberate. A convention that only a tool enforces is one nobody has
to understand.

Language and layout
*******************

C++11 (``-std=c++11``), built by CMake with ``-Wall -Wextra``
(``SPEARKA_WERROR=ON`` makes the warnings errors).  One functional block is one
directory, and one module is a source file in it with its header at the same
place under ``src/include`` (``src/client/harness/tool_router.cpp``,
``src/include/client/harness/tool_router.h``).  Includes are rooted at
``src/include`` and use angle brackets: ``#include
<client/harness/tool_router.h>``.  What every module shares — strings,
values, JSON, files, processes, HTTP, regular expressions — is the common
library, ``src/common/`` (``<common/sp.h>`` and the ``sp_*.h`` it is split
into).

Each program is one directory of its component named after its executable,
``src/client/spearka-chat/`` for ``bin/spearka-chat``; ``main()`` ends its
principal file, declared ``SP_PROGRAM``.  A command a program runs is an
entry function of a block, named in the program's table of commands.

Style
*****

Linux kernel style: tabs eight columns wide, braces on the same line except
for functions and classes, ``snake_case`` for functions, members and
variables, ``CamelCase`` for classes, declarations at the top of a block, a
blank line after a block of declarations and before a ``return``.  No
``typedef`` for structures (``sp_val`` is the one exception).

Lines stay within 100 columns.  About one line in ten passes 80; one in two
hundred and fifty passes 100, almost all long string literals and table rows
where breaking would cost more than it buys.

Rationale: two files side by side on a laptop, and a diff in a terminal, both
fit without wrapping. Wrapped diffs are where review stops being careful.

JavaScript follows the same layout: tabs, a function's brace on its own line,
one statement per line, one declaration per line, no braces around a single
statement.  Names are in ``camelCase``, as in the interfaces it uses.

Comments
********

Every file opens with its SPDX line and a short comment saying what the module
is for.  Every function has a Doxygen comment — a public one at its
declaration in the header, a ``static`` one at its definition — and so does
every class, structure and enumeration.  A method is documented at its
declaration in the class and again at its definition:

.. code-block:: c++

   /**
    * @brief Authorises one tool call and records what it did.
    *
    * @param call_id  Identifier of the call in the model's message.
    * @return The tool's JSON answer; NULL with a pending error on failure.
    * @exception ValueError when the arguments are not a JSON object.
    */

   char *run(const char *call_id);

Leave a blank line between a comment block and the code it introduces, inside
function bodies too:

.. code-block:: c

   /*
    * A command's relative paths are judged from where it runs, not from the
    * root: `cd board && echo > x` must be refused exactly where the same
    * write by full path would be.
    */

   directories = stage_directories(words, cwd ? cwd : ".");

The blank line is what makes the block read as a paragraph about the code
rather than as a label glued to one line.

Write comments about the *decision*, not about the mechanism. The mechanism
is visible in the code underneath; why it was chosen, and what went wrong
when it was not, is not. A comment that says what a line does earns nothing
and rots at the first edit; one that records the failure a line prevents
survives being moved.

Errors and memory
*****************

A function that fails raises an exception object and returns its sentinel —
``NULL`` for a pointer, ``-1`` for an ``int`` — and the caller tests and
propagates it, or inspects and clears it:

.. code-block:: c

   text = sp_fs_read_text(path);
   if (!text) {
           if (!sp_err_is(&FileNotFoundError))
                   return NULL;

           sp_err_clear();
           text = "";
   }

The Doxygen comment names what a function raises (``@exception``).  Memory is
managed by the Boehm garbage collector: allocations are not freed by hand
(``SPEARKA_GC=OFF`` builds a variant that never frees, for runs under a
sanitizer).

File headers
************

A new C++ file opens with its SPDX line, then the copyright line, then the
comment saying what the module is for:

.. code-block:: c++

   /* SPDX-License-Identifier: Apache-2.0 */
   /* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */

**An existing header is never rewritten.** Whoever it names stays named, in
the form it already has — ``Copyright (C) 2014-2017 Daniel Rossier``, ``REDS
Institute from HEIG-VD``, anything else. The only permitted change is the
year, and only when you actually changed the file: extend the range to the
current year (``2014-2017`` → ``2014-2026``), or turn a single year into a
range (``2017`` → ``2017-2026``).

Never replace the holder, never drop a name, never modernise the wording.
Attribution is a record of who did the work, and a record that gets tidied is
no longer a record.

Naming
******

Modules are nouns for what they hold (``tool_registry``, ``answer_scope``,
``evidence_handles``).  A module's main type is a class named after it,
``ToolRegistry``, whose operations are its members: ``registry->register_()``,
the constructor ``ToolRegistry::create()``, a constant ``TOOL_REGISTRY_...``.
A free function left in a module still carries its prefix.  A predicate
returns a ``bool`` and reads as one at the call site —
``answer_scope_withholds_local_tools(scope, standard_bound)`` — so that a
condition can be read aloud.

Classes
*******

Plain C++: classes, single inheritance, virtual methods.  No multiple
inheritance, no templates of our own, no exceptions; the standard library
where it fits.

- Every functional block has at least one class.  A type with operations of
  its own is a class; a record of plain fields stays a ``struct``.
- A family of implementations is an abstract base with pure virtual methods
  and classes deriving from it, each method marked ``override``
  (``ModelBackend``, ``SessionStore``, ``TraceRecorder``, ``Host``,
  ``CapabilityProvider``, ``RuntimeObserver``).  An operation an
  implementation may leave out is a virtual with the default behaviour, not
  a pointer tested for ``NULL``.  ``dynamic_cast`` replaces a kind field.
- Polymorphic classes derive from ``Object`` (``<common/sp_core.h>``): a
  virtual destructor and an ``operator new`` that allocates on the collected
  heap, so that ``new SpearkaHost()`` is zeroed and never freed by hand.
- A constructor is a static ``create()``.  An operation that accepts a
  ``NULL`` object, or is taken by address, stays a static member taking the
  object as its first parameter.
- Code both components need lives in ``src/common`` as a class of its own:
  ``EmbedProtocol`` is the wire format the embedding worker and its clients
  share.

Objects live on the garbage-collected heap and their destructors do not
run.  A ``std::`` container inside one would never release its own storage,
so collections stay the runtime's own (``Vec``, ``Map``, ``Set``, ``Strv``)
and the standard library is used where its objects live on the stack
(``std::atomic``, ``std::initializer_list``).

Vendored code
*************

``agent/hermes/`` is code copied from Hermes Agent under its MIT licence. It
keeps its upstream form — each module names its upstream path in its header,
and nothing is changed unless that header says so — and
``THIRD_PARTY_NOTICES.md`` records the provenance. These conventions do not
apply to it.

Fail-closed, in code
********************

The rule that governs the :term:`harness` governs its source too. A branch that
cannot make a check raises or refuses; it does not log and continue. If you find
yourself writing a fallback that is *almost* as safe, the fallback is the
bug: see :ref:`the security model <security_model>` for what that costs when
it is got wrong.
