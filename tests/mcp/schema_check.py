#!/usr/bin/env python3
"""Stdlib-only checker for the MCP tool schemas (the JSON Schema subset of
the MCP plan 2.6; Python twin of src/core/ai/SchemaCheck.cpp).

    check_subset(schema, strict=True) -> [problems]   the schema itself
    validate(schema, value) -> [problems]             a value against it

Subset: type (string or list; "integer" = number without fraction, bool is
never a number), properties, required, items, enum, minimum, maximum,
minItems, maxItems, additionalProperties (bool), description, default,
title. strict=True also requires every `required` name to be declared in
`properties` (the read tools; the slice-1 edit tool schemas are minimal).
"""

ALLOWED = {"type", "properties", "required", "items", "enum", "minimum", "maximum", "minItems",
           "maxItems", "description", "default", "additionalProperties", "title"}
TYPES = {"object", "array", "string", "number", "integer", "boolean", "null"}


def _is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _type_ok(t, v):
    if t == "integer":
        return _is_num(v) and float(v).is_integer()
    if t == "number":
        return _is_num(v)
    if t == "boolean":
        return isinstance(v, bool)
    if t == "string":
        return isinstance(v, str)
    if t == "null":
        return v is None
    if t == "array":
        return isinstance(v, list)
    if t == "object":
        return isinstance(v, dict)
    return False


def check_subset(s, path="$", strict=True):
    out = []
    if not isinstance(s, dict):
        return [f"{path}: schema is not an object"]
    for k in s:
        if k not in ALLOWED:
            out.append(f"{path}: keyword {k!r} not in the subset")
    t = s.get("type")
    tl = t if isinstance(t, list) else [t]
    if t is None:
        out.append(f"{path}: no type")
    elif not tl or not all(isinstance(x, str) and x in TYPES for x in tl):
        out.append(f"{path}: bad type {t!r}")
    if "additionalProperties" in s and not isinstance(s["additionalProperties"], bool):
        out.append(f"{path}: additionalProperties must be a boolean")
    if "enum" in s and (not isinstance(s["enum"], list) or not s["enum"]):
        out.append(f"{path}: enum must be a non-empty list")
    if "description" in s and not isinstance(s["description"], str):
        out.append(f"{path}: description must be a string")
    for k in ("minimum", "maximum"):
        if k in s and not _is_num(s[k]):
            out.append(f"{path}: {k} must be a number")
    for k in ("minItems", "maxItems"):
        if k in s and not (_is_num(s[k]) and float(s[k]).is_integer()):
            out.append(f"{path}: {k} must be an integer")
    props = s.get("properties")
    if props is not None:
        if not isinstance(props, dict):
            out.append(f"{path}: properties must be an object")
        else:
            for k, sub in props.items():
                out += check_subset(sub, f"{path}.{k}", strict)
    req = s.get("required")
    if req is not None:
        if not isinstance(req, list) or not all(isinstance(r, str) for r in req):
            out.append(f"{path}: required must be a list of strings")
        elif strict:
            for r in req:
                if r not in (props or {}):
                    out.append(f"{path}: required {r!r} not declared in properties")
    if "items" in s:
        out += check_subset(s["items"], f"{path}[]", strict)
    if "default" in s and t is not None:
        if not any(_type_ok(x, s["default"]) for x in tl):
            out.append(f"{path}: default does not match the type")
    return out


def validate(s, v, path="$"):
    out = []
    t = s.get("type")
    if t is not None:
        tl = t if isinstance(t, list) else [t]
        if not any(_type_ok(x, v) for x in tl):
            return [f"{path}: expected {t}, got {type(v).__name__} {v!r:.80}"]
    if "enum" in s and v not in s["enum"]:
        out.append(f"{path}: {v!r} not in enum {s['enum']}")
    if _is_num(v):
        if "minimum" in s and v < s["minimum"]:
            out.append(f"{path}: {v} < minimum {s['minimum']}")
        if "maximum" in s and v > s["maximum"]:
            out.append(f"{path}: {v} > maximum {s['maximum']}")
    if isinstance(v, list):
        if "minItems" in s and len(v) < s["minItems"]:
            out.append(f"{path}: fewer than {s['minItems']} items")
        if "maxItems" in s and len(v) > s["maxItems"]:
            out.append(f"{path}: more than {s['maxItems']} items")
        if "items" in s:
            for i, x in enumerate(v):
                out += validate(s["items"], x, f"{path}[{i}]")
    if isinstance(v, dict):
        props = s.get("properties", {})
        for r in s.get("required", []):
            if r not in v:
                out.append(f"{path}: missing required {r!r}")
        for k, x in v.items():
            if k in props:
                out += validate(props[k], x, f"{path}.{k}")
            elif s.get("additionalProperties") is False:
                out.append(f"{path}: unexpected key {k!r}")
    return out


def check_tool(tool, strict=True):
    """Problems of one tools/list entry (name, description, schemas, annotations)."""
    out = []
    n = tool.get("name", "?")
    if not isinstance(tool.get("description"), str) or not tool["description"]:
        out.append(f"{n}: no description")
    ins = tool.get("inputSchema")
    if not isinstance(ins, dict) or ins.get("type") != "object":
        out.append(f"{n}: inputSchema must be an object schema")
    else:
        out += [f"{n} inputSchema {p}" for p in check_subset(ins, strict=strict)]
        if strict and ins.get("additionalProperties") is not False:
            out.append(f"{n}: inputSchema must have additionalProperties false")
    if "outputSchema" in tool:
        o = tool["outputSchema"]
        out += [f"{n} outputSchema {p}" for p in check_subset(o, strict=True)]
        if o.get("type") != "object" or o.get("additionalProperties") is not True:
            out.append(f"{n}: outputSchema must be an open object schema")
    ann = tool.get("annotations", {})
    for k in ("readOnlyHint", "destructiveHint", "idempotentHint", "openWorldHint"):
        if not isinstance(ann.get(k), bool):
            out.append(f"{n}: annotations.{k} missing")
    return out


if __name__ == "__main__":
    import json
    import sys
    rc = 0
    for p in sys.argv[1:]:
        with open(p) as f:
            probs = check_tool(json.load(f))
        for x in probs:
            print(f"{p}: {x}")
        rc |= bool(probs)
    sys.exit(rc)
