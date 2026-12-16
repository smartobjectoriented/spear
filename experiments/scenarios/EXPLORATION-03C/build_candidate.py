# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
from pathlib import Path
import difflib,hashlib,json,sys
D=Path(__file__).resolve().parent
ROOT=D.parents[2]
spec=json.loads((D/"scenario.json").read_text())
def sha(b):return hashlib.sha256(b).hexdigest()
def rep(s,a,b):
 assert s.count(a)==1,(a[:80],s.count(a))
 return s.replace(a,b)
loop="client/agent/loop.py";core="client/runtime/agent_core_turn.py"
def read(name):
 b=(ROOT/name).read_bytes()
 assert sha(b)==spec["source_sha256"][name],name
 return b.decode()
a=read(loop);c=read(core)
b=rep(a,"def run(*, model: Callable, host: Host, system: str, history: list, request: str,\n","_CHECKPOINT_PREFIX = \"SPEAR_CHECKPOINT \"\n\n\ndef _checkpoint_prompt(reasons, count):\n    return (\n        \"Objective checkpoint (\" + \", \".join(reasons) + \"). Use the existing \"\n        \"conversation and numbered observations; do not reread merely to prepare \"\n        \"this checkpoint. In your NEXT ordinary assistant response, put exactly \"\n        \"one compact JSON line before your normal tool calls or final answer:\\n\"\n        'SPEAR_CHECKPOINT {\"decision\":\"CONTINUE\",\"evidence\":[\"E1\"],'\n        '\"remaining\":\"one unresolved fact\",\"next\":\"one discriminating action\"}\\n'\n        \"Choose CONTINUE or REORIENT with the actual next tool call(s), or \"\n        \"COMPLETE or BLOCKED with your normal final answer and no tool calls. \"\n        \"COMPLETE requires no remaining uncertainty relevant to the request; \"\n        \"BLOCKED requires a concrete unresolved blocker. For either final decision \"\n        \"use an empty next string. Cite the relevant actual observation IDs E1 through E\"\n        + str(count) + \"; keep remaining and next under 300 characters each. \"\n        \"Do not invent evidence. This is a brief checkpoint, not a second \"\n        \"investigation, and it does not change permissions or prove completion.\")\n\n\ndef _parse_checkpoint(content, calls, records):\n    \"\"\"Validate a proposed decision, never the semantic truth of its evidence.\n\n    Return clean user text and a small audit event. Missing or invalid\n    checkpoints do not block, retry, or change tool execution.\n    \"\"\"\n    first, sep, rest = content.partition(\"\\n\")\n    if not first.startswith(_CHECKPOINT_PREFIX):\n        return content, {\"status\": \"missing\"}\n    clean = rest.strip() if sep else \"\"\n    try:\n        obj = json.loads(first[len(_CHECKPOINT_PREFIX):])\n        if not isinstance(obj, dict) or set(obj) != {\n                \"decision\", \"evidence\", \"remaining\", \"next\"}:\n            raise ValueError(\"fields\")\n        decision, refs = obj[\"decision\"], obj[\"evidence\"]\n        remaining, action = obj[\"remaining\"], obj[\"next\"]\n        if not isinstance(decision, str) or decision not in (\n                \"CONTINUE\", \"REORIENT\", \"COMPLETE\", \"BLOCKED\"):\n            raise ValueError(\"decision\")\n        if (not isinstance(refs, list) or not refs\n                or any(not isinstance(x, str) for x in refs)\n                or len(set(refs)) != len(refs)):\n            raise ValueError(\"evidence\")\n        known = {f\"E{i+1}\": r for i, r in enumerate(records)}\n        if any(x not in known for x in refs):\n            raise ValueError(\"unknown_evidence\")\n        if any(not isinstance(x, str) or len(x) > 300\n               for x in (remaining, action)):\n            raise ValueError(\"length_or_type\")\n        if decision in (\"CONTINUE\", \"REORIENT\"):\n            if not calls or not remaining.strip() or not action.strip():\n                raise ValueError(\"continuation_shape\")\n        else:\n            if calls or action.strip() or not clean:\n                raise ValueError(\"final_shape\")\n            if decision == \"COMPLETE\" and (remaining.strip() or not any(\n                    known[x].ok and not known[x].refused for x in refs)):\n                raise ValueError(\"completion_evidence\")\n            if decision == \"BLOCKED\" and not remaining.strip():\n                raise ValueError(\"blocker\")\n    except (ValueError, TypeError, RecursionError) as exc:\n        return clean, {\"status\": \"invalid\", \"reason\": (\n            str(exc) if type(exc) is ValueError else type(exc).__name__)[:80]}\n    return clean, {\"status\": \"valid\", \"decision\": decision,\n                   \"evidence_refs\": refs, \"proposed_tools\": [c[\"name\"] for c in calls],\n                   \"remaining_present\": bool(remaining.strip())}\n\n\n"+"def run(*, model: Callable, host: Host, system: str, history: list, request: str,\n")
b=rep(b,"        advisory: Callable[[ToolRecord], str | None] | None = None,\n","        advisory: Callable[[ToolRecord], str | None] | None = None,\n        checkpoint: Callable[[], tuple[str, ...]] | None = None,\n        on_checkpoint: Callable[[dict], None] | None = None,\n")
b=rep(b,"    empty_nudged = after_tools = False\n","    empty_nudged = after_tools = False\n    checkpoint_pending = False\n    checkpoint_missed = False\n    checkpoint_at = None\n")
b=rep(b,"        if calls:\n            invalid = {}\n",'''        checkpoint_content = None
        if checkpoint_pending or (checkpoint_at is not None
                                  and content.startswith(_CHECKPOINT_PREFIX)):
            original_content = content
            content, assessment = _parse_checkpoint(content, calls, result.records)
            if assessment["status"] == "missing":
                # A tool-call response may contain no visible text. Do not
                # retry or reprompt; accept a later checkpoint in this turn.
                if on_checkpoint is not None and (not checkpoint_missed or not calls):
                    on_checkpoint(dict(assessment, actions=len(result.records),
                                       requested_at=checkpoint_at, late=checkpoint_missed))
                checkpoint_missed = True
                checkpoint_pending = bool(calls)
            else:
                if assessment["status"] == "valid" and calls:
                    checkpoint_content = original_content
                if on_checkpoint is not None:
                    on_checkpoint(dict(assessment, actions=len(result.records),
                                       requested_at=checkpoint_at, late=checkpoint_missed,
                                       unsolicited=not checkpoint_pending))
                checkpoint_pending = False

        if calls:
            invalid = {}
''')
b=rep(b,"            calls = unique\n            messages.append(_assistant(content, calls))\n","            calls = unique\n            messages.append(_assistant(checkpoint_content or content, calls))\n")
b=rep(b,"                note = advisory(record) if advisory is not None else None\n","                if checkpoint is not None:\n                    output = f\"[Observation E{len(result.records)}]\\n\" + output\n                note = advisory(record) if advisory is not None else None\n")
b=rep(b,"            continue\n\n        if not content and after_tools and not empty_nudged:",'''            if (checkpoint is not None and not cancelled()
                    and result.iterations < max_iterations
                    and len(result.records) < max_tool_calls):
                reasons = checkpoint()
                if reasons:
                    messages[-1]["content"] += "\\n\\n[Harness advisory] " + _checkpoint_prompt(
                        reasons, len(result.records))
                    checkpoint_pending = True
                    checkpoint_missed = False
                    checkpoint_at = len(result.records)

            continue

        if not content and after_tools and not empty_nudged:''')
b=rep(b,'        final = strip_think_blocks(turn.text or "").strip()\n',
        '        final = strip_think_blocks(turn.text or "").strip()\n'
        '        if checkpoint_at is not None and final.startswith(_CHECKPOINT_PREFIX):\n'
        '            final = final.partition("\\n")[2].strip()\n')
e=rep(c,"        pending_advisory = {}\n","        pending_advisory = {}\n        checkpoint_reasons = set()\n")
e=rep(e,"                    stall_advised = True\n                    count = observation.consecutive_without_progress","                    stall_advised = True\n                    checkpoint_reasons.add(\"stall\")\n                    count = observation.consecutive_without_progress")
e=rep(e,"                if review is not None:\n                    if not stall_advised:","                if review is not None:\n                    checkpoint_reasons.add(\"periodic\")\n                    if not stall_advised:")
e=rep(e,"        def run_pass(history, request, rounds, calls):",'''        def take_checkpoint():
            reasons = tuple(sorted(checkpoint_reasons))
            checkpoint_reasons.clear()
            return reasons

        def checkpoint_notice(metadata):
            valid = metadata["status"] == "valid"
            context.trace.emit(EventType.REVIEW_FINISHED if valid else EventType.REVIEW_FAILED,
                               context.task_id,
                               status=EventStatus.OK if valid else EventStatus.FAILED,
                               metadata=dict(metadata, purpose="integrated_checkpoint",
                                             advisory_only=True))

        def run_pass(history, request, rounds, calls):''')
e=rep(e,"            core = core_loop.run(\n","            checkpoint_reasons.clear()\n            core = core_loop.run(\n")
e=rep(e,"                advisory=take_advisory,\n","                advisory=take_advisory,\n                checkpoint=take_checkpoint if not replayed else None,\n                on_checkpoint=checkpoint_notice if not replayed else None,\n")
files={loop:(a,b),core:(c,e)}
patch=""
for name,(old,new) in files.items():
 compile(new,name,"exec")
 patch+="".join(difflib.unified_diff(old.splitlines(True),new.splitlines(True),fromfile="a/"+name,tofile="b/"+name))
(D/"candidate.patch").write_text(patch)
m={"original_sha256":{n:sha(x.encode()) for n,(x,y) in files.items()},"candidate_sha256":{n:sha(y.encode()) for n,(x,y) in files.items()},"patch_sha256":sha(patch.encode())}
(D/"candidate_manifest.json").write_text(json.dumps(m,indent=2)+"\n")
if "--install" in sys.argv:
 backup=D/"restore";backup.mkdir(exist_ok=False)
 for n,(x,y) in files.items():(backup/Path(n).name).write_bytes(x.encode())
 for n,(x,y) in files.items():(ROOT/n).write_bytes(y.encode())
 print("Temporary candidate installed")
else:print("Candidate prepared",m)
