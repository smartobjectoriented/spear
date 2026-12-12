"""Deterministic role-aware tool exposure without semantic tool search."""

from __future__ import annotations

import json
import re

from task.classification import answer_scope
from dataclasses import dataclass

from agent.integration.agent_roles import AgentRole, AgentRoleSpec
from models.model_backend import ToolDefinition
from harness.tool_registry import (CODING_TOOL_NAMES, ToolCategory, ToolMutability,
                           ToolRegistry, coding_schemas)


#: Said once, in the words the turn needs: what is forbidden, and what to do
#: instead. It lives beside the decision that produces it -- ToolView.read_only
#: -- so the rule the model reads and the boundary the harness enforces are
#: the same judgement, never two that can drift apart.

READ_ONLY_RULE_ID = "task:read_only"
READ_ONLY_RULE = (
    "READ-ONLY TASK: The user explicitly prohibited changes. Do not edit, "
    "repair or compile. Run tests only if the user asked for them: they run "
    "with the trees read-only. Gather only the evidence needed to answer "
    "the stated question, then answer immediately."
)

#: The same boundary, reached by a question rather than a prohibition. Said
#: differently because the turn owes a different answer: not "nothing may
#: change" but "say what would change" -- the feasibility, the files, the
#: trade-offs -- and leave the change to be asked for.
ADVISORY_RULE = (
    "READ-ONLY TASK: The user asked whether or how something could be "
    "changed; they did not ask for the change. Investigate as much as the "
    "answer needs, then answer it: whether it is feasible, what would have "
    "to change and in which files, and the trade-offs. Do not edit files or "
    "run commands that modify the tree -- the change is theirs to request."
)


@dataclass(frozen=True)
class ToolView:
    role: AgentRole
    names: tuple[str, ...]
    definitions: tuple[ToolDefinition, ...]
    schema_token_estimate: int
    approximate: bool = True
    reason: str = "static role view"
    #: The request forbade changing anything. Not a guess about what the task
    #: needs -- an instruction it gave -- so it binds the command boundary too.
    read_only: bool = False
    #: Read-only because the request is a question about a change, not a
    #: prohibition. The boundary is the same; what the turn is told is not.
    advisory: bool = False


class ToolExposurePolicy:
    # The inflections matter as much as the stems. `\bchange\b` does not match
    # "do the necessary changes", and that sentence is a writing request by
    # any reading of it: the verb list knew every verb somebody had typed into
    # it and none of their plurals.
    _MUTATION = re.compile(
        r"\b(add|append|change|correct|create|delete|edit|fix|implement|improve|"
        r"migrate|modify|patch|refactor|remove|rename|repair|replace|rework|"
        r"update|write)(?:s|es|d|ed|ing)?\b", re.IGNORECASE,
    )
    # There is no _WEB regex any more. Guessing web intent from the wording
    # cost the capability outright whenever the phrasing missed: "please get
    # the complete Code-G pdf" matched nothing, so search_internet and
    # fetch_url were withheld and the model spent eleven turns narrating "let
    # me fetch the specification from the web" with no tool to call. Even
    # "fetch https://nvlpubs.nist.gov/..." missed. The two schemas it saved
    # measure 155 tokens of a 65536 window; a tool the model cannot see is one
    # it describes instead of using, which costs the whole turn.
    # `web_enabled` stays: withholding these is a decision (--no-network), not
    # an inference from vocabulary.
    _MEMORY = re.compile(r"\bremember|durable memory|save .*memory\b", re.IGNORECASE)

    # `fetch_url` retrieves ONE named address, so an objective that names no
    # address and no network has nothing for it to do. Withholding it is safe
    # in a way that withholding `search_internet` is not: search is how a
    # network intent is discovered, and the note above records what removing
    # it cost. This gate exists because a task reading "correct main.py" was
    # offered fetch_url and not edit_file, and the model tried
    # fetch_url(save_as="main.py") to write a local file.

    _NETWORK_INTENT = re.compile(
        r"https?://|www\.|\b(url|urls|link|links|website|web|webpage|online|"
        r"internet|download|downloaded|fetch|fetching|curl|wget|http|https|"
        r"browse|page|pdf|datasheet|upstream|changelog|release notes)\b",
        re.IGNORECASE,
    )

    # The tools a local project turn always has, whatever the objective looks
    # like. The selection may add or drop specialised tools; it may not leave
    # the main role without a way to read, search, edit and run. The heuristic
    # that decides "does this task mutate?" read "Find the failing assertion
    # in the long evidence file and correct main.py" as read-only -- "correct"
    # was not in its verb list -- and handed the turn four schemas, none of
    # which could change a file.

    _READ_FLOOR = ("bash", "search_corpus")
    _WRITE_FLOOR = ("edit_file", "write_file")

    # The coding toolset: what an implementation turn works with, chosen by
    # task type rather than by guessing from words. read_file, search_files,
    # patch and terminal are the file and command vocabulary; write_file is
    # for creating or wholly replacing a file. Nothing else: every tool an
    # implementation turn sees is one the agent core executes
    # (agent/dispatch.py) -- no corpus search, web, memory or standards.
    _CODING_READ = ("read_file", "search_files", "terminal")
    # delete_file is SPEAR's: Hermes deletes with `rm` in its terminal, which
    # SPEAR's sandbox refuses so that every deletion is a declared, audited
    # file operation.
    _CODING_WRITE = ("patch", "write_file", "delete_file")

    # An explicit prohibition, and only an explicit one. The object has to be
    # general -- "without editing files", "do not change anything",
    # "read-only" -- because a prohibition scoped to one named file is the
    # opposite kind of instruction: "Fix the greeting function and do not edit
    # the unrelated data file" and "rename the key ... without changing
    # unrelated.py" are writing tasks that name something to leave alone, and
    # reading them as read-only would take away the tools they need.
    #
    # Evaluated BEFORE _MUTATION, which would otherwise find the word
    # "editing" inside "without editing" and conclude the opposite.

    #
    # "read-only" is the task's own mode only when nothing names a thing it
    # describes: "read-only" alone, "a read-only pass", "stay read-only". The
    # MCP "read-only methods" or "the read-only command `watch`" describe an
    # object, and a request to implement one is a writing task.

    _GENERIC_OBJECT = (r"(?:\s+(?:any\s+)?(?:files?|anything|the\s+"
                       r"(?:code|files?|repository|repo|tree|workspace|project)))?")
    _TASK_NOUN = (r"(?:pass|task|review|investigation|analysis|audit|mode|session|"
                  r"turn|run|inspection|access|question|request|look|check|"
                  r"exploration|survey|diagnosis|assessment|answer)")
    _READ_ONLY_INTENT = re.compile(
        r"\b(?:be|stay|remain|keep\s+(?:it|this|everything)|work|act|operate|"
        r"proceed|strictly|purely|only)\s+read[-\s]only\b"
        r"|\bread[-\s]only\b(?=\s*(?:[.,;:!)]|$)|\s+(?:and|then|please)\b|\s+"
        + _TASK_NOUN + r"\b)"
        r"|\bwithout\s+(?:editing|modifying|changing|writing|touching)"
        + _GENERIC_OBJECT + r"\s*(?:[.,;!]|$)"
        r"|\b(?:do\s+not|don'?t|never)\s+"
        r"(?:edit|modify|change|write(?:\s+to)?|touch)"
        + _GENERIC_OBJECT + r"\s*(?:[.,;!]|$)",
        re.IGNORECASE,
    )

    @classmethod
    def read_only_intent(cls, objective: str) -> bool:
        """True when the request forbids changing anything, or only asks.

        A question about a change -- "could we move X to Y?", "how could
        this be restructured?" -- is answered by reading, and a turn that
        can write will be pushed to, by itself or by a gate. So it gets the
        same boundary as a prohibition: no write tools, bash without
        workspace write. The acceptance that follows ("yes, do it") is a
        new turn with its own reading.
        """

        return bool(cls.read_only_reason(objective))

    @classmethod
    def read_only_reason(cls, objective: str) -> str:
        """What in the request made the turn read-only, or "" when nothing did.

        Quoted back in a refusal, so that the model and the operator see that
        the turn's own words withheld the write, not the session's mode.
        """

        found = cls._READ_ONLY_INTENT.search(objective or "")

        if found:
            return f"the request says \"{found.group(0).strip()}\""

        if cls.advisory_intent(objective):
            return "the request asks whether or how to change something, not for the change"

        return ""

    @classmethod
    def advisory_intent(cls, objective: str) -> bool:
        """A question about a change that asks for none, and prohibits none."""
        from task.classification import request_intent
        from agent.integration.agent_notes import _WRITE_REQUEST_RE

        if cls._READ_ONLY_INTENT.search(objective or ""):
            return False

        return request_intent.advisory(objective or "", _WRITE_REQUEST_RE)

    @classmethod
    def floor(cls, role: AgentRole, *, read_only: bool = False,
              toolset: str | None = None) -> tuple[str, ...]:
        """The tools this role keeps no matter what the objective says.

        The floor guarantees a way to work; it does not grant one the request
        refused. A turn told not to edit keeps reading, searching and bash --
        and bash itself runs without workspace write, so the prohibition is
        not something the model can route around with `sed -i` or `>`.
        """

        if toolset == "coding":
            if role == AgentRole.MAIN and not read_only:
                return cls._CODING_READ + cls._CODING_WRITE

            return cls._CODING_READ

        if role == AgentRole.MAIN and not read_only:
            return cls._READ_FLOOR + cls._WRITE_FLOOR

        return cls._READ_FLOOR

    def select(
        self, registry: ToolRegistry, role: AgentRole | AgentRoleSpec, *,
        objective: str = "", mutation_expected: bool | None = None,
        web_enabled: bool = False, memory_write_enabled: bool = False,
        standard_bound: bool = False, prior_scope: str | None = None,
        toolset: str | None = None, retrieval_available: bool = True,
        gitlab_merge_enabled: bool = False,
    ) -> ToolView:
        """The tools a role may see for this objective.

        Narrowing the set is not only a policy matter: every schema is spent
        from the model's context window, and a tool it cannot use is a tool
        whose description is paid for and wasted.
        """

        spec = role if isinstance(role, AgentRoleSpec) else None
        role_name = spec.role if spec else role
        allowed = spec.allowed_tool_names if spec else None

        registry_toolset = "coding" if toolset == "coding" else "default"
        candidates = registry.list_specs(
            role=role_name.value, model_visible=True, names=allowed,
            toolset=registry_toolset,
        )

        # The task type picks the vocabulary. A coding turn gets the coding
        # tools and native public Web reads when online; other views retain
        # their existing vocabulary.

        if toolset == "coding":
            candidates = tuple(
                tool for tool in candidates
                if tool.name in self._CODING_READ + self._CODING_WRITE
                or tool.name in ("search_internet", "fetch_url"))
        else:
            candidates = tuple(tool for tool in candidates
                               if tool.name not in CODING_TOOL_NAMES)

        # An explicit prohibition first: it is an instruction, not a guess,
        # and it wins over every verb _MUTATION can find.

        read_only = self.read_only_intent(objective)

        # What THIS turn asked about. History may say what its words refer to;
        # it does not add a second piece of work to a question that asked for
        # one thing.
        withhold_local = answer_scope.withholds_local_tools(
            answer_scope.of(objective, prior=prior_scope,
                            standard_bound=standard_bound),
            standard_bound=standard_bound)

        # Whether the task looks like it will change something, read from the
        # objective unless the caller already knows.

        mutation = False if read_only else (
            bool(self._MUTATION.search(objective))
            if mutation_expected is None else mutation_expected)

        selected = []

        for tool in candidates:
            # The standard tools answer against a bound normative corpus; with
            # none bound they have nothing to answer from.

            if tool.name.startswith("standard.") and not standard_bound:
                continue

            # Specialized roles are read-only, so nothing mutating, web-facing
            # or memory-writing is ever exposed to them.

            if role_name in {AgentRole.EXPLORER, AgentRole.REVIEWER, AgentRole.PLANNING}:
                if tool.mutability == ToolMutability.MUTATING:
                    continue

                if tool.category in {ToolCategory.WEB, ToolCategory.MEMORY}:
                    continue
            elif tool.mutability == ToolMutability.MUTATING and (
                    read_only or (tool.category != ToolCategory.MEMORY
                                  and tool.name != "gitlab_mr_merge"
                                  and not mutation)):
                continue

            # The plan is what opens the write gate, and the gate only exists
            # where both halves of the work do: an authoritative source to
            # satisfy, and a request to change the code. Offered on a pure
            # question it would be a ceremony with nothing behind it, and
            # offered on a pure code task it would ask for citations the task
            # has no document to give.

            if tool.name == "plan_change" and not (standard_bound and mutation):
                continue

            if tool.category == ToolCategory.WEB and not web_enabled:
                continue

            # The GitLab merge tool is exposed by configuration, never by
            # guessing from wording: `merge` is not in the mutation verb
            # list, and a task that says "merge !27" without any listed
            # verb would hide the one tool that does it. The caller grants
            # it when the operator configured a project; every gate behind
            # it -- mode, capability, the turn's restriction, the adapter's
            # preconditions -- still applies. A read-only turn keeps it
            # hidden, like every mutating tool.

            if tool.name == "gitlab_mr_merge" and not gitlab_merge_enabled:
                continue

            # Corpus retrieval answers from an index; a turn with none
            # attached has nothing for it to search.

            if tool.name == "search_corpus" and not retrieval_available:
                continue

            if (tool.name == "fetch_url" and toolset != "coding"
                    and not self._NETWORK_INTENT.search(objective)):
                continue

            # Memory still needs a sign the task calls for it: `remember`
            # MUTATES durable state, so exposing it unasked invites writes
            # nobody wanted. Reading a page does not have that failure mode.

            if tool.category == ToolCategory.MEMORY and not (
                memory_write_enabled and self._MEMORY.search(objective)
            ):
                continue

            selected.append(tool)

        # The floor goes back in, in registry order, and only from tools this
        # role was already allowed: a guaranteed set is not a way around the
        # role boundary, and the read-only roles keep no write tools.

        floor = self.floor(role_name, read_only=read_only, toolset=toolset)
        keep = {tool.name for tool in selected}
        keep.update(tool.name for tool in candidates if tool.name in floor)
        selected = [tool for tool in candidates if tool.name in keep]

        # A turn that asked about the bound document, and named nothing local,
        # is not offered the tools that reach a working tree -- the floor
        # included, because the floor guarantees a way to WORK and on this turn
        # the way to work is the document. Not because reading code is wrong,
        # but because it was not what was asked: a conversation that has spent
        # the morning in a codebase otherwise answers a question about the
        # document with the codebase, and every identifier in that answer is
        # real, grounded, and unrequested. They return the moment a turn asks
        # about an implementation -- see answer_scope.

        if withhold_local:
            selected = [tool for tool in selected
                        if tool.category not in answer_scope.LOCAL_CATEGORIES]

        # The coding registry carries the validation contract. The model
        # sees the Hermes-compatible schema projection; validation-only fields
        # such as scope_reason/save_as remain available to the policy gate.
        overrides = coding_schemas() if toolset == "coding" else {}
        definitions = tuple(ToolDefinition(
            tool.name,
            overrides[tool.name]["description"] if tool.name in overrides
            else tool.description,
            dict(overrides[tool.name]["parameters"]) if tool.name in overrides
            else dict(tool.input_schema),
        ) for tool in selected)
        chars = sum(len(item.name) + len(item.description)
                    + len(json.dumps(item.input_schema, sort_keys=True))
                    for item in definitions)

        advisory = read_only and self.advisory_intent(objective)

        return ToolView(
            role_name, tuple(item.name for item in definitions), definitions,
            chars // 4 + (1 if chars else 0), True,
            ("advisory question" if advisory
             else "explicit read-only request" if read_only
             else "deterministic role/task category exposure"),
            read_only, advisory,
        )
