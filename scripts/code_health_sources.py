"""Compare the working tree with existing SnowDesktop Visual Studio solutions. Run at repo root."""

import argparse
import json
import os
import re
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path

from code_health_inventory import GENERATED, ROOTS, SUFFIXES, git, include_edges, native


IMPLEMENTATIONS = {".c", ".cc", ".cpp", ".cxx"}
PREFIXES = tuple(root + "/" for root in ROOTS)
INCLUDE_DIRS = ("src/core", "src/app", "src/winui", "tools/snowwidget", "steam_bridge/src", "tests")


def worktree(*paths):
    return set(git("ls-files", "-z", "--cached", "--others", "--exclude-standard",
                   "--", *paths).rstrip("\0").split("\0")) - {""}


def latest_build():
    builds = [Path(".build"), *Path(".build/candidate-slots").glob("*/output")]
    markers = [b / "CMakeFiles/generate.stamp" for b in builds if (b / "CMakeCache.txt").is_file()]
    markers = [p for p in markers if p.is_file()]
    if not markers:
        raise ValueError("No generated Visual Studio build found. Specify an existing --build-dir.")
    return max(markers, key=lambda p: p.stat().st_mtime_ns).parents[1]


def cache(build):
    text = (build / "CMakeCache.txt").read_text(encoding="utf-8-sig")
    return dict(re.findall(r"^(\w+):\w+=(.*)$", text, re.MULTILINE))


def solution_projects(build, name):
    # Reused slots can contain obsolete .vcxproj files. Only follow solution membership.
    solution = build / (name + ".slnx")
    if solution.is_file():
        paths = [node.get("Path", "") for node in ET.parse(solution).iterfind(".//{*}Project")]
    else:
        solution = build / (name + ".sln")
        paths = re.findall(r'^Project\(.*?\) = ".*?", "([^"]+)"',
                           solution.read_text(encoding="utf-8-sig"), re.MULTILINE)
    projects = [build / p for p in paths if p.lower().endswith(".vcxproj")]
    if not projects:
        raise ValueError(f"No C++ projects listed in {solution}")
    return projects


def project_sources(build, source):
    compiled, listed = set(), set()
    projects_by_solution = {}
    for folder in (build, build / "dock_minimize32", build / "wallpaper_hook32"):
        settings = cache(folder)
        name = settings["CMAKE_PROJECT_NAME"]
        home = Path(settings["CMAKE_HOME_DIRECTORY"])
        if home != source and source not in home.parents:
            raise ValueError(f"Different source root in {folder}: {home}")
        stamp = (folder / "CMakeFiles/generate.stamp").stat().st_mtime_ns
        if (home / "CMakeLists.txt").stat().st_mtime_ns > stamp:
            raise ValueError(f"Solution predates {home / 'CMakeLists.txt'}")
        projects = solution_projects(folder, name)
        configs = set()
        for proj in projects:
            for item in ET.parse(proj).iter():
                kind = item.tag.split("}")[-1]
                path = item.get("Include")
                if kind == "ProjectConfiguration" and path:
                    configs.add(path)
                if not path or kind not in ("ClCompile", "ClInclude"):
                    continue
                if "$(" in path or "*" in path or "?" in path:
                    raise ValueError(f"Unresolved item in {proj.name}: {path}")
                absolute = Path(os.path.normpath(proj.parent / path))
                try:
                    relative = absolute.relative_to(source).as_posix()
                except ValueError:
                    continue  # SDK, packages and generated output outside the checkout
                if not native(relative):
                    continue
                listed.add(relative)
                if kind == "ClCompile":
                    compiled.add(relative)
        projects_by_solution[name] = dict(configurations=sorted(configs),
                                          projects=sorted(p.relative_to(build).as_posix() for p in projects))
    if "src/main.cpp" not in compiled:
        raise ValueError("Missing SnowDesktop entry in ClCompile items. Check the selected build.")
    return compiled, listed, projects_by_solution


def audit(build):
    build = build.resolve()
    settings = cache(build)
    source = Path(settings["CMAKE_HOME_DIRECTORY"])
    if settings["CMAKE_PROJECT_NAME"] != "SnowDesktop" or not (source / "CMakeLists.txt").is_file():
        raise ValueError(f"Expected a SnowDesktop build with its source tree: {build}")
    # A candidate slot refers to a different checkout. Verify its build lists first.
    stamp = (build / "CMakeFiles/generate.stamp").stat().st_mtime_ns
    lists = worktree("CMakeLists.txt", "cmake/*.cmake", "src/**/CMakeLists.txt",
                     "steam_bridge/CMakeLists.txt")
    for path in sorted(lists):
        current, candidate = Path(path), source / path
        if not current.is_file() or not candidate.is_file() or current.read_bytes() != candidate.read_bytes():
            raise ValueError(f"Build input differs from selected solution: {candidate}")
        if candidate.stat().st_mtime_ns > stamp:
            raise ValueError(f"Solution predates {candidate}")
    compiled, listed, projects = project_sources(build, source)
    files = {p for p in worktree(*ROOTS, "tests") if native(p) and Path(p).is_file()}
    owned = {p for p in files if p.startswith(PREFIXES)}
    units = {p for p in owned if Path(p).suffix in IMPLEMENTATIONS}
    includes, users = include_edges(None, files, extra_roots=("tests",), include_dirs=INCLUDE_DIRS)
    reachable = files & compiled
    pending = list(reachable)
    while pending:
        new = includes[pending.pop()] - reachable
        reachable.update(new)
        pending.extend(new)
    missing = sorted(p for p in listed if p.startswith(PREFIXES) and not Path(p).is_file())
    headers = owned - units - reachable
    scope = dict(version=1, roots=list(ROOTS), suffixes=sorted(SUFFIXES), excluded=GENERATED,
                 includeDirs=list(INCLUDE_DIRS), projects=projects, generator=settings.get("CMAKE_GENERATOR"),
                 platform=settings.get("CMAKE_GENERATOR_PLATFORM"))
    return dict(build=str(build), solutions={k: len(v["projects"]) for k, v in projects.items()},
                buildTesting=settings.get("BUILD_TESTING"), scope=scope,
                implementations=len(units), compiledItems=len(units & compiled),
                unlisted=sorted(units - reachable),
                includedOnly=sorted((units & reachable) - compiled),
                headersWithoutPath={p: sorted(users[p]) for p in sorted(headers)},
                missingFiles=missing)


def compare(baseline, current):
    previous = json.loads(baseline.read_text(encoding="utf-8-sig"))
    if not isinstance(previous, dict) or not previous.get("build") or not all(k in previous for k in current):
        raise ValueError("Invalid or incomplete baseline. Use a full --json source inventory.")
    for key in ("scope", "buildTesting", "solutions"):
        if previous[key] != current[key]:
            raise ValueError(f"Incomparable source inventory: {key} differs. Review the two full reports.")
    headers = previous["headersWithoutPath"]
    if not isinstance(headers, dict):
        raise ValueError("Invalid baseline header map")
    for group in (previous["unlisted"], previous["includedOnly"], previous["missingFiles"],
                  list(headers), *headers.values()):
        if (not isinstance(group, list) or not all(isinstance(p, str) and p and native(p) for p in group)
                or len(set(group)) != len(group)):
            raise ValueError("Invalid baseline paths")
    total, listed = previous["implementations"], previous["compiledItems"]
    if (type(total) is not int or type(listed) is not int or listed < 1
            or total != listed + len(previous["unlisted"]) + len(previous["includedOnly"])):
        raise ValueError("Inconsistent baseline counts")
    units = previous["unlisted"] + previous["includedOnly"]
    if (len(units) != len(set(units)) or any(not p.startswith(PREFIXES) or ".." in p.split("/")
                                            for p in [*headers, *units, *previous["missingFiles"]])
            or any(Path(p).suffix not in IMPLEMENTATIONS for p in units)
            or any(Path(p).suffix in IMPLEMENTATIONS for p in headers)):
        raise ValueError("Inconsistent baseline file categories")
    changes = {}
    for key in ("unlisted", "headersWithoutPath"):
        old, new = set(previous[key]), set(current[key])
        changes[key] = dict(added=sorted(new - old), noLongerListed=sorted(old - new),
                            remaining=sorted(new & old))
    return changes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, help="existing CMake Visual Studio build directory")
    parser.add_argument("--baseline", type=Path, help="compare with a previous full --json inventory")
    parser.add_argument("--json", action="store_true", help="emit paths and direct header users as JSON")
    args = parser.parse_args()
    try:
        if not Path("scripts/code_health_inventory.py").is_file():
            raise ValueError("Run from the SnowDesktop repository root.")
        result = audit(args.build_dir or latest_build())
        if args.baseline:
            result["changes"] = compare(args.baseline, result)
    except (KeyError, OSError, ValueError, ET.ParseError, subprocess.CalledProcessError) as error:
        parser.error(str(error))
    if args.json:
        print(json.dumps(result, ensure_ascii=False, indent=2))
    else:
        print(result["build"])
        print("Solutions (project counts):", result["solutions"])
        print("BUILD_TESTING:", result["buildTesting"])
        print(f'{result["compiledItems"]}/{result["implementations"]} implementations listed as ClCompile')
        print("Review candidates only. Check conditional, generated and external consumers before removal.")
        if args.baseline:
            print("Changes against", args.baseline, "(no longer listed does not imply deleted)")
            for category in ("added", "noLongerListed", "remaining"):
                for key, groups in result["changes"].items():
                    paths = groups[category]
                    print(f"  {category} {key} ({len(paths)})")
                    for path in paths:
                        print("    " + path)
            print("Full inventory")
        for key, label in (("unlisted", "Unlisted implementations"),
                           ("includedOnly", "Included by source, not standalone"),
                           ("headersWithoutPath", "Headers without a quoted include path from ClCompile"),
                           ("missingFiles", "Project entries missing from the worktree")):
            print(f"{label} ({len(result[key])})")
            for path in result[key]:
                suffix = ""
                if key == "headersWithoutPath":
                    count = len(result[key][path])
                    suffix = f" ({count} direct users)"
                print("  " + path + suffix)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
