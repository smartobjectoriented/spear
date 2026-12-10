"""Parse a one-shot task contract supplied directly by the operator."""

import json

from evidence.task_contract import CheckSpec
from runtime.task_contract_runner import DeclaredCheck, TaskContractDeclaration


def parse_contract(text):
    """Strict JSON, no implicit commands, no model-derived acceptance criteria."""
    if len(text) > 32768:
        raise ValueError("contract exceeds 32768 characters")
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError("duplicate contract field: " + key)
            result[key] = value
        return result
    raw = json.loads(text, object_pairs_hook=unique)
    if not isinstance(raw, dict) or set(raw) != {"id", "checks"}:
        raise ValueError("contract must contain id and checks")
    def nonempty(value, name, limit):
        if not isinstance(value, str) or not value.strip() or len(value) > limit:
            raise ValueError("invalid " + name)
        return value
    contract_id = nonempty(raw["id"], "contract id", 128)
    if not isinstance(raw["checks"], list) or not 1 <= len(raw["checks"]) <= 16:
        raise ValueError("declare 1 to 16 checks")
    checks = []
    for item in raw["checks"]:
        if not isinstance(item, dict) or set(item) != {"id", "required", "scope", "command"}:
            raise ValueError("each check must contain id, required, scope, command")
        if type(item["required"]) is not bool:
            raise ValueError("required must be boolean")
        spec = CheckSpec(nonempty(item["id"], "check id", 128),
                         item["required"], nonempty(item["scope"], "scope", 512))
        checks.append(DeclaredCheck(spec, nonempty(item["command"], "command", 4096)))
    return TaskContractDeclaration(contract_id, tuple(checks))
