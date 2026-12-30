#!/usr/bin/env python3
"""Writes the reference of the engine's desc types: what a level, a prefab or a data document may hold (#2247).

Asks the editor itself over MCP (desc.types, then component.schema of each type), so the page says what this build reads.

    tools/write_desc_reference.py --editor <editor> --output desc-types.md [--stderr editor.log] -- <editor args>
    tools/write_desc_reference.py --self-test

The editor args name a project (`--project projects/sandbox`); the types of its module are left out.
"""
import argparse
import json
import sys

from headless_mcp_smoke import PROTOCOL_VERSION, EditorSession, SmokeFailure, call_tool

SECTIONS = (
    ("Components", "Entries of `components` of a node in a level or a prefab.", lambda item: item["is_component"]),
    ("Documents", "Files of their own (`*.desc`), opened in the Inspector.", lambda item: item["is_document"]),
    ("Other types", "Parts of the types above and files with an editor or a loader of their own.", lambda item: True),
)
GENERIC = ("a res:// tag, or the {guid, path} reference", "a tag of a desc")


def compact(value):
    if isinstance(value, float) and value.is_integer():
        value = int(value)
    if isinstance(value, list):
        return "[" + ", ".join(compact(part) for part in value) + "]"
    return json.dumps(value, ensure_ascii=False)


def is_reference(schema):
    return any(set(option.get("properties", {})) == {"guid", "path"} for option in schema.get("oneOf", []))


def type_of(schema):
    if "anyOf" in schema:
        parts = [type_of(option) for option in schema["anyOf"]]
        return " or ".join(dict.fromkeys(parts))
    if is_reference(schema):
        return "file"
    if "enum" in schema:
        return ", ".join(f"`{value}`" for value in schema["enum"])
    kind = schema.get("type")
    if kind == "array":
        items = type_of(schema.get("items", {}))
        size = schema.get("minItems")
        return f"{size} numbers" if size and size == schema.get("maxItems") else f"list of {items}"
    if kind == "object":
        values = schema.get("additionalProperties")
        return f"map of {type_of(values)}" if isinstance(values, dict) else "object"
    if isinstance(kind, list):
        return " or ".join(kind)
    return kind or "any"


def bounds_of(schema):
    if "anyOf" in schema:
        return next(filter(None, map(bounds_of, schema["anyOf"])), "")
    inner = schema if "minimum" in schema or "maximum" in schema else schema.get("items", {})
    low, high = inner.get("minimum"), inner.get("maximum")
    if low is None and high is None:
        return ""
    if high is None:
        return f"from {compact(low)}"
    return f"up to {compact(high)}" if low is None else f"{compact(low)} to {compact(high)}"


def first(schema, key):
    if key in schema:
        return schema[key]
    return next((option[key] for option in schema.get("anyOf", []) if key in option), None)


def rows_of(properties, prefix=""):
    for name, schema in properties.items():
        if name == "__type":
            continue
        nested = schema.get("properties") if schema.get("type") == "object" else None
        items = schema.get("items", {})
        if schema.get("type") == "array" and items.get("type") == "object":
            nested = items.get("properties")
        notes = []
        text = first(schema, "description") or ""
        if text and not text.startswith(GENERIC):
            notes.append(text)
        if bounds := bounds_of(schema):
            notes.append(bounds)
        if schema.get("x-degrees"):
            notes.append("degrees")
        if schema.get("readOnly"):
            notes.append("read only")
        default = compact(first(schema, "default")) if first(schema, "default") is not None else ""
        if len(default) > 60:
            default = "..."
        yield prefix + name, type_of(schema), default, "; ".join(notes)
        if nested:
            yield from rows_of(nested, f"{prefix}{name}[]." if schema.get("type") == "array" else f"{prefix}{name}.")


def cell(text):
    return text.replace("\\", "\\\\").replace("|", "\\|").replace("\n", " ").replace("<", "&lt;")


def render_type(item, schema):
    lines = [f"### {item['type']}", ""]
    if schema is None:
        return lines + ["No description of its fields.", ""]
    rows = list(rows_of(schema.get("properties", {})))
    if not rows:
        return lines + ["No fields.", ""]
    lines += ["| Field | Value | Default | Notes |", "|---|---|---|---|"]
    for name, kind, default, notes in rows:
        lines.append(f"| `{name}` | {cell(kind)} | {f'`{cell(default)}`' if default else ''} | {cell(notes)} |")
    return lines + [""]


def render(items, schemas):
    lines = ["# Desc types of the engine", "",
             "Generated from the engine this page came with. The name of a type is the `__type` of its JSON object; a field that is",
             "left out has its default. In the editor `desc.types` lists the types of your own module too, and `component.schema` gives",
             "the JSON Schema of one.", ""]
    left = [item for item in items if item["from"] == "engine"]
    for title, about, belongs in SECTIONS:
        chosen = [item for item in left if belongs(item)]
        left = [item for item in left if not belongs(item)]
        lines += [f"## {title}", "", about, ""]
        for item in chosen:
            lines += render_type(item, schemas.get(item["type"]))
    return "\n".join(lines).rstrip("\n") + "\n"


def ask_editor(command, stderr_path):
    session = EditorSession(command, stderr_path, request_timeout=60, overall_timeout=180)
    try:
        session.request(1, "initialize", {"protocolVersion": PROTOCOL_VERSION, "capabilities": {},
                                          "clientInfo": {"name": "write_desc_reference", "version": "1"}})
        session.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        failed, answer, text = call_tool(session, 2, "desc_types")
        if failed:
            raise SmokeFailure(f"desc_types answered with an error: {text}")
        schemas = {}
        for number, item in enumerate(answer["items"]):
            if item["from"] != "engine" or not item["has_schema"]:
                continue
            failed, described, text = call_tool(session, 3 + number, "component_schema", {"type": item["type"]})
            if failed:
                raise SmokeFailure(f"component_schema of {item['type']} answered with an error: {text}")
            schemas[item["type"]] = described["schema"]
        code = session.close_and_wait(30)
        if code != 0:
            raise SmokeFailure(f"the editor exited with {code}")
        return answer["items"], schemas
    finally:
        session.kill()
        session.close_files()


def self_test():
    reference = {"oneOf": [{"type": "string"}, {"type": "object", "properties": {"guid": {}, "path": {}}}],
                 "description": "a res:// tag, or the {guid, path} reference the editor writes for a file with an ID", "default": ""}
    items = [
        {"type": "light", "is_component": True, "is_document": False, "has_schema": True, "from": "engine"},
        {"type": "look", "is_component": False, "is_document": True, "has_schema": True, "from": "engine"},
        {"type": "old", "is_component": False, "is_document": False, "has_schema": False, "from": "engine"},
        {"type": "game.config", "is_component": False, "is_document": True, "has_schema": True, "from": "module"},
    ]
    schemas = {
        "light": {"properties": {
            "range": {"type": "number", "minimum": 0.01, "maximum": 1000.0, "default": 5.0, "description": "Where it ends"},
            "color": {"type": "array", "items": {"type": "number"}, "minItems": 4, "maxItems": 4, "default": [1.0, 1.0, 1.0, 1.0]},
            "angle": {"type": "number", "default": 90.0, "x-degrees": True},
            "__type": {"const": "light"}}},
        "look": {"properties": {
            "shader": reference,
            "queue": {"anyOf": [{"enum": ["a", "b"], "default": "a", "description": "x|y"}, {"type": "null"}]},
            "steps": {"type": "array", "items": {"type": "object", "properties": {"time": {"type": "number"}}}},
            "sizes": {"type": "object", "additionalProperties": {"type": "integer"}}}},
    }
    page = render(items, schemas)
    wanted = [
        "| `range` | number | `5` | Where it ends; 0.01 to 1000 |",
        "| `color` | 4 numbers | `[1, 1, 1, 1]` |  |",
        "| `angle` | number | `90` | degrees |",
        "| `shader` | file | `\"\"` |  |",
        "| `queue` | `a`, `b` or null | `\"a\"` | x\\|y |",
        "| `steps` | list of object |  |  |",
        "| `steps[].time` | number |  |  |",
        "| `sizes` | map of integer |  |  |",
        "No description of its fields.",
    ]
    missing = [line for line in wanted if line not in page]
    order = [page.find(part) for part in ("## Components", "### light", "## Documents", "### look", "## Other types", "### old")]
    if missing or order != sorted(order) or -1 in order or "game.config" in page or "__type` |" in page:
        print(f"write_desc_reference self-test: missing {missing}, order {order}\n{page}")
        return 1
    print("write_desc_reference: self-test passed")
    return 0


def main():
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--editor", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--stderr")
    parser.add_argument("editor_args", nargs="*")
    args = parser.parse_args()
    try:
        items, schemas = ask_editor([args.editor, "--headless", "--mcp-stdio", *args.editor_args], args.stderr)
    except SmokeFailure as error:
        print(f"::error::{error}")
        return 1
    if "camera_desc" not in schemas or "material_desc" not in schemas:
        print(f"::error::the editor described only {sorted(schemas)}")
        return 1
    with open(args.output, "w", encoding="utf-8", newline="\n") as file:
        file.write(render(items, schemas))
    print(f"{args.output}: {len(schemas)} types")
    return 0


if __name__ == "__main__":
    sys.exit(main())
