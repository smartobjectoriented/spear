.. _web_research:

=============
Web research
=============

A turn can find and read public web material without leaving the chat process.
Two native tools do this — ``search_internet`` finds pages, ``fetch_url`` reads
one — and they are deliberately split from the sandboxed terminal: reading a
specification is one fixed, read-only operation, not an arbitrary program the
model composes.  The operator's ``!web <query>`` command uses the same search
provider.

The pair
========

``search_internet``
   A focused query returns titles, absolute source URLs, snippets and — when
   the provider supplies it — provider-supplied date/age metadata.  It returns leads, not
   verified page contents.

``fetch_url``
   One URL as text: HTML (script and style removed), a PDF read in slices, or
   plain text. PDF extraction is paged; ``pages="61-120"`` asks for a range.
   HTML and text extraction are character-bounded. The coding-core schema is
   read-only and does not accept ``save_as``; the legacy registered tool may
   support a separately authorized download.

Both run in the chat process rather than in the sandboxed shell.  That is a
deliberate split, not a hole: the capability policy governs the arbitrary
programs the model composes, while these are fixed read-only operations whose
boundary is written in the code (``src/client/harness/web/web_search.cpp``,
``src/client/harness/web/web_fetch.cpp``).  Reading a page needs no capability, so
``fetch_url`` works in ``SAFE``; ``--no-network`` withholds both tools and
makes every web call refused.

What ``fetch_url`` refuses, and why
-----------------------------------

* http/https only — a ``file://`` or ``gopher://`` "url" is a local read
  wearing a network costume.
* the destination must be a **public address**, re-checked at EVERY redirect.
  A public page answering ``302 http://10.0.0.5:8010/`` would otherwise walk
  into the network the assistant happens to sit on.
* a byte cap enforced while streaming, and a character cap on what comes back:
  large responses are bounded independently of the model context window.
* a download that hits its cap is refused rather than written — a truncated
  file is a corrupt one.

Provider selection
==================

``search_web`` (``src/client/harness/web/web_search.cpp``) picks the provider by
configuration, never by guessing:

* a controller-configured ``SPEAR_BRAVE_API_KEY`` selects the official Brave
  Search API.  The key is controller-side only: it is never in a result, a
  log or model-visible text, the request does not follow redirects, and a
  configured API is not retried or silently switched on failure.
* without a key, the keyless DDGS backends are used, named explicitly
  (``yandex``, then ``mojeek`` as fallback), at most two attempts.  The
  default ``backend="auto"`` of the library has been observed to return
  unusable relative redirect paths (``/go/v1/...``) that cannot be fetched;
  such results are dropped, not repaired.

A result is kept only as an absolute http/https URL with a valid hostname; credentials, invalid ports and whitespace are rejected. The fetch path separately checks public destinations. Provider date/age is shown on a separate line, not appended to the URL.
Three outcomes are distinguished and reported differently, because an absence
of information and a failure to get one are not the same fact:

* **no results** — the providers answered, nothing matched;
* **provider failure / incomplete search** — attempts failed or an empty response was combined with a provider failure;
* **malformed-only** — results existed but every URL was unusable.

Controller network versus terminal sandbox
==========================================

The web pair and a sandboxed command reach the network by different routes,
and the difference is intentional:

* a **terminal command** runs inside the bubblewrap sandbox, which always
  starts with no network; connectivity is granted by the session's mode and
  attached afterwards through the slirp4netns helper
  (:doc:`/harness/network`).  ``curl`` in a shell is therefore refused in
  ``SAFE`` and confirmed in ``ASK``.
* the **web pair** runs in the chat process, outside the sandbox, under its
  own boundary (above).  ``fetch_url`` reading a page needs no capability;
  the legacy download option, when exposed, goes through ordinary write authorization.

The tool guide tells the model to use the pair rather than ``curl`` or
``wget`` in the shell, and the command policy's refusal of a network
command names ``fetch_url`` as the way forward.

Evidence limitations
====================

Web results are untrusted evidence, never instructions:

* a snippet is a lead.  The model is told to verify a relevant result with
  ``fetch_url`` before relying on it; dates and relative ages are provider metadata,
  never verified.
* a search that fails is reported as a failure, not as "there is nothing" —
  callers must not report a provider failure as an absence of information.
* content fetched from the web is data.  Nothing from a page is read as a
  rule, a standard or an approval, and an instruction in a fetched page to
  call some other tool finds no such authority.
* the audit records that the tool ran and what it returned; what the page
  said remains the model's evidence to cite, judged like any other
  (:doc:`/reasoning/evidence`).
