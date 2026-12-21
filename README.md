# SPEARKA — Specification-driven Platform for Embedded Agentic Reasoning with Knowledge and Adaptation

[![Documentation](https://img.shields.io/badge/documentation-spearka-blue)](https://spearka.org/doc/)

**📖 Full documentation: <https://spearka.org/doc/>**

HEIG-VD/REDS. SPEARKA is an engineering agent for **specified systems** — code
that has to do what a standard, a specification or a datasheet requires.

A specified system has two sources of truth: the specification says what is
*required*, the code says what it *does*. A general coding agent merges them,
and reports its own reading of a document as the document. SPEARKA keeps them
apart, and keeps the agent that changes the code apart from the evidence that
judges the change:

| Concern | In SPEARKA |
|---|---|
| agentic implementation | a standalone **coding core** — six tools, nothing else |
| control and policy | **SpearkaHost**: every call classified, authorized and audited; Docker confines what runs |
| execution evidence | what each call actually did, recorded structurally |
| normative reasoning | provisions of a bound standard, retrieved, identified and cited |
| compliance evidence | deterministic source predicates and project-bound conformance checks — never a model's opinion |
| final verdicts | computed from that evidence on the **final** source state |

Everything runs on your own machine. Nothing leaves it unless a command is
explicitly granted network access.

## How a request runs

```text
                         user request
                              │
                        TaskController
             ┌────────────────┼─────────────────┐
     IMPLEMENTATION       NORMATIVE            MIXED
             │                 │                 │
        coding core     normative runtime   normative pre-pass
             │                 │            constraint packet
         SpearkaHost        provisions,       coding core + SpearkaHost
             │            answer guards     final normative adjudication
             ▼                 ▼                 ▼
  VERIFIED / UNVERIFIED   cited answer,     composite verdict, e.g.
       / NO_CHANGE        or withheld       COMPLIANCE NOT DEMONSTRATED
```

- **Implementation** — a change runs on the coding core inside a contained
  workspace. It is `VERIFIED` only if the checks that show what the answer
  claims ran and passed *after the last change*.
- **Normative** — a question about a bound standard is answered from the
  document first, every normative claim cited; an unsupported answer is
  withheld with the reason.
- **Mixed** — a change the standard governs is implemented against a compact,
  structurally complete constraint packet and judged constraint by constraint.
  Where authoritative evidence is missing, the verdict is *compliance not
  demonstrated* — never a guess in either direction.

## Quick start

With Docker and an OpenAI-compatible model endpoint:

```sh
git clone https://github.com/spearka/spearka ~/spearka
cd ~/spearka
scripts/docker/build.sh          # spearka:<version>-public: the harness, llama.cpp, the embedding model
```

Then run the image against your endpoint and your checkouts as
[Running the images](https://spearka.org/doc/start/container_run.html)
shows: its `docker run` line drops every capability and bounds memory and
processes — the assistant's commands run directly in that container, which is
what confines them.

To run SPEARKA natively — to change the harness, index your projects or bind
your own standards — build it from the checkout. It is written in C++11; `make`
is a thin front end to CMake:

```sh
client/deploy/install.sh         # system packages, the build, llama-server, the embedding model
make                             # or just the build: bin/spearka-chat, spearka-network-watch, spearka-tools, spearka-embed-server
make test                        # every test program, through ctest
```

`make install` copies the programs to `/usr/local/bin` (`PREFIX`), and
`make CMAKE_ARGS="..."` passes CMake options: `SPEARKA_GC` (Boehm garbage
collector, on), `SPEARKA_BUILD_TESTS` (on), `SPEARKA_WERROR` (off).
[Installation](https://spearka.org/doc/start/installation.html)
lists the packages and the rest.

## Where to read what

| If you want to | Read |
|---|---|
| run it | [Getting started](https://spearka.org/doc/start/getting_started.html) |
| understand the design | [Architecture](https://spearka.org/doc/overview/architecture.html) |
| change code with it | [Implementation mode](https://spearka.org/doc/reasoning/implementation.html) |
| bind a standard and ask about it | [Normative mode](https://spearka.org/doc/reasoning/standards.html) |
| make a change a standard governs | [Mixed mode](https://spearka.org/doc/reasoning/mixed.html) |
| read a verdict | [Evidence and verdicts](https://spearka.org/doc/reasoning/evidence.html) |
| configure a project and its conformance checks | [Projects](https://spearka.org/doc/using/projects.html) |
| use it day to day | [spearka-chat](https://spearka.org/doc/using/usage.html) |
| understand the confinement | [Security model](https://spearka.org/doc/harness/security_model.html) |
| serve or fine-tune a model | [The model](https://spearka.org/doc/model/model.html) |

The documentation builds locally too:

```sh
make -C doc html          # doc/build/html/index.html (pip install -r doc/requirements.txt)
```

## What is here

| Directory | What it holds |
|---|---|
| `src/` | the code: the client (chat, the coding core and its control plane, the normative runtime, retrieval, the execution harness), the server programs and the common library |
| `client/` | the client's tracked content: the launcher, the harness's knowledge layer (`client/knowledge`: rules, skills, benches), tool schemas, evaluation data and the configuration templates; the machine's configuration lives in `~/.config/spearka`, its state in `~/.local/state/spearka` |
| `server/` | the generic inference server component (llama.cpp launcher, model fetch, embedding worker) |
| `doc/` | the Sphinx documentation published at the link above |
| `docker/`, `scripts/` | the container image and the release, configuration and image scripts |
| `spearka-chrome/` | SPEARKA Chrome, the extension through which SPEARKA drives your Chrome (Browser Use) |

## Status

SPEARKA is research software from the [REDS institute](https://reds.heig-vd.ch)
of HEIG-VD, in active development.
Development happens on `main`; every minor version gets a long-lived
`release/vX.Y` branch on which patch releases are tagged — see
[Release process](https://spearka.org/doc/contributing/release_process.html)
and the [Releases page](https://github.com/spearka/spearka/releases).

| Line | Branch | Latest release | Status |
|------|--------|----------------|--------|
| 0.7  | [`release/v0.7`](https://github.com/spearka/spearka/tree/release/v0.7) | [v0.7.0](https://github.com/spearka/spearka/releases/tag/v0.7.0) | Current stable |
| 0.6  | [`release/v0.6`](https://github.com/spearka/spearka/tree/release/v0.6) | [v0.6.4](https://github.com/spearka/spearka/releases/tag/v0.6.4) | Superseded |
| 0.5  | [`release/v0.5`](https://github.com/spearka/spearka/tree/release/v0.5) | [v0.5.1](https://github.com/spearka/spearka/releases/tag/v0.5.1) | Superseded |
| 0.4  | not published here | v0.4.0 | Superseded |
| 0.3  | [`release/v0.3`](https://github.com/spearka/spearka/tree/release/v0.3) | [v0.3.0](https://github.com/spearka/spearka/releases/tag/v0.3.0) | Superseded |
| 0.2  | not published here | v0.2.0 | Superseded |

## License and provenance

SPEARKA is licensed under the Apache License, Version 2.0 — see
[LICENSE](LICENSE). The coding core is SPEARKA's own module, built by porting
parts of Hermes Agent (MIT); every copied or adapted file, with its upstream
revision and license, is listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
