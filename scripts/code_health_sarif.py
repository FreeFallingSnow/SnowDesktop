"""Compare two local SARIF 2.1 reports without running an analyzer or changing files."""

import argparse
import json
import re
from collections import Counter, defaultdict
from pathlib import Path
from urllib.parse import unquote, urlsplit


def local_path(uri):
    if not isinstance(uri, str) or not uri:
        raise ValueError("Expected a local SARIF artifact URI")
    if uri.lower().startswith("file:"):
        parts = urlsplit(uri)
        if parts.netloc not in ("", "localhost"):
            raise ValueError("Only local artifact paths are supported")
        uri = re.sub(r"^/([A-Za-z]:/)", r"\1", parts.path)
    elif "://" in uri:
        raise ValueError("Only local artifact paths are supported")
    return Path(unquote(uri))


def location(run, physical, root):
    item = physical["artifactLocation"]
    if "uri" not in item:
        item = run["artifacts"][item["index"]]["location"]
    path = local_path(item["uri"])
    if not path.is_absolute() and "uriBaseId" in item:
        base = run["originalUriBaseIds"][item["uriBaseId"]]
        if "uriBaseId" in base:
            raise ValueError("Nested URI bases require normalized SARIF paths")
        path = local_path(base["uri"]) / path
    # Normalize paths from the report without opening the referenced source files.
    if ".." in path.parts:
        raise ValueError(f"Normalize relative SARIF paths before comparison: {path}")
    return (root / path).relative_to(root).as_posix()


def identity(result, physical):
    for field in ("fingerprints", "partialFingerprints"):
        values = result.get(field)
        if values:
            if not isinstance(values, dict) or not all(isinstance(v, str) and v for v in values.values()):
                raise ValueError("Invalid SARIF fingerprint")
            return field, tuple(sorted(values.items()))
    for field in ("region", "contextRegion"):
        text = physical.get(field, {}).get("snippet", {}).get("text", "")
        if text.strip():
            return "snippet", text.strip().replace("\r\n", "\n")
    raise ValueError("Missing fingerprint and source snippet. Cannot compare using line numbers alone.")


def load_report(path, root):
    report = json.loads(path.read_text(encoding="utf-8-sig"))
    if report["version"] != "2.1.0" or not report["runs"]:
        raise ValueError(f"Expected nonempty SARIF 2.1.0 runs in {path}")
    runs = Counter()
    groups = defaultdict(list)
    for run in report["runs"]:
        driver = run["tool"]["driver"]
        tool = (driver["name"], driver.get("semanticVersion") or driver.get("version"))
        targets = [location(run, {"artifactLocation": item["location"]}, root)
                   for item in run.get("artifacts", []) if "analysisTarget" in item.get("roles", [])]
        runs[tool, tuple(sorted(targets))] += 1
        for invocation in run.get("invocations", []):
            if invocation.get("executionSuccessful") is not True or any(
                    note.get("level") == "error" for kind in ("toolExecutionNotifications",
                                                               "toolConfigurationNotifications")
                    for note in invocation.get(kind, [])):
                raise ValueError(f"Failed or incomplete analysis in {path}")
        if not isinstance(run.get("results"), list):
            raise ValueError(f"Missing SARIF results array in {path}")
        for result in run["results"]:
            rule = result.get("ruleId") or driver["rules"][result["ruleIndex"]]["id"]
            physical = result["locations"][0]["physicalLocation"]
            relative = location(run, physical, root)
            key = (tool, rule, relative, identity(result, physical))
            message = result.get("message", {})
            groups[key].append(dict(rule=rule, path=relative,
                                    line=physical.get("region", {}).get("startLine"),
                                    message=message.get("text") or message.get("id")))
    return runs, groups


def compare(args):
    runs, old = load_report(args.baseline, args.baseline_root.absolute())
    current_runs, new = load_report(args.current, args.current_root.absolute())
    if runs != current_runs:
        raise ValueError("Analyzer names, versions, runs or declared analysis targets differ")
    absent = "noLongerReported" if args.same_scope else "unconfirmed"
    result = {"added": [], "remaining": [], absent: []}
    for key in dict.fromkeys([*new, *old]):
        matched = min(len(new[key]), len(old[key]))
        result["added"].extend(new[key][matched:])
        result["remaining"].extend(new[key][:matched])
        result[absent].extend(old[key][matched:])
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("current", type=Path)
    parser.add_argument("--baseline-root", type=Path, default=Path.cwd(), help="original checkout root")
    parser.add_argument("--current-root", type=Path, default=Path.cwd(), help="current checkout root")
    parser.add_argument("--same-scope", action="store_true",
                        help="both runs were verified successful with identical inputs in scope and rules")
    args = parser.parse_args()
    try:
        result = compare(args)
    except (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError) as error:
        parser.error(f"Cannot compare SARIF reports: {error}")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
