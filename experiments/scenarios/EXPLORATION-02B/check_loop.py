# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
from pathlib import Path
import sys,runpy,types,json
from unittest.mock import patch
from types import SimpleNamespace as N
d=Path("experiments/scenarios/EXPLORATION-02B")
sys.path.insert(0,str(Path("client").resolve()))
from agent.host import ToolRecord
from models.model_backend import RawTurn
data=runpy.run_path(str(d/"build_candidate.py"))
mod=types.ModuleType("agent.experimental_loop");mod.__package__="agent"
sys.modules[mod.__name__]=mod
exec(compile(data["files"]["client/agent/loop.py"][1],"candidate_loop","exec"),mod.__dict__)
def exercise(*,limit=10,rounds=10,halt=False,cancel=False,trigger=True):
 events=[];seen=[];executed=[];state={"cancelled":False}
 def model(messages,tools,cap):
  seen.append([dict(m) for m in messages])
  if len(seen)==1:
   return RawTurn("",tuple({"id":f"c{i}","name":"read_file","arguments":json.dumps({"path":f"file{i}"})} for i in (1,2)),"tool_calls")
  return RawTurn("Final answer",(),"stop")
 def execute(host,tool_state,call_id,name,args,names):
  executed.append(call_id);events.append(call_id)
  if cancel:state["cancelled"]=True
  return "original "+call_id,ToolRecord(call_id,name,args,"original "+call_id,True)
 def review():
  events.append("review")
  return (True,"structured decision") if trigger else (False,None)
 def guardrails(*args):
  return args[-1],N(tool_name="read_file",code="fixture",count=1) if halt else None
 with patch.object(mod.dispatch,"check_contract",lambda x:None),patch.object(mod.dispatch,"execute",execute),patch.object(mod,"_guardrails",guardrails):
  result=mod.run(model=model,host=N(),system="system",history=[],request="objective",
   tool_definitions=[{"function":{"name":"read_file"}}],max_iterations=rounds,max_tool_calls=limit,
   context_window=1048576,batch_review=review,cancelled=lambda:state["cancelled"])
 return result,events,seen
r,e,s=exercise()
assert e==["c1","c2","review"] and r.iterations==3 and r.stop=="completed"
assert r.records[-1].result=="original c2"
assert "structured decision" in s[-1][-1]["content"]
assert "structured decision" not in s[-1][-2]["content"]
r,e,s=exercise(limit=2);assert e==["c1","c2"] and r.stop=="tool_budget"
r,e,s=exercise(rounds=1);assert e==["c1","c2"] and r.stop=="iterations"
r,e,s=exercise(halt=True);assert e==["c1","c2"] and r.stop=="halted"
r,e,s=exercise(cancel=True);assert e==["c1"] and r.stop=="cancelled"
r,e,s=exercise(trigger=False);assert r.iterations==2 and "structured decision" not in s[-1][-1]["content"]
checks=["review after whole batch","review consumes one round","canonical record unchanged","advisory only in model message","no review at tool limit","no review at round limit","no review after hard halt","no review after cancellation","no-trigger no round consumed"]
(d/"loop_checks.json").write_text(json.dumps({"checks":checks,"status":"passed"},indent=2)+"\n")
print("9 actual-loop deterministic checks passed")
