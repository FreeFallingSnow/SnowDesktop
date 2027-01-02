"""Compare registration, declarations and documented static contract surfaces."""
import io
import json
from pathlib import Path
import re
import subprocess
import tarfile

from code_health import run, sources
from code_health_cleanup import reflected
from code_health_inventory import git
from code_health_sources import worktree


API = "src/widget/api/widget_public_api.inc"
FEATURES = "src/widget/api/widget_api_registry.cpp"
LUA = "widgets/snowdesktop-lua-widget/library/snowdesktop-v2.lua"
DOCS = "src/widget/authoring/widget_author_docs.inc"
MANIFEST = "src/widget/packages/widget_package_validation.cpp"
FIELDS = "src/widget/packages/widget_package_manifest_fields.cpp"
SCRIPT_MANIFEST = "src/widget/packages/widget_script_manifest.cpp"
COMMANDS = "tools/snowwidget/commands.h"
MAIN = "tools/snowwidget/main.cpp"
CONTROL = "src/platform/control/control_protocol.cpp"
PROTOCOL = "src/platform/control/README.md"
IPC = "src/settings/settings_ipc_values.h"
GUIDANCE = "src/settings/control_settings_guidance.h"
OWNERS = dict(lua=API, capability=FEATURES, manifest=MANIFEST, cli=COMMANDS,
              protocol=CONTROL, setting=IPC, package="widgets")


def release_files(tag):
    if not re.fullmatch(r"v\d+\.\d+\.\d+\.0", tag):
        raise ValueError("Expected a local vA.B.C.0 release tag")
    commit = git("rev-parse", "--verify", "refs/tags/" + tag + "^{commit}").strip()
    archive = subprocess.check_output(["git", "archive", "--format=tar", commit, "--",
                                       "src", "tools/snowwidget", "widgets/*/widget.json", LUA])
    with tarfile.open(fileobj=io.BytesIO(archive)) as tree:
        return commit, {item.name: tree.extractfile(item).read().decode("utf-8-sig", "replace")
                        for item in tree if item.isfile() and item.name.endswith(
                            (".h", ".cpp", ".inc", "widget.json", "snowdesktop-v2.lua"))}


def declarations(files):
    result = {}
    for path, text in files.items():
        if not path.endswith(".h"):
            continue
        for obj in re.finditer(r"^struct\s+(\w+)\s*(?:final\s*)?\{(.*?)^\};", text, re.M | re.S):
            for field in re.finditer(r"^[ \t]+([\w:<>]+)\s+(\w+)\s*([^;\n()]*)\s*;", obj[2], re.M):
                if field[3].strip() and not field[3].lstrip().startswith(("=", "{")):
                    continue
                result[obj[1], field[2]] = dict(type=field[1], initial=field[3].strip())
    return result


def extract(files):
    fields = declarations(files)
    signatures = dict(re.findall(r"^function\s+([\w.]+)(\([^\n)]*\))", files[LUA], re.M))
    functions = {}
    for lib, name, callback, since, permission, until in re.findall(
            r'SNOW_WIDGET_(?:PUBLIC|MANIFEST)_FUNCTION\("([^"]+)",\s*"([^"]+)",\s*([\w:]+),\s*'
            r'(\d+),\s*([^,]+),\s*(\d+)\)', files[API]):
        key = lib + "." + name
        functions[key] = dict(callback=callback, since=int(since), until=int(until),
                              permission=None if permission == "nullptr" else permission.strip('"'),
                              signature=signatures.get(key))
    feature_block = re.search(r"kHostFeatures\s*=.*?\(\{(.*?)\}\);", files[FEATURES], re.S)
    features = {k: True for k in re.findall(r'"([\w.-]+)"', feature_block[1])} if feature_block else {}
    protocol = {name: dict(mutates=flag, arguments=schema) for name, flag, schema in re.findall(
        r'add\("([\w.]+)",\s*(true|false),\s*"([^"]*)"', files[CONTROL])}
    settings = {owner + "." + key: fields.get((owner.split("::")[-1], key))
                for owner, key, _ in reflected(files[IPC])}
    readers = files[MANIFEST] + files.get(FIELDS, "")
    manifest = {name: dict(reader="Find") for name in re.findall(r'root\.Find\("(\w+)"', readers)}
    for kind, name in re.findall(r'Read(\w+)\(root,\s*"(\w+)"', readers):
        manifest[name] = dict(reader=kind)
    for name, item in manifest.items():
        item.update(fields.get(("PackageManifest", name), {}))
        item["constraints"] = sorted(set(re.findall(
            r'if\s*\(([^;\n]*?\bmanifest\.' + re.escape(name) + r'\b[^\n;]*)', files[MANIFEST])))
    # Script fields are read when loading a widget, independently of package validation.
    # Keep the validator's type and rules when both layers see a key.
    script = files.get(SCRIPT_MANIFEST, "")
    script_keys = set(re.findall(r'root\.Find\("(\w+)"', script))
    script_keys.update(re.findall(r'\bread\w+\(root,\s*"(\w+)"', script))
    for name in sorted(script_keys - manifest.keys()):
        manifest[name] = dict(reader="ReadWidgetScriptManifest",
                              **fields.get(("LuaWidgetManifest", name), {}))
    commands = {name: "".join(re.findall(r'"([^"]*)"', args)) for name, args in re.findall(
        r'^\s*\{"([\w-]+)",\s*((?:"[^"]*"\s*)+)\}', files.get(COMMANDS, ""), re.M)}
    packages = {}
    for path, text in files.items():
        if path.startswith("widgets/") and path.endswith("/widget.json"):
            data = json.loads(text)
            packages[path] = {k: sorted(data.get(k, [])) for k in
                              ("requiredFeatures", "optionalFeatures", "permissions", "optionalPermissions")}
    return dict(lua=functions, capability=features, protocol=protocol, setting=settings,
                manifest=manifest, cli=commands, package=packages)


def audit_current(review, files, tables):
    docs = set(re.findall(r'^\s*\{"([^"]+)",', files[DOCS], re.M))
    definitions = set()
    for text in files.values():
        definitions.update(re.findall(r'\bint\s+(?:\w+::)*(\w+)\s*\(\s*lua_State[^;{}]*\)\s*\{', text))
    for name, info in tables["lua"].items():
        if not info["signature"]:
            review.add("lua-declaration", LUA, name, info)
        if info["callback"].split("::")[-1] not in definitions:
            review.add("lua-handler", API, name, info["callback"])
    for group, kind in (("lua", "function"), ("cli", "command"), ("manifest", "manifest")):
        published = {k[len(kind)+1:] for k in docs if k.startswith(kind + " ")}
        for name in sorted(set(tables[group]) ^ published):
            review.add("docs-" + group, DOCS, name, "only docs" if name in published else "only source")
    for name in tables["cli"]:
        if f'L"{name}"' not in files[MAIN]:
            review.add("cli-dispatch", MAIN, name, "No matching wide string in dispatcher")
    methods = {k for text in files.values() for k in re.findall(r'\bmethod\s*==\s*"([\w.]+)"', text)}
    for name in tables["protocol"]:
        if name not in methods:
            review.add("control-dispatch", CONTROL, name, "No literal method comparison")
        if name not in files[PROTOCOL]:
            review.add("control-docs", PROTOCOL, name, "No literal protocol mention")
    documented = {owner + "." + name for owner, body in re.findall(
        r"Fields<([\w:]+)>\s*=\s*std::to_array<Description>\(\{(.*?)\}\);", files[GUIDANCE], re.S)
        for name in re.findall(r'\{"(\w+)",\s*"[^"]+', body)}
    documented = {key[len("snowdesktop::"):] if key.startswith("snowdesktop::") else key
                  for key in documented}
    exposed = {key.rsplit(".", 1)[0] for key in documented}
    public = {key for key in tables["setting"] if key.rsplit(".", 1)[0] in exposed}
    review.evidence["ipcOutsideGuidanceTypes"] = sorted(set(tables["setting"]) - public)
    for key in sorted(documented ^ public):
        review.add("setting-guidance", GUIDANCE, key,
                   "only guidance" if key in documented else "check whether exposed or IPC-only")
    for path, spec in tables["package"].items():
        for name in spec["requiredFeatures"] + spec["optionalFeatures"]:
            if name not in tables["capability"]:
                review.add("unknown-capability", path, name, "not in host feature list")


def compare_release(review, old, current):
    for group, table in current.items():
        if not old[group] or not table:
            review.limits.append(f"Release comparison unavailable for {group}: missing or unsupported schema")
            review.evidence.setdefault("uncompared", []).append(group)
            continue
        for key in sorted(set(old[group]) | set(table)):
            if key not in table:
                action = "removed-or-renamed"
            elif key not in old[group]:
                action = "added"
            elif table[key] != old[group][key]:
                action = "changed"
            else:
                continue
            review.add(f"release-{group}-{action}", key if group == "package" else OWNERS[group],
                       key, dict(before=old[group].get(key), after=table.get(key)))


def widget_checks(review, tables):
    tool = Path(".build/Release/snowwidget.exe").resolve()
    exported = json.loads(run([tool, "api-contract"]))
    entries = {row["qualifiedName"]: row for lib in exported["libraries"] for row in lib["functions"]}
    if not entries or not exported["ok"]:
        raise ValueError("Incomplete snowwidget contract")
    review.evidence["widgetExport"] = dict(apiVersion=exported["apiVersion"], functions=len(entries),
                                           migrations=exported["migrations"])
    features = set(re.findall(r"^feature/(\S+)", run([tool, "docs", "--list", "feature"]), re.M))
    if not features:
        raise ValueError("No feature directory from snowwidget")
    for name in sorted(features ^ set(tables["capability"])):
        review.add("feature-export", FEATURES, name, "only executable" if name in features else "only source")
    for name in sorted(set(entries) | set(tables["lua"])):
        item, api = entries.get(name), tables["lua"].get(name)
        if not item or not api or (item["requiredPermission"], item["sinceApi"], item["untilApi"] or 0) != (
                api["permission"], api["since"], api["until"]):
            review.add("widget-export", API, name, dict(export=item, source=api))
    for label, cmd in (("docs", [tool, "docs", "--check"]),
                       ("packages", ["pwsh", "-NoProfile", "-File", "scripts/widget-api-check.ps1"])):
        result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                encoding="utf-8", errors="replace")
        review.evidence[label] = dict(exitCode=result.returncode, output=result.stdout.strip())
        if result.returncode or not result.stdout.strip():
            review.uncovered.append(f"{label} check unsuccessful. See evidence.{label}.")


def check(review):
    args = review.args
    files = sources("src", "tools/snowwidget")
    for path in [LUA, PROTOCOL, *sorted(worktree("widgets/*/widget.json"))]:
        files[path] = Path(path).read_text(encoding="utf-8-sig")
    has_script = bool(files.get(SCRIPT_MANIFEST, "").strip())
    if not has_script:
        review.uncovered.append(f"Missing runtime manifest reader: {SCRIPT_MANIFEST}")
    tables = extract(files)
    review.scope.update(release=args.release, widgetChecks=args.widget_checks, manifestReaders=2)
    review.evidence["scriptOnlyManifestFields"] = sorted(
        name for name, value in tables["manifest"].items() if value["reader"] == "ReadWidgetScriptManifest")
    review.evidence["contracts"] = tables
    review.evidence["sizes"] = {k: len(v) for k, v in tables.items()}
    if not all(tables.values()):
        review.uncovered.append("Empty source contract table; check extraction patterns")
    audit_current(review, files, tables)
    if args.release:
        commit, baseline = release_files(args.release)
        review.scope["releaseCommit"] = commit
        if COMMANDS not in baseline:
            names = set(re.findall(r'(?:argv\[1\]\)|command)\s*==\s*L"([\w-]+)"', baseline[MAIN]))
            for name in sorted({n for n in names if not n.startswith("--")} - tables["cli"].keys()):
                if f'L"{name}"' in files[MAIN]:
                    continue
                review.add("legacy-cli-dispatch", MAIN, name, "Check legacy alias against published commands")
        previous = extract(baseline)
        had_script = bool(baseline.get(SCRIPT_MANIFEST, "").strip())
        if not had_script:
            review.uncovered.append(f"{args.release}: runtime manifest reader unavailable for comparison")
        if not has_script or not had_script:
            previous["manifest"] = {}
        compare_release(review, previous, tables)
    if args.widget_checks:
        widget_checks(review, tables)
    review.limits.extend([
        "Text extraction only. Check missing fields, aliases, macros, dynamic dispatch, nested validation and requiredness manually.",
        "IPC contains private fields. Initializers do not include migration or runtime defaults. A rename appears as removal plus addition.",
        "Executable checks use the existing Release, which may differ from the working tree. No runtime semantics verified."
    ])
