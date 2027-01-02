"""Local, on-demand static review. Run from the repository root."""
import argparse
from collections import Counter, defaultdict
import importlib
import json
from pathlib import Path
import subprocess
import sys
import xml.etree.ElementTree as ET

from code_health_sources import latest_build, worktree


def run(cmd, **kwargs):
    result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            encoding="utf-8", errors="replace", **kwargs)
    if result.returncode:
        reason = result.stderr or result.stdout
        raise ValueError(f"{cmd[0]} exited {result.returncode}: {reason[-800:]}")
    return result.stdout


def sources(*roots):
    return {p: Path(p).read_text(encoding="utf-8-sig", errors="replace")
            for p in sorted(worktree(*roots))
            if p.endswith((".h", ".cpp", ".hpp", ".c", ".cc", ".cxx", ".inc", ".rc"))
            and Path(p).is_file() and not p.endswith("/acrylic_noise_asset.h")}


class Review:
    def __init__(self, args):
        self.args = args
        self.scope = dict(version=1, section=args.section, module=args.module)
        self.evidence = {}
        self.limits = []
        self.uncovered = []
        self.findings = []

    def add(self, rule, path, subject, evidence, line=None, *, identity=None):
        if self.args.module and not path.startswith(self.args.module):
            return
        self.findings.append(dict(rule=rule, path=path, subject=subject, evidence=evidence,
                                  line=line, identity=identity or subject))

    def report(self):
        counts = dict(sorted(Counter(item["rule"] for item in self.findings).items()))
        data = dict(scope=self.scope, counts=counts, limits=self.limits, uncovered=self.uncovered,
                    evidence=self.evidence, findings=self.findings)
        if self.args.baseline:
            old = json.loads(self.args.baseline.read_text(encoding="utf-8-sig"))
            if old["scope"] != self.scope or old["uncovered"] or self.uncovered:
                raise ValueError("Different scope or incomplete evidence. Review full reports separately.")
            if (not isinstance(old["findings"], list) or
                    Counter(row["rule"] for row in old["findings"]) != old["counts"]):
                raise ValueError("Incomplete baseline findings")
            previous = defaultdict(list)
            def key(row):
                return row["rule"], row["path"], row["identity"]
            for row in old["findings"]:
                previous[key(row)].append(row)
            changes = dict(added=[], remaining=[], noLongerReported=[])
            for row in self.findings:
                matches = previous[key(row)]
                if matches:
                    matches.pop()
                    changes["remaining"].append(row)
                else:
                    changes["added"].append(row)
            changes["noLongerReported"] = [row for rows in previous.values() for row in rows]
            data["changes"] = changes
        return data


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("section", choices=["cleanup", "logic", "structure", "contracts"])
    p.add_argument("--module", default="", help="repo-relative prefix for findings, not the reference search")
    p.add_argument("--build-dir", type=Path)
    p.add_argument("--baseline", type=Path, help="prior full report for the same section and scope")
    p.add_argument("--unit", action="append", help="logic: specific C++ implementation path, repeatable")
    p.add_argument("--project", help="logic: select a .vcxproj by stem for shared sources")
    p.add_argument("--clang-tidy", help="logic: executable path")
    p.add_argument("--lizard", default="lizard", help="structure: Lizard executable")
    p.add_argument("--jscpd", default="jscpd", help="structure: jscpd executable")
    p.add_argument("--ccn", type=int, default=20, help="structure: review functions at or above this CCN")
    p.add_argument("--release", help="contracts: compare with a local release tag, e.g. v1.0.21.0")
    p.add_argument("--widget-checks", action="store_true", help="contracts: use existing Release tools")
    args = p.parse_args()
    if not Path("scripts/code_health.py").is_file():
        p.error("Run at repository root")
    if args.section == "logic" and not args.unit:
        p.error("Select one or more --unit paths. No implicit full scan.")
    if args.section != "logic" and (args.unit or args.project or args.clang_tidy):
        p.error("Use --unit, --project and --clang-tidy with logic only")
    if args.section != "contracts" and (args.release or args.widget_checks):
        p.error("Use --release and --widget-checks with contracts only")
    args.module = args.module.replace("\\", "/")
    if args.module and not Path(args.module).exists():
        p.error("Unknown module path")
    if args.module and Path(args.module).is_dir():
        args.module = args.module.rstrip("/") + "/"
    review = Review(args)
    try:
        if args.section != "contracts":
            args.build_dir = (args.build_dir or latest_build()).resolve()
        importlib.import_module("code_health_" + args.section).check(review)
        data = review.report()
    except (OSError, ValueError, KeyError, TypeError, AttributeError, IndexError,
            ET.ParseError, subprocess.CalledProcessError) as error:
        p.error(f"Incomplete review: {error}")
    print(json.dumps(data, indent=2))
    return 2 if review.uncovered else 0


if __name__ == "__main__":
    sys.exit(main())
