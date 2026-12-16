# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Build an isolated EXPLORATION-02 candidate against the preregistered tree."""
from pathlib import Path
import difflib, hashlib, json, sys

D=Path(__file__).resolve().parent
ROOT=D.parents[2]
spec=json.loads((D/"scenario.json").read_text())
def sha(b): return hashlib.sha256(b).hexdigest()
def replace(s,old,new):
    assert s.count(old)==1, ("unexpected source",old[:100],s.count(old))
    return s.replace(old,new)
def read(name):
    b=(ROOT/name).read_bytes()
    assert sha(b)==spec["original_sha256"][name],name
    return b.decode()
loop="client/agent/loop.py"
core="client/runtime/agent_core_turn.py"
module="client/runtime/exploration_controller.py"
a=read(loop)
b=replace(a,
"        advisory: Callable[[ToolRecord], str | None] | None = None,\n",
"        advisory: Callable[[ToolRecord], str | None] | None = None,\n"
"        batch_review: Callable[[], tuple[bool, str | None]] | None = None,\n")
b=replace(b,
"            continue\n\n        if not content and after_tools and not empty_nudged:",
"""            # Experimental structured review runs only at a natural batch
            # boundary. It cannot dispatch tools or change canonical records.
            if (batch_review is not None and not cancelled()
                    and result.iterations < max_iterations
                    and len(result.records) < max_tool_calls):
                used, note = batch_review()
                result.iterations += int(used)
                if note:
                    messages[-1]["content"] += "\\n\\n[Harness advisory] " + note

            continue

        if not content and after_tools and not empty_nudged:""")
c=read(core)
e=replace(c,"        pending_advisory = {}\n","        pending_advisory = {}\n        exploration_controller = None\n")
e=replace(e,"            if exploration is not None:\n                advice = exploration.observe(",
"""            if exploration_controller is not None:
                exploration_controller.observe(item, status=envelope.status.value,
                                               changed=changed, verified=verified)
            if exploration is not None:
                advice = exploration.observe(""")
e=replace(e,"                    stall_advised = True\n                    count = observation.consecutive_without_progress",
"""                    stall_advised = True
                    if exploration_controller is not None:
                        exploration_controller.trigger("stall")
                    count = observation.consecutive_without_progress""")
e=replace(e,"                if review is not None:\n                    if not stall_advised:",
"""                if review is not None:
                    if exploration_controller is not None:
                        exploration_controller.trigger("periodic")
                    if not stall_advised:""")
e=replace(e,"def _measured(context, span, raw, totals, *, replayed=False):",
            "def _measured(context, span, raw, totals, *, replayed=False, purpose=\"coding_core\"):")
assert e.count('purpose="coding_core", task_totals=')==2
e=e.replace('purpose="coding_core", task_totals=','purpose=purpose, task_totals=')
e=replace(e,"        def model(messages, tools, max_tokens):\n",
            "        def model(messages, tools, max_tokens, *, purpose=\"coding_core\"):\n")
e=replace(e,"            recorder = self._begin_core_turn(context, messages, bool(tools))",
"""            recorder = (self._begin_core_turn(context, messages, bool(tools))
                        if purpose == "coding_core" else None)""")
e=replace(e,'            span_metadata = {"purpose": "coding_core", "use_tools": bool(tools),',
            '            span_metadata = {"purpose": purpose, "use_tools": bool(tools),')
e=replace(e,"            _measured(context, span, raw, totals, replayed=replayed)",
            "            _measured(context, span, raw, totals, replayed=replayed, purpose=purpose)")
e=replace(e,"        def run_pass(history, request, rounds, calls):",
"""        def review_notice(kind, metadata):
            context.observer.notice(kind, metadata)
            invalid = kind == "exploration_review_invalid"
            context.trace.emit(EventType.REVIEW_FAILED if invalid else EventType.REVIEW_FINISHED,
                               context.task_id,
                               status=EventStatus.FAILED if invalid else EventStatus.OK,
                               metadata=dict(metadata, purpose="exploration_controller",
                                             advisory_only=True))

        def run_pass(history, request, rounds, calls):""")
e=replace(e,"            core = core_loop.run(\n",
"""            nonlocal exploration_controller
            # Candidate only; recordings of this experiment are not yet replay-compatible.
            if not replayed:
                from runtime.exploration_controller import ExplorationController
                exploration_controller = ExplorationController(
                    objective, context.working_state.acceptance_criteria)
            else:
                exploration_controller = None

            def review_batch():
                return exploration_controller.review(
                    lambda m, t, cap: model(m, t, cap, purpose="exploration_review"),
                    review_notice, max_tokens)

            core = core_loop.run(
""")
e=replace(e,"                advisory=take_advisory,\n",
"""                advisory=take_advisory,
                batch_review=review_batch if exploration_controller is not None else None,
""")
m=(D/"exploration_controller.py").read_text()
assert not (ROOT/module).exists()
files={loop:(a,b),core:(c,e),module:("",m)}
patch=""
for name,(old,new) in files.items():
    compile(new,name,"exec")
    patch+="".join(difflib.unified_diff(old.splitlines(True),new.splitlines(True),
                     fromfile="a/"+name if old else "/dev/null",tofile="b/"+name))
(D/"candidate.patch").write_text(patch)
manifest={"original_sha256":spec["original_sha256"],
          "candidate_sha256":{name:sha(new.encode()) for name,(_,new) in files.items()},
          "patch_sha256":sha(patch.encode())}
(D/"candidate_manifest.json").write_text(json.dumps(manifest,indent=2)+"\n")
if "--install" in sys.argv:
    backup=D/"restore";backup.mkdir(exist_ok=False)
    for name,(old,new) in files.items():
        if old:(backup/Path(name).name).write_bytes(old.encode())
    for name,(_,new) in files.items():(ROOT/name).write_bytes(new.encode())
    print("Installed temporary candidate; restore before any live task reads the source.")
else:
    print("Prepared candidate only",manifest)
