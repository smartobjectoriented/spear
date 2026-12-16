# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
from pathlib import Path
import sys,runpy,types,json
from unittest.mock import patch
from types import SimpleNamespace as N
d=Path("experiments/scenarios/EXPLORATION-03C")
sys.path.insert(0,str(Path("client").resolve()))
from agent.host import ToolRecord
from models.model_backend import RawTurn
data=runpy.run_path(str(d/"build_candidate.py"))
mod=types.ModuleType("agent.experimental_loop");mod.__package__="agent"
sys.modules[mod.__name__]=mod
exec(compile(data["files"]["client/agent/loop.py"][1],"candidate_loop","exec"),mod.__dict__)
def marker(decision="CONTINUE",refs=None,remaining="unresolved fact",action="read source"):
 return "SPEAR_CHECKPOINT "+json.dumps({"decision":decision,"evidence":refs or ["E1"],"remaining":remaining,"next":action})
def call(i):
 return {"id":f"c{i}","name":"read_file","arguments":json.dumps({"path":f"file{i}"})}
def exercise(response,*,later=None,limit=10,rounds=10,halt=False,cancel=False,trigger=True,ok=True):
 events=[];seen=[];executed=[];state={"cancelled":False,"trigger":trigger}
 def model(messages,tools,cap):
  seen.append([dict(m) for m in messages])
  if len(seen)==1:return RawTurn("",(call(1),call(2)),"tool_calls")
  if len(seen)==2:return response
  if len(seen)==3 and later is not None:return later
  return RawTurn("Final answer",(),"stop")
 def execute(host,tool_state,call_id,name,args,names):
  executed.append(call_id)
  if cancel:state["cancelled"]=True
  return "original "+call_id,ToolRecord(call_id,name,args,"original "+call_id,ok)
 def checkpoint():
  if state["trigger"]:
   state["trigger"]=False
   return ("periodic","stall")
  return ()
 def guardrails(*args):
  return args[-1],N(tool_name="read_file",code="fixture",count=1) if halt else None
 with patch.object(mod.dispatch,"check_contract",lambda x:None),patch.object(mod.dispatch,"execute",execute),patch.object(mod,"_guardrails",guardrails):
  result=mod.run(model=model,host=N(),system="system",history=[],request="objective",
   tool_definitions=[{"function":{"name":"read_file"}}],max_iterations=rounds,max_tool_calls=limit,
   context_window=1048576,checkpoint=checkpoint,on_checkpoint=events.append,
   cancelled=lambda:state["cancelled"])
 return result,events,seen,executed
r,e,s,x=exercise(RawTurn(marker(),(call(3),),"tool_calls"))
assert r.stop=="completed" and r.iterations==len(s)==3 and x==["c1","c2","c3"]
assert e[0]["status"]=="valid" and e[0]["actions"]==2 and e[0]["proposed_tools"]==["read_file"]
assert r.records[1].result=="original c2"
assert "[Observation E2]" in s[1][-1]["content"] and "periodic, stall" in s[1][-1]["content"]
assert "SPEAR_CHECKPOINT" in s[2][-2]["content"]
r,e,s,x=exercise(RawTurn(marker("COMPLETE",remaining="",action="")+"\nFinal answer",(),"stop"))
assert r.final=="Final answer" and r.iterations==2 and e[0]["decision"]=="COMPLETE"
r,e,s,x=exercise(RawTurn(marker("BLOCKED",action="")+"\nBlocked explanation",(),"stop"))
assert r.final=="Blocked explanation" and e[0]["decision"]=="BLOCKED"
for content,calls,expected in [
 ("Normal answer",(),"missing"),
 ("SPEAR_CHECKPOINT bad JSON\nNormal answer",(),"invalid"),
 (marker(refs=["E999"]),(call(3),),"invalid"),
 (marker("COMPLETE",remaining="",action=""),(call(3),),"invalid"),
 (marker("CONTINUE")+"\nNormal answer",(),"invalid")]:
 r,e,s,x=exercise(RawTurn(content,calls,"tool_calls" if calls else "stop"))
 assert e[0]["status"]==expected and r.stop=="completed"
 if calls:assert "c3" in x
 else:assert r.final=="Normal answer"
r,e,s,x=exercise(RawTurn(marker("COMPLETE",remaining="",action="")+"\nFinal answer",(),"stop"),ok=False)
assert e[0]["status"]=="invalid" and r.final=="Final answer"
for kw in [{"limit":2},{"rounds":1},{"halt":True},{"cancel":True},{"trigger":False}]:
 r,e,s,x=exercise(RawTurn("Normal answer",(),"stop"),**kw)
 assert not e,kw
 assert all("Objective checkpoint" not in m.get("content","") for batch in s for m in batch),kw
records=[ToolRecord(str(i),"read_file",{},"observed",True) for i in range(8)]
clean,assessment=mod._parse_checkpoint(marker("COMPLETE",refs=[f"E{i}" for i in range(1,9)],remaining="",action="")+"\nAnswer",[],records)
assert clean=="Answer" and assessment["status"]=="valid"
r,e,s,x=exercise(RawTurn("",(call(3),),"tool_calls"),later=RawTurn(marker("COMPLETE",remaining="",action="")+"\nFinal answer",(),"stop"))
assert r.final=="Final answer" and r.iterations==3 and x==["c1","c2","c3"]
assert [v["status"] for v in e]==["missing","valid"] and e[1]["late"] and e[1]["requested_at"]==2
assert sum("Objective checkpoint" in m.get("content","") for m in s[-1])==1
r,e,s,x=exercise(RawTurn(marker(),(call(3),),"tool_calls"),later=RawTurn(marker("COMPLETE",remaining="",action="")+"\nFinal answer",(),"stop"))
assert r.final=="Final answer" and e[-1]["unsolicited"]
checks=["delayed checkpoint accepted without extra call or prompt","unsolicited later control line stripped","eight valid references accepted","ordinary model call only","valid continuation","coalesced batch trigger","canonical result unchanged","checkpoint retained in tool-call history","valid completion stripped from answer","valid blocker","missing fallback","malformed fallback","unknown evidence rejected","contradictory complete rejected","contradictory continue rejected","failed-only complete rejected","no checkpoint at tool budget","no checkpoint at round budget","no checkpoint after halt","no checkpoint after cancellation","no checkpoint without trigger"]
(d/"checks.json").write_text(json.dumps({"checks":checks,"status":"passed"},indent=2)+"\n")
print(len(checks),"targeted actual-loop checks passed")
