"""Review current native dependencies without building. See .agents/rules/source-layout.md.

Run python -B scripts/code_health_architecture.py [--json] from the repository root.
--json produces a structure review for the shared static review records.
Each edge is a literal include with its source location. A module cycle can be
formed by unrelated files. Only a file cycle has a continuous include chain.
"""
import argparse
from bisect import bisect_right
from collections import Counter, defaultdict, deque
import json
from pathlib import Path
import posixpath
import re
import subprocess
import sys

from code_health_inventory import ROOTS, native
from code_health_sources import INCLUDE_DIRS, worktree


# The app owns orchestration. A reference to a contract in its directory or
# a settings bridge is weaker evidence than depending on DesktopApp itself.
APP = "src/app/app.h"
SEARCH_ROOTS = ("src", *INCLUDE_DIRS)
LIMITS = [
    "Current working tree, including untracked native files and inactive targets. "
    "Not a compiler, linker or runtime call graph.",
    "Conditional branches are combined. System headers, macros, generated inputs "
    "and compiler-specific include paths may hide or change edges.",
    "State writes are lexical candidates in direct app.h consumers. "
    "Aliases, indirect mutations and type resolution require review.",
]


def module(path):
    if path == "src/main.cpp":
        return "app"
    if path.startswith("src/"):
        return path.split("/")[1]
    return next(root for root in ROOTS if path.startswith(root + "/"))


def boundary(path, target):
    """Review signals from the source layout. Required bridges are not automatic violations."""
    owner, dependency = module(path), module(target)
    if target == APP:
        return "app-root", "直接依赖 DesktopApp，核对所需的最小接口"
    if dependency == "app":
        return "app-internal", "核对功能模块引用应用协调层的原因和接口归属"
    if dependency == "winui" and owner != "app":
        if owner == "settings":
            return "settings-bridge", "核对这项依赖是否为设置进程或界面桥接所需"
        return "winui", "核对功能模块对具体设置界面的依赖"
    if dependency == "tools/snowwidget":
        return "tool", "检查生产代码是否依赖命令行入口"
    return None


# Preserve newlines and column offsets, including in multiline raw strings.
TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"(?P<tag>[^()\\\s]{0,16})\(.*?\)(?P=tag)"'
    r'|"(?:\\.|[^"\\\n])*"|(?<!\w)\'(?:\\.|[^\'\\\n])*\'', re.S)
DIRECTIVE = re.compile(r'^[ \t]*#[ \t]*include\b', re.M)
HEADER = re.compile(r'[ \t]*(?:"([^"\n]+)"|<([^>\n]+)>)')
ASSIGN = r'(\w+_)\s*(?:[+\-*/%&|^]?=(?!=)|\+\+|--)'
WRITE = re.compile(r'\bapp_?\s*(?:->|\.)\s*' + ASSIGN)
LOCAL_WRITE = re.compile(r'(?<![\w.>])\b' + ASSIGN)


def mask(match):
    return re.sub(r"[^\n]+", lambda m: " " * len(m[0]), match[0])


def resolve(path, name, quoted, files):
    name = name.replace("\\", "/")
    if quoted:
        local = posixpath.normpath(posixpath.join(posixpath.dirname(path), name))
        if local in files:
            return [local]
    # Multiple plausible search roots are evidence gaps, not guessed edges.
    return sorted(files.intersection(posixpath.normpath(posixpath.join(root, name))
                                     for root in SEARCH_ROOTS))


def cycles(graph):
    """Kosaraju with iterative DFS, including singleton self-loops."""
    reverse = defaultdict(set)
    for source, targets in graph.items():
        for target in targets:
            reverse[target].add(source)
    seen, order = set(), []
    for start in sorted(graph):
        if start in seen:
            continue
        stack = [(start, False)]
        while stack:
            node, done = stack.pop()
            if done:
                order.append(node)
            elif node not in seen:
                seen.add(node)
                stack.append((node, True))
                stack.extend((n, False) for n in sorted(graph[node] - seen))
    while order:
        start = order.pop()
        if start not in seen:
            continue
        component = {start}
        seen.remove(start)
        todo = [start]
        while todo:
            new = reverse[todo.pop()] & seen
            todo.extend(new)
            component.update(new)
            seen.difference_update(new)
        if len(component) > 1 or start in graph[start]:
            yield sorted(component)


def witness(graph, nodes):
    """One closed walk through the first member, within the component."""
    start, members = nodes[0], set(nodes)
    parents, todo = {start: None}, deque([start])
    while todo:
        node = todo.popleft()
        for target in sorted(graph[node] & members):
            if target == start:
                chain = [start]
                while node is not None:
                    chain.append(node)
                    node = parents[node]
                return chain[::-1]
            if target not in parents:
                parents[target] = node
                todo.append(target)
    raise ValueError("Missing cycle witness")


def scan():
    """Return the full current graph and review sites. No baseline or file edits."""
    if not Path(APP).is_file():
        raise ValueError("Run from the SnowDesktop repository root.")
    files = {p for p in worktree(*ROOTS) if native(p) and Path(p).is_file()}
    if APP not in files or "src/main.cpp" not in files:
        raise ValueError("Incomplete worktree: missing application entry or DesktopApp header.")
    graph = {p: set() for p in sorted(files)}
    modules = {module(p): set() for p in graph}
    edges, grouped = {}, defaultdict(list)
    external, internal = defaultdict(list), defaultdict(list)
    members = set()
    findings, unresolved = [], []

    for path in graph:
        text = Path(path).read_text(encoding="utf-8-sig")
        code = TOKEN.sub(mask, text)
        newlines = [m.start() for m in re.finditer("\n", code)]
        owner = module(path)
        for inc in DIRECTIVE.finditer(code):
            line = bisect_right(newlines, inc.start()) + 1
            header = HEADER.match(text, inc.end())
            if not header:
                unresolved.append(dict(path=path, line=line, reason="nonliteral"))
                continue
            name = header[1] or header[2]
            matches = resolve(path, name, bool(header[1]), files)
            if len(matches) != 1:
                if header[1] or matches:
                    unresolved.append(dict(path=path, line=line, name=name, matches=matches))
                continue
            target = matches[0]
            if target in graph[path]:
                continue
            graph[path].add(target)
            edge = dict(path=path, line=line, target=target)
            edges[path, target] = edge
            dependency = module(target)
            if owner == dependency:
                continue
            modules[owner].add(dependency)
            grouped[owner, dependency].append(edge)
            policy = boundary(path, target)
            if policy:
                rule, reason = policy
                findings.append(dict(rule=rule, identity=target,
                                     message=f"{owner} -> {target} · {reason}", **edge))

        if path == APP:
            members = set(re.findall(r"\b\w+_\b", code))
        if owner != "app" and APP not in graph[path]:
            continue
        writes, pattern = (internal, LOCAL_WRITE) if owner == "app" else (external, WRITE)
        for match in pattern.finditer(code):
            site = dict(path=path, line=bisect_right(newlines, match.start(1)) + 1)
            if writes is external:
                # Preserve the assignment for review, independently of the physical line.
                end = code.find(";", match.end())
                if end >= 0:
                    site["assignment"] = " ".join(text[match.start(1):end].split())
            writes[match[1]].append(site)

    fields = {}
    for field in sorted(members.intersection(external)):
        fields[field] = dict(external=external[field], appCandidates=internal[field])
        # The review ledger groups sites by (section, rule, path, identity).
        # Keep one record per position so line moves don't change evidence.
        for site in external[field]:
            findings.append(dict(rule="app-state-write", **site, identity=field,
                                 appCandidates=internal[field],
                                 message=f"核对模块外部对 DesktopApp::{field} 的直接写入"))

    for kind, adjacency in (("file", graph), ("module", modules)):
        for component in sorted(cycles(adjacency)):
            chain = witness(adjacency, component)
            sites = [edges[a, b] if kind == "file" else grouped[a, b][0]
                     for a, b in zip(chain, chain[1:])]
            findings.append(dict(rule=kind + "-cycle", path=sites[0]["path"], line=sites[0]["line"],
                                 message=" -> ".join(chain), identity="|".join(component),
                                 members=component, witness=sites))

    pairs = [[a, b] for a, b in sorted(grouped) if a < b and (b, a) in grouped]
    return dict(roots=ROOTS, files=len(files), modules=sorted(modules), includes=len(edges),
                moduleEdges=[{"from": a, "to": b, "sites": grouped[a, b]} for a, b in sorted(grouped)],
                mutual=pairs, stateWrites=fields, unresolved=unresolved, limits=LIMITS,
                counts=dict(sorted(Counter(f["rule"] for f in findings).items())), findings=findings)


def main():
    # Redirected Windows stdout can otherwise use a legacy code page.
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="emit a static review with the full graph")
    args = parser.parse_args()
    try:
        if args.json:
            from code_health import Review
            from code_health_structure import architecture
            review = Review(argparse.Namespace(section="structure", module="", baseline=None))
            review.scope["analysis"] = "architecture"
            architecture(review)
            review.limits.extend(LIMITS)
            print(json.dumps(review.report(), indent=2))
            return
        result = scan()
    except (ImportError, OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))
    print(f'{result["files"]} files, {result["includes"]} includes, {len(result["modules"])} modules, '
          f'{len(result["moduleEdges"])} directions, {len(result["mutual"])} mutual pairs.')
    print(f'{len(result["unresolved"])} unresolved quoted, ambiguous or nonliteral includes.')
    print(*LIMITS, sep="\n")
    for rule, count in result["counts"].items():
        print(f"\n{rule} ({count})")
        for row in result["findings"]:
            if row["rule"] == rule:
                print(f'  {row["path"]}:{row["line"]}  {row["message"]}')
                if "members" in row:
                    print("    Group:", ", ".join(row["members"]))


if __name__ == "__main__":
    main()
