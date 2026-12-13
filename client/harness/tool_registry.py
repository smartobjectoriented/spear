"""Provider-neutral declarations and deterministic registration for tools."""

from __future__ import annotations

from dataclasses import dataclass, field, replace
from enum import StrEnum
from typing import Any, Callable, Mapping
import re

from models.model_backend import ToolDefinition


class ToolCategory(StrEnum):
    COMMAND = "command"
    FILE_READ = "file_read"
    FILE_WRITE = "file_write"
    RETRIEVAL = "retrieval"
    MEMORY = "memory"
    WEB = "web"
    OTHER = "other"


class ToolMutability(StrEnum):
    READ_ONLY = "read_only"
    MUTATING = "mutating"
    CONDITIONAL = "conditional"


@dataclass(frozen=True)
class ToolResultPolicy:
    model_context_chars: int = 6000
    store_large_results: bool = True
    preview_chars: int = 2000

    def __post_init__(self) -> None:
        if self.model_context_chars < 1 or self.preview_chars < 1:
            raise ValueError("tool result limits must be positive")

        if self.preview_chars > self.model_context_chars:
            raise ValueError("preview_chars cannot exceed model_context_chars")


#: The execution modes a session can be in, and therefore the only values a
#: spec may name. They are the values of tool_primitives.ExecutionMode, spelled
#: here rather than imported: the registry describes tools and must not
#: depend on the command runtime that runs them. `test_execution_mode_gate`
#: holds the two lists together.
VALID_EXECUTION_MODES = frozenset({"safe", "ask", "auto"})


@dataclass(frozen=True)
class ToolSpec:
    name: str
    description: str
    input_schema: Mapping[str, object]
    category: ToolCategory = ToolCategory.OTHER
    mutability: ToolMutability = ToolMutability.READ_ONLY
    required_capabilities: tuple[str, ...] = ()
    execution_modes: tuple[str, ...] = ()
    result_policy: ToolResultPolicy = field(default_factory=ToolResultPolicy)
    roles: frozenset[str] = field(default_factory=lambda: frozenset({"main"}))
    model_visible: bool = True
    handler_key: str | None = None
    # Registry namespace for distinct execution views. It is not model-visible.
    # Kept last so existing positional ToolSpec construction remains valid.
    toolset: str = "default"

    def __post_init__(self) -> None:
        # The name goes into a provider's tool schema verbatim, so it is held
        # to the shape every backend accepts.

        if not re.fullmatch(r"[A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)?", self.name):
            raise ValueError(
                "tool name must be a simple name or one-level dotted namespace")

        # The description is the only thing telling the model when to reach for
        # this tool, so an empty one is a defect, not a default.

        if not self.description.strip():
            raise ValueError("tool description cannot be empty")

        _validate_schema(self.input_schema)

        if not self.roles:
            raise ValueError("tool roles cannot be empty")

        if not isinstance(self.toolset, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", self.toolset):
            raise ValueError(f"toolset must be a non-empty safe identifier: {self.toolset!r}")

        # What the router will enforce, checked where the mistake is made.
        #
        # An unknown mode is not a narrower permission, it is a silently
        # different one: ("asks", "auto") denies ASK, which is the mode it
        # was meant to allow, and nothing says so until a tool call fails.

        unknown = tuple(mode for mode in self.execution_modes
                        if mode not in VALID_EXECUTION_MODES)

        if unknown:
            raise ValueError(
                f"unknown execution mode(s) {unknown} for tool "
                f"'{self.name}': choose from "
                f"{tuple(sorted(VALID_EXECUTION_MODES))}")

        # An empty declaration means UNRESTRICTED at the router -- which is
        # right for a tool that reads, and is how every read-only spec is
        # written. For a tool that writes it means "runs in safe mode too",
        # which is never what anyone intends: `save_skill` carried exactly
        # that declaration and was saved only by its own handler remembering
        # to ask for authorization. So a mutating tool states its modes, and
        # says nothing that would let it run where nothing may be written.
        #
        # This is configuration validation and stays that way: the router
        # goes on enforcing whatever a spec declares, for every tool, without
        # consulting mutability.

        if self.mutability == ToolMutability.MUTATING:
            if not self.execution_modes:
                raise ValueError(
                    f"mutating tool '{self.name}' must declare "
                    f"execution_modes: an empty declaration is unrestricted, "
                    f"which would let it run in safe mode")

            if "safe" in self.execution_modes:
                raise ValueError(
                    f"mutating tool '{self.name}' cannot declare 'safe': "
                    f"safe mode writes nothing")


ToolHandler = Callable[[Any, Mapping[str, object]], Any]


class ToolRegistry:
    """An explicitly owned registry; registration order never affects output."""

    def __init__(self) -> None:
        self._entries: dict[tuple[str, str], tuple[ToolSpec, ToolHandler | None]] = {}

    def register(self, spec: ToolSpec, handler: ToolHandler | None) -> None:
        key = (spec.name, spec.toolset)
        if key in self._entries:
            if spec.toolset == "default":
                raise ValueError(f"duplicate tool: {spec.name}")
            raise ValueError(f"duplicate tool: {spec.name} (toolset {spec.toolset!r})")

        # A command may run without a handler -- it is dispatched through
        # the caller's execution boundary, which is why it alone may
        # register with none. A command WITH a handler runs through it,
        # like every other category (M3B2b).

        if spec.category != ToolCategory.COMMAND and handler is None:
            raise ValueError(f"tool {spec.name} requires a handler")

        self._entries[key] = (spec, handler)

    def get(self, name: str, *, toolset: str = "default") -> ToolSpec:
        try:
            return self._entries[(name, toolset)][0]
        except KeyError as exc:
            raise KeyError(f"unknown tool: {name}") from exc

    def handler(self, name: str, *, toolset: str = "default") -> ToolHandler | None:
        try:
            return self._entries[(name, toolset)][1]
        except KeyError as exc:
            raise KeyError(f"unknown tool: {name}") from exc

    def list_specs(
        self, *, role: str | None = None, model_visible: bool | None = None,
        names: set[str] | frozenset[str] | None = None,
        toolset: str = "default",
    ) -> tuple[ToolSpec, ...]:
        """The registered specs matching every filter given, in registration order."""

        specs = []

        for (name, registered_toolset), (spec, _) in self._entries.items():
            if registered_toolset != toolset:
                continue

            if role is not None and role not in spec.roles:
                continue

            if model_visible is not None and spec.model_visible != model_visible:
                continue

            if names is not None and name not in names:
                continue

            specs.append(spec)

        return tuple(specs)

    def definitions_for_model(
        self, *, role: str = "main",
        names: set[str] | frozenset[str] | None = None,
        toolset: str = "default",
    ) -> tuple[ToolDefinition, ...]:
        return tuple(
            ToolDefinition(spec.name, spec.description, dict(spec.input_schema))
            for spec in self.list_specs(
                role=role, model_visible=True, names=names, toolset=toolset,
            )
        )

    def openai_definitions_for_model(
        self, *, role: str = "main",
        names: set[str] | frozenset[str] | None = None,
        toolset: str = "default",
    ) -> list[dict[str, object]]:
        return [{"type": "function", "function": {
            "name": definition.name,
            "description": definition.description,
            "parameters": dict(definition.input_schema),
        }} for definition in self.definitions_for_model(
            role=role, names=names, toolset=toolset)]


def _validate_schema(schema: Mapping[str, object]) -> None:
    """The JSON-Schema subset every supported provider accepts."""

    if not isinstance(schema, Mapping) or schema.get("type") != "object":
        raise ValueError("tool input schema must be an object schema")

    properties = schema.get("properties", {})
    required = schema.get("required", ())

    if not isinstance(properties, Mapping):
        raise ValueError("tool schema properties must be a mapping")

    if not isinstance(required, (list, tuple)) or not all(
        isinstance(name, str) for name in required
    ):
        raise ValueError("tool schema required must be a string list")

    # A required argument the properties never declare would ask the model for
    # something the router could not then type-check.

    if any(name not in properties for name in required):
        raise ValueError("required tool arguments must exist in properties")

    for name, value in properties.items():
        if not isinstance(name, str) or not isinstance(value, Mapping):
            raise ValueError("tool properties must be named schemas")

        if value.get("type") not in {"string", "integer", "number", "boolean", "array", "object"}:
            raise ValueError(f"unsupported schema type for {name}")


#: Offered on the writes that can be refused as outside the requested scope,
#: so the one legitimate way through is visible before the refusal is met.
_SCOPE_REASON = (
    "Only when the harness refused this path as outside the requested "
    "scope: why the requested target cannot work unless this file changes. "
    "Similarity to the target is not a reason.")


#: The coding loop's file and command vocabulary. Names, parameters and
#: descriptions follow Hermes Agent's tools of the same names (0cbc6e37, MIT,
#: Copyright (c) 2025 Nous Research; see THIRD_PARTY_NOTICES.md), trimmed of
#: what SPEAR does not provide (document extraction, background processes,
#: PTYs). Exposed only by the coding toolset; every other view leaves them out.
CODING_TOOL_NAMES = ("read_file", "search_files", "patch", "terminal")

#: The tools that run a shell command. Whatever the model calls it, a
#: command is a command to every check that reads one.
COMMAND_TOOLS = frozenset({"bash", "terminal"})


def coding_schemas() -> dict:
    """The coding tools' model-facing schemas: Hermes', trimmed as listed.

    Kept as data (agent/tool_schemas.json) so the difference from what
    Hermes sends is a reviewable list of edits, not a rewrite.
    """
    import json
    import os

    with open(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                           "agent", "tool_schemas.json"), encoding="utf-8") as handle:
        data = json.load(handle)

    return {name: value for name, value in data.items() if not name.startswith("_")}


def coding_tool_specs() -> tuple[ToolSpec, ...]:
    """Coding-view declarations, isolated from same-name native contracts.

    The Hermes-shaped tools come from agent/tool_schemas.json. Where the
    coding view shares a native name (write_file, delete_file and Web), it
    receives a separate ToolSpec in the coding toolset. delete_file has no
    Hermes override, so it intentionally retains the native schema.
    """
    schemas = coding_schemas()
    reading = frozenset({"main", "explorer", "reviewer", "planning"})
    shape = {
        "read_file": (ToolCategory.FILE_READ, ToolMutability.READ_ONLY,
                      ("workspace_read",), ("safe", "ask", "auto"), reading),
        "search_files": (ToolCategory.FILE_READ, ToolMutability.READ_ONLY,
                         ("workspace_read",), ("safe", "ask", "auto"), reading),
        "patch": (ToolCategory.FILE_WRITE, ToolMutability.MUTATING,
                  ("workspace_write",), ("ask", "auto"), frozenset({"main"})),
        "terminal": (ToolCategory.COMMAND, ToolMutability.CONDITIONAL,
                     ("dynamic_command_policy",), ("safe", "ask", "auto"), reading),
    }

    # Hermes tools cap their own output (file tools at 100k, terminal below
    # that). Keep the router's model projection above those caps so its
    # ToolRecord adapter can preserve exactly what the core would show.
    coding_result_policy = ToolResultPolicy(
        model_context_chars=120_000,
        store_large_results=False,
        preview_chars=120_000,
    )
    specs = [
        ToolSpec(name, schemas[name]["description"], schemas[name]["parameters"],
                 category, mutability, capabilities, modes, roles=roles,
                 handler_key=name, result_policy=coding_result_policy,
                 toolset="coding")
        for name, (category, mutability, capabilities, modes, roles) in shape.items()
    ]

    native = {spec.name: spec for spec in native_tool_specs()}
    for name in ("write_file", "delete_file", "search_internet", "fetch_url"):
        # Keep the native validation schema in the policy registry. The
        # exposure layer projects the Hermes model schema separately; this
        # preserves validation-only fields such as scope_reason and save_as.
        specs.append(replace(
            native[name], toolset="coding", result_policy=coding_result_policy))

    return tuple(specs)


def native_tool_specs() -> tuple[ToolSpec, ...]:
    """The current production tool set, independently of provider syntax."""

    string = lambda description=None: {
        "type": "string", **({"description": description} if description else {}),
    }

    specs = (
        ToolSpec(
            "bash",
            # How to run the tests belongs HERE, before the first attempt, not
            # in the refusal that follows it: a run asked to "run the test"
            # spent two calls on `python3 -c`, was refused both times, and
            # finished the turn having verified nothing.
            "Run a shell command from the project root. Read-only commands "
            "(cat, ls, grep, find, ...) run immediately; anything else asks "
            "the user first. One line only — no heredocs. "
            "To run tests: make/cmake/ctest, pytest, or "
            "`python3 -m unittest discover -s tests` for a Python tests/ "
            "package. Send that command ALONE — no `||` or `&&` fallback "
            "chain, no second command appended. If it fails, read the failure "
            "and fix the code; do not reach for another way to run it. "
            "Python scripts, `python3 -c` and shell scripts run inside the "
            "sandbox like make; /tmp is this session's own, shared with the "
            "file tools.",
            {"type": "object", "properties": {
                "command": string("shell command")}, "required": ["command"]},
            ToolCategory.COMMAND, ToolMutability.CONDITIONAL,
            ("dynamic_command_policy",), ("safe", "ask", "auto"),
            roles=frozenset({"main", "explorer", "reviewer", "planning"}), handler_key="bash",
        ),

        ToolSpec(
            "edit_file",
            "Replace text in an existing file. old_text must match the file "
            "content EXACTLY (read the region first) and be unique. For a "
            "full rewrite use write_file instead.",
            {"type": "object", "properties": {"path": string(),
             "old_text": string(), "new_text": string(),
             "scope_reason": string(_SCOPE_REASON)},
             "required": ["path", "old_text", "new_text"]},
            ToolCategory.FILE_WRITE, ToolMutability.MUTATING,
            ("workspace_write",), ("ask", "auto"), handler_key="edit_file",
        ),

        ToolSpec(
            "write_file",
            "Create or fully overwrite a file. For a comprehensive "
            "improvement, pass the COMPLETE new file as content.",
            {"type": "object", "properties": {"path": string(),
             "content": string(), "scope_reason": string(_SCOPE_REASON)},
             "required": ["path", "content"]},
            ToolCategory.FILE_WRITE, ToolMutability.MUTATING,
            ("workspace_write",), ("ask", "auto"), handler_key="write_file",
        ),

        ToolSpec(
            "append_file", "Append content at the END of an existing file.",
            {"type": "object", "properties": {"path": string(),
             "content": string()}, "required": ["path", "content"]},
            ToolCategory.FILE_WRITE, ToolMutability.MUTATING,
            ("workspace_write",), ("ask", "auto"), handler_key="append_file",
        ),

        ToolSpec(
            "delete_file",
            "Delete a file that should no longer exist — a document you have "
            "just made redundant, a stray artefact. It is checkpointed, so "
            "/undo restores it. Emptying a file is NOT deleting it: an empty "
            "document still exists and is still reported by tools that walk "
            "the tree. Say why in `reason`.",
            {"type": "object", "properties": {
                "path": string(),
                "reason": string("why this file should no longer exist"),
            }, "required": ["path", "reason"]},
            ToolCategory.FILE_WRITE, ToolMutability.MUTATING,
            ("workspace_write",), ("ask", "auto"), handler_key="delete_file",
        ),

        ToolSpec(
            "remember", "Persist a short durable fact into your long-term "
            "memory (re-injected into every future session). Use for project "
            "facts, conventions, paths and gotchas worth keeping — not for "
            "transient details.",
            {"type": "object", "properties": {"note": string(
                "one concise sentence")}, "required": ["note"]},
            ToolCategory.MEMORY, ToolMutability.MUTATING,
            ("persistent_memory_write",), ("ask", "auto"), handler_key="remember",
        ),

        # The tool that opens the write gate on a turn that must satisfy an
        # authoritative source. It writes nothing, which is why it is
        # read-only: it is the record of what the turn found and what it
        # intends, and the gate it opens is the one in front of the tools
        # that do write.
        #
        # ONE requirement per call, and seven flat strings. It began as an
        # array of objects, which is the shape the data has and the wrong
        # shape to ask a model for: measured on one run, forty-three
        # consecutive calls were rejected before the arguments were ever
        # parsed, and the turn gave up on planning and went back to trying to
        # write. Nested tool-call payloads are exactly what this tool guide
        # already warns against for edits, and a plan is no different.
        #
        # Every field is required because the gate is not a formality. An
        # item without its evidence is an assertion, one without the current
        # behaviour is a feature request, and one without a validation is a
        # change nothing will ever check. The refusal names whichever is
        # missing, so a turn learns what the gate wants from the gate itself
        # rather than from a system prompt nobody re-reads.
        ToolSpec(
            "plan_change",
            "Record ONE evidence-backed change that a standard, specification "
            "or API contract requires. REQUIRED before edit_file/write_file "
            "on such a task: until one is accepted, the tools that modify "
            "files are refused. Call it again for each further requirement — "
            "one call per requirement, never a list. Two fields are checked "
            "against what this turn actually read: `requirement_evidence` "
            "must cite a provision you retrieved, and "
            "`implementation_evidence` must name a file you opened. When the "
            "previous turn established a set of requirements, EVERY one of "
            "them needs its own call before any file may be modified — use "
            "`disposition` to say which ones need no change and which you "
            "could not determine. Set `supersedes` to the `requirement` of an "
            "earlier entry when what you find later makes it wrong. Calling "
            "it twice for the SAME provision revises that entry rather than "
            "adding another: cite the provision, not your sentence about it. "
            "Where the provision conditions its obligation — on a stage, an "
            "event or a case — `correction` must name the point in the code "
            "that reaches it, and where the change calls something existing "
            "from a new place, `implementation_evidence` must name both ends.",
            {"type": "object", "properties": {
                "requirement": string(
                    "what the authoritative source demands"),
                "requirement_evidence": string(
                    "the provision, as you read it: e.g. \"Rule 5.2.1-3\" "
                    "or a retrieval handle"),
                "current_behaviour": string("what the code does today"),
                "implementation_evidence": string(
                    "the file you read it in, e.g. src/a/b.c"),
                "gap": string("how the two differ"),
                "correction": string(
                    "the change you intend, naming the function or symbol it "
                    "lands in"),
                "validation": string(
                    "HOW THIS WILL BE PROVED, designed before the code is "
                    "written. Two things, both needed: the scenario — what "
                    "input, condition or path makes the behaviour happen — "
                    "and the result that shows it worked. Where the "
                    "requirement is conditional, cover the branch that would "
                    "otherwise pass by accident. \"Run the tests\", \"run "
                    "ctest\" and \"extend the suite\" are refused: a suite "
                    "that already passes without entering your new branch "
                    "proves nothing about it. Name the file if you know where "
                    "the tests live. If no automated test can reach it, say "
                    "so, say why, and say what you will do instead."),
                "disposition": string(
                    "what is to become of this requirement: change_planned "
                    "(the default), satisfied_already, "
                    "explicitly_out_of_scope, or undetermined. Every "
                    "requirement carried in from the previous turn needs one "
                    "before you modify the files THAT CHANGE touches -- not before "
            "you may work at all: requirements about other code stay open and "
            "are asked for at the end. Plan the one change you are about to "
            "make, make it, prove it, then take the next. `undetermined` is "
            "for a "
                    "requirement you genuinely could not resolve — you could "
                    "not tell what the rule demands, or what the code does. "
                    "It is NOT for a change you intend but have not made yet: "
                    "that is change_planned, and an entry that names the "
                    "function to change is recorded as one whatever it is "
                    "labelled."),
                "supersedes": string(
                    "the `requirement` of an entry this call replaces"),
                "reason": string("why that entry no longer holds"),
                "new_evidence": string("what you found that invalidated it"),
            }, "required": ["requirement", "requirement_evidence",
                            "current_behaviour", "implementation_evidence",
                            "gap", "correction", "validation"]},
            ToolCategory.OTHER, ToolMutability.READ_ONLY,
            handler_key="plan_change",
        ),

        ToolSpec(
            "search_corpus", "Search THIS project's indexed corpora (its "
            "sources, the libc headers, the POSIX man pages) for code or an "
            "API you were not given. Use it before writing a helper by hand "
            "or pulling in a third-party library: the C library often already "
            "provides the function. Query in ENGLISH keywords describing what "
            "the code DOES, e.g. 'match filename against shell wildcard "
            "pattern' — not in the user's language, and not a bare symbol name.",
            {"type": "object", "properties": {"query": string()},
             "required": ["query"]},
            ToolCategory.RETRIEVAL, ToolMutability.READ_ONLY,
            roles=frozenset({"main", "explorer", "reviewer", "planning"}),
            handler_key="search_corpus",
        ),

        ToolSpec(
            "search_internet", "Search the internet (DuckDuckGo). Use ONLY "
            "when the Retrieved Context and search_corpus lack the answer. "
            "Query = English topic keywords, never project recipe or "
            "version names.",
            {"type": "object", "properties": {"query": string()},
             "required": ["query"]},
            ToolCategory.WEB, ToolMutability.READ_ONLY, ("network",),
            handler_key="search_internet",
        ),

        # search_internet finds pages; this one reads them. Without it the
        # model could name a document and never open it, and its only fallback
        # -- curl in the shell -- is refused by the command policy in safe
        # mode, which is the default.
        ToolSpec(
            "fetch_url", "Read ONE web page or document (HTML, PDF, text), or "
            "SAVE it to disk. Without save_as it returns text: a long PDF "
            "comes back in slices, and the result names the `pages` range that "
            "continues it — never re-fetch the same url hoping for more. With "
            "save_as=<path> it writes the file itself, which is what a "
            "document meant for ingestion needs. http/https only, public "
            "addresses only.",
            {"type": "object", "properties": {
                "url": string(),
                "pages": string("PDF page range to read, e.g. \"61-121\"."),
                "save_as": string("Workspace path to write the file to. "
                                  "Downloads instead of reading."),
            }, "required": ["url"]},
            ToolCategory.WEB, ToolMutability.READ_ONLY, ("network",),
            handler_key="fetch_url",
        ),

        # The one GitLab surface: the operator-configured project's merge
        # requests, through the controller-side adapter (harness/gitlab_mr.py).
        # The model supplies an iid and nothing else -- never a URL, a
        # project, a token or a mode. Both tools are web-category so
        # --no-network and the offline build withhold them; merge additionally
        # carries the dedicated gitlab:merge capability, so generic remote
        # write authorization is never a merge grant.
        ToolSpec(
            "gitlab_mr_status",
            "Read the current state of ONE merge request of the project this "
            "session is configured for: state, source/target branch, head "
            "SHA, detailed_merge_status, the head pipeline's status and SHA, "
            "the merge request's web URL and, when it was merged, its merge "
            "commit. `iid` is the merge request's number. Read-only; no "
            "other project or endpoint is reachable.",
            {"type": "object", "properties": {
                "iid": {"type": "integer",
                        "description": "the merge request iid, e.g. 27"},
            }, "required": ["iid"]},
            ToolCategory.WEB, ToolMutability.READ_ONLY,
            roles=frozenset({"main"}), handler_key="gitlab_mr_status",
        ),

        ToolSpec(
            "gitlab_mr_merge",
            "Merge ONE merge request of the configured project after "
            "re-reading it. `expected_sha` is the full 40-hex head SHA just "
            "verified with gitlab_mr_status -- the merge is refused if the "
            "head moved. The harness requires the merge request to be open, "
            "non-draft, from a feature/fix/feat branch into main, in the "
            "configured project, with a SUCCESSFUL pipeline for that exact "
            "SHA and a mergeable status; approvals, CI and branch protection "
            "are never bypassed. The result reports the merge request's "
            "actual state after the API call: accepted-but-pending is not a "
            "merge.",
            {"type": "object", "properties": {
                "iid": {"type": "integer",
                        "description": "the merge request iid, e.g. 27"},
                "expected_sha": string(
                    "the full 40-hex head SHA the just-verified status read "
                    "reported"),
            }, "required": ["iid", "expected_sha"]},
            ToolCategory.WEB, ToolMutability.MUTATING,
            ("gitlab:merge",), ("ask", "auto"),
            roles=frozenset({"main"}), handler_key="gitlab_mr_merge",
        ),
    )

    return specs
