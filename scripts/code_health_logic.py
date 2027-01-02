"""Run a bounded set of diagnostics on explicitly selected native C++ translation units."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import xml.etree.ElementTree as ET

from code_health import run
from code_health_sources import audit, cache


CHECKS = ("-*,clang-diagnostic-*,clang-analyzer-core.*,clang-analyzer-cplusplus.*,"
          "clang-analyzer-deadcode.DeadStores,clang-analyzer-unix.Malloc,"
          "bugprone-branch-clone,bugprone-redundant-branch-condition,bugprone-use-after-move,"
          "misc-redundant-expression,misc-include-cleaner")


def executable(request):
    if request or shutil.which("clang-tidy"):
        return request or shutil.which("clang-tidy")
    locator = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    matches = run([locator, "-latest", "-products", "*", "-find",
                   r"VC\Tools\Llvm\x64\bin\clang-tidy.exe"]).splitlines()
    if not matches:
        raise ValueError("Provide --clang-tidy for the installed LLVM toolchain")
    return matches[0]


def parameters(build, root, projects, unit, selected):
    candidates = {}
    for name in projects:
        proj = build / name
        if selected and proj.stem != selected:
            continue
        tree = ET.parse(proj)
        for node in tree.iterfind(".//{*}ClCompile[@Include]"):
            if Path(os.path.normpath(proj.parent / node.get("Include"))) != root / unit:
                continue
            if any(child.tag.endswith(("PreprocessorDefinitions", "AdditionalIncludeDirectories",
                                      "ExcludedFromBuild", "AdditionalOptions")) for child in node):
                raise ValueError(f"{unit}: per-file options require manual review in {name}")
            for group in tree.iterfind(".//{*}ItemDefinitionGroup"):
                if "Release|x64" in group.get("Condition", ""):
                    candidates[name] = group.find("{*}ClCompile")
    if len(candidates) != 1:
        raise ValueError(f"Select one Release x64 --project for {unit}: {sorted(candidates)}")
    name, options = next(iter(candidates.items()))
    def option(key):
        return options.findtext("{*}" + key, default="")
    def items(key):
        return [v for v in option(key).split(";") if v and not v.startswith("%(")]
    if option("LanguageStandard") != "stdcpp20":
        raise ValueError(f"Review the language standard in {name}")
    args = ["--driver-mode=cl", "/std:c++20", "/W4", "/EHsc", "/utf-8", "/permissive-",
            "/MD" if option("RuntimeLibrary").endswith("DLL") else "/MT",
            "/clang:-Wunreachable-code-aggressive", "/clang:-Wtautological-compare",
            "/clang:-Wunused-function", "/clang:-Wunused-private-field"]
    args.extend("/D" + v for v in items("PreprocessorDefinitions"))
    for directory in items("AdditionalIncludeDirectories"):
        path = Path(directory)
        if not path.is_absolute():
            raise ValueError(f"Unresolved include path in {name}: {path}")
        try:
            relative = path.relative_to(root)
            if not relative.parts or relative.parts[0] != ".build":
                path = Path.cwd() / relative
        except ValueError:
            pass
        args.append("/I" + str(path))
    forced = items("ForcedIncludeFiles")
    if option("PrecompiledHeader") == "Use":
        forced.append(option("PrecompiledHeaderFile"))
    for header in dict.fromkeys(forced):
        if not Path(header).is_file():
            raise ValueError(f"Missing forced header: {header}")
        args.append("/FI" + header)
    return name, args


def check(review):
    args = review.args
    inventory = audit(args.build_dir)
    projects = inventory["scope"]["projects"]["SnowDesktop"]["projects"]
    root = Path(cache(args.build_dir)["CMAKE_HOME_DIRECTORY"])
    tidy = executable(args.clang_tidy)
    version = run([tidy, "--version"]).strip()
    review.scope.update(tool=version, checks=CHECKS, units={}, configuration="Release|x64")
    review.limits.append("Clang front end with generated project options, not MSVC code generation. "
                         "Include cleaner only diagnoses the primary file. Review macros, PCH and generated headers.")
    for value in sorted(set(args.unit)):
        unit = Path(value).resolve().relative_to(Path.cwd())
        if not unit.is_file() or unit.suffix != ".cpp":
            raise ValueError(f"Expected a local .cpp file: {unit}")
        project, flags = parameters(args.build_dir, root, projects, unit, args.project)
        path = unit.as_posix()
        review.scope["units"][path] = dict(project=project, flags=flags)
        result = subprocess.run([tidy, "--checks=" + CHECKS, "--use-color=false", path, "--", *flags],
                                encoding="utf-8", errors="replace", stderr=subprocess.STDOUT,
                                stdout=subprocess.PIPE)
        if result.returncode or "error:" in result.stdout:
            raise ValueError(f"{unit} could not be analyzed: {result.stdout[:700]}")
        lines = unit.read_text(encoding="utf-8-sig").splitlines()
        diagnostics = re.findall(r"^(.+?):(\d+):\d+: warning: (.+?) \[([^\]]+)\]\s*$", result.stdout, re.M)
        review.evidence[path] = dict(diagnostics=len(diagnostics), summary=result.stdout.splitlines()[:1])
        if result.stdout.count("warning: ") > len(diagnostics):
            review.uncovered.append(f"Unparsed diagnostics in {path}")
        for source, row, message, rule in diagnostics:
            if Path(source).resolve() != unit.resolve():
                review.uncovered.append(f"Diagnostic outside main file: {source}:{row}")
                continue
            number = int(row)
            context = lines[number - 1].strip()
            review.add(rule, path, message, context, number, identity=context + " " + message)
