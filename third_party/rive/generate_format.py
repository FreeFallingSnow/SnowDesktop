"""Emit a conservative v7 vector allowlist from the pinned rive_native headers."""
import pathlib
import re
import sys
import textwrap

root = pathlib.Path(sys.argv[1]) / "runtime/include/rive/generated"
registry = (root / "core_registry.hpp").read_text(encoding="utf8")
keys, owners = {}, {}
for path in root.rglob("*_base.hpp"):
    body = path.read_text(encoding="utf8")
    name = re.search(r"class (\w+Base)\s*:", body)
    if name:
        owners[name[1]] = set(re.findall(r"case (\w+)::typeKey:", body)) | {name[1]}
        for key, value in re.findall(r"uint16_t\s+(\w+Key)\s*=\s*(\d+);", body):
            keys[name[1] + "::" + key] = int(value)

types, classes = {}, {}
for key in re.findall(r"case (\w+::typeKey):", registry.split("makeCoreInstance(")[1].split("default:")[0]):
    if not re.search(r"Script|Asset|Image|Audio|Font|Text|Shader|Mesh|File|Video|Blob", key):
        types[keys[key]] = "+"
        classes[keys[key]] = key.split("::")[0]
fields = {}
pending, owner, exact = [], {}, set()
for line in registry.split("static int propertyFieldId(")[1].split("return -1;")[0].splitlines():
    case = re.search(r"case (\w+::\w+PropertyKey):", line)
    if case:
        pending.append(keys[case[1]])
        owner[keys[case[1]]] = case[1].split("::")[0]
    field = re.search(r"return Core(\w+)Type::id;", line)
    if field:
        code = {"Uint":"u", "Int":"u", "String":"s", "Bytes":"s",
                "Bool":"b", "Double":"f", "Color":"c"}[field[1]]
        fields.update(dict.fromkeys(pending, code))
        if field[1] in ("Bool", "Bytes", "Int"):
            exact.update(pending)
        pending = []

with pathlib.Path(__file__).with_name("vector_format.h").open("w", encoding="utf8", newline="\n") as out:
    print("// Derived from Rive core_registry.hpp. See runtime-LICENSE.\n#pragma once\n#include <string_view>\n", file=out)
    print("namespace snowdesktop::widget::rive_format\n{", file=out)
    for name, table in (("objects", types), ("fields", fields)):
        print("inline constexpr std::string_view " + name + " =", file=out)
        text = "".join(table.get(i, ".") for i in range(max(table) + 1))
        print("\n".join('    "' + chunk + '"' for chunk in textwrap.wrap(text, 80)) + ";", file=out)
    # The core skips unknown uint, double, color and string properties.
    # All other field kinds require exact ownership for byte alignment.
    print("inline constexpr bool OwnsField(unsigned object, unsigned key)\n{\n    switch (key)\n    {", file=out)
    for key in sorted(exact):
        expr = " || ".join(f"object == {i}" for i, name in sorted(classes.items()) if owner[key] in owners[name])
        print(f"    case {key}: return {expr or 'false'};", file=out)
    print("    default: return true;\n    }\n}\n}", file=out)
