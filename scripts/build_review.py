"""Static review issue tracking. Raw diagnostics stay in the task's local evidence folder."""
import argparse
import contextlib
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import sys

from build_ledger_backup import PRIVATE, backup, ledger_path, safe, read, writing, LIMIT
from build_review_view import project, STATES, SECTIONS, listing, detail, PRIORITIES
from build_wait_tasks import TASK, atomic, utc

FOLDER = Path(__file__).resolve().parents[1] / ".build/collaboration/review"
PATH = FOLDER / "ledger.json"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, ensure_ascii=False).encode()).hexdigest()


def clean(text, size):
    require(isinstance(text, str) and 0 < len(text.strip()) <= size and "\n" not in text
            and "\r" not in text and not PRIVATE.search(text), "Invalid or private review field")
    return text.strip()


def findings(files, rules):
    groups = defaultdict(list)
    for path in files:
        data = json.loads(path.read_text(encoding="utf-8-sig"))
        section = data["scope"]["section"]
        require(section in SECTIONS and isinstance(data["findings"], list)
                and not data["uncovered"], "Use a complete Review report with no failed checks")
        require(Counter(row["rule"] for row in data["findings"]) == data["counts"],
                "Incomplete findings array")
        for row in data["findings"]:
            rule = clean(row["rule"], 120)
            if rules and rule not in rules:
                continue
            name = clean(row["path"].replace("\\", "/"), 360)
            require(not PurePosixPath(name).is_absolute() and ".." not in name.split("/")
                    and ":" not in name, "Review location must be repository relative")
            identity = row.get("identity") or row["subject"]
            key = digest([section, rule, name, identity])
            groups[key].append((section, rule, name, row))
    return groups


def ingest(view, args):
    existing = {r["key"]: r for r in view["records"]}
    events, counts = [], Counter()
    number = max((int(r["id"][3:]) for r in existing.values()), default=0)
    for key, group in findings(args.reports, args.rule).items():
        section, rule, path, item = group[0]
        previous = existing.get(key)
        # Keep stable identities across line moves. Raw data, message bodies and local paths stay local.
        facts = [evidence(row["evidence"]) for *_, row in group]
        original = digest(sorted(digest(fact) for fact in facts))
        # Architecture explanations are translated independently of the actual edges and writes.
        for fact in facts:
            if section == "structure" and isinstance(fact, dict) and "identity" in fact:
                fact.pop("message", None)
        signature = digest(sorted(digest(fact) for fact in facts))
        if previous and previous["digest"] in (signature, original):
            counts[previous["status"]] += 1
            continue
        line = item.get("line")
        require(line is None or type(line) is int and line >= 0, "Invalid source line")
        where = path + (f":{line}" if line else "")
        proof = f"{rule} · {where} · {len(group)} 处"
        facts = item["evidence"]
        if rule == "complex-function":
            proof += f" · CCN {int(facts['ccn'])}"
        elif rule == "clone":
            proof += f" · 对照第 {int(facts['otherStart'])} 行 · {int(facts['tokens'])} tokens"
        elif rule == "headersWithoutPath":
            proof += f" · {len(facts)} 个直接引用者"
        elif rule.startswith("release-") and isinstance(facts, dict):
            old, new = facts.get("before"), facts.get("after")
            if isinstance(old, dict) and isinstance(new, dict):
                changed = sorted(k for k in old.keys() | new.keys() if old.get(k) != new.get(k))
                if changed:
                    proof += " · " + clean(", ".join(changed), 240)
        if previous:
            event = dict(id=previous["id"], action="evidence", rev=previous["rev"] + 1,
                         status="recheck", summary="证据发生变化，请复核原结论。")
        else:
            number += 1
            event = dict(id=f"SR-{number:03}", action="add", rev=1, status="open", key=key,
                         section=section, rule=rule, path=path,
                         summary=proof)
        title = " ".join(str(item["subject"]).split())[:160]
        event["title"] = rule + " · " + (path if PRIVATE.search(title) else title)
        events.append(dict(event, proof=proof, digest=signature, line=line, task=args.task,
                           source="code", utc=utc()))
    return events, dict(unchanged=dict(counts), created=sum(e["action"] == "add" for e in events),
                        updated=sum(e["action"] == "evidence" for e in events))


def evidence(value):
    if isinstance(value, dict):
        return {k: evidence(v) for k, v in value.items()
                if k not in ("line", "end", "otherStart", "otherEnd", "startLine", "endLine")}
    if isinstance(value, list):
        return [evidence(v) for v in value]
    return value


def decisions(view, args):
    entries = read(args.file) if args.action == "decide-file" else [
        {key: getattr(args, key) for key in ("id", "rev", "status", "priority", "reason", "proof")}]
    require(isinstance(entries, list) and entries, "Supply a non-empty list of decisions")
    seen, events = set(), []
    for item in entries:
        require(isinstance(item, dict) and item.keys() <= {"id", "rev", "status", "priority", "reason", "proof"},
                "Unexpected decision fields")
        row = detail(view, item["id"])
        require(row["id"] not in seen, "Duplicate decision for " + row["id"])
        seen.add(row["id"])
        require(type(item["rev"]) is int and row["rev"] == item["rev"], "Inspect the latest revision of " + row["id"])
        level = item.get("priority") if item.get("priority") is not None else row["priority"]
        require(item["status"] in STATES and level in PRIORITIES, "Invalid status or priority")
        events.append(dict(id=row["id"], rev=row["rev"] + 1, action="decide", task=args.task, utc=utc(),
                           source="code", status=item["status"], summary=clean(item["reason"], 600),
                           priority=level, proof=clean(item["proof"], 600)))
    return events


def execute(args):
    source = ledger_path(safe(PATH))
    ledger = read(source) if source.exists() else dict(schemaVersion=1, events=[])
    view = project(ledger)
    if args.action == "list":
        require(args.offset >= 0 and args.limit > 0, "Expected non-negative offset and positive limit")
        return listing(view, args)
    if args.action == "show":
        return detail(view, args.id)
    if args.action == "backup":
        require(ledger["events"], "No static reviews to back up")
        return backup(PATH, ledger, required=True)
    if args.action == "restore":
        require(source != PATH and not PATH.exists() and source.is_file(), "Restore requires missing local ledger and clean backup")
        atomic(PATH, ledger, compact=True)
        return dict(restored=len(view["records"]), revision=view["revision"])
    require(TASK.fullmatch(args.task), "Expected a task ID")
    if args.action == "import":
        events, result = ingest(view, args)
        if args.dry_run:
            return dict(result, dryRun=True)
    else:
        events = decisions(view, args)
        result = dict(decisions=len(events)) if args.action == "decide-file" else dict(
            id=args.id, rev=args.rev + 1, status=args.status)
    if not events:
        return dict(result, counts=view["counts"])
    ledger["events"].extend(events)
    updated = project(ledger)
    raw = json.dumps(ledger, ensure_ascii=False, separators=(",", ":"))
    require(len(raw.encode()) <= LIMIT and not PRIVATE.search(raw), "Review ledger over limit or contains private data")
    if getattr(args, "dry_run", False):
        return dict(result, dryRun=True, counts=updated["counts"])
    atomic(PATH, ledger, compact=True)
    return dict(result, counts=updated["counts"], backup=backup(PATH, ledger))


def main(argv):
    p = argparse.ArgumentParser(description=__doc__)
    cmd = p.add_subparsers(dest="action", required=True)
    ls = cmd.add_parser("list")
    ls.add_argument("--query")
    ls.add_argument("--section", choices=SECTIONS)
    ls.add_argument("--priority", choices=PRIORITIES)
    ls.add_argument("--rule")
    ls.add_argument("--status", choices=["pending", "all", *STATES], default="pending")
    ls.add_argument("--limit", type=int, default=25)
    ls.add_argument("--offset", type=int, default=0)
    cmd.add_parser("show").add_argument("id")
    cmd.add_parser("backup")
    cmd.add_parser("restore")
    imp = cmd.add_parser("import")
    imp.add_argument("reports", nargs="+", type=Path)
    imp.add_argument("--rule", action="append")
    imp.add_argument("--dry-run", action="store_true")
    decide = cmd.add_parser("decide")
    decide.add_argument("id")
    decide.add_argument("--rev", required=True, type=int)
    decide.add_argument("--status", choices=list(STATES), required=True)
    decide.add_argument("--reason", required=True)
    decide.add_argument("--proof", required=True)
    decide.add_argument("--priority", choices=PRIORITIES)
    batch = cmd.add_parser("decide-file", help="Apply individually reviewed decisions in one revision-checked transaction")
    batch.add_argument("file", type=Path)
    batch.add_argument("--dry-run", action="store_true")
    for edit in (imp, decide, batch):
        edit.add_argument("--task", required=True)
    args = p.parse_args(argv[1:] if argv[:1] == ["review"] else argv)
    edit = args.action not in ("show", "list") and not getattr(args, "dry_run", False)
    with writing(FOLDER, "review") if edit else contextlib.nullcontext():
        print(json.dumps(execute(args), ensure_ascii=False))


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except (ValueError, KeyError, AttributeError, TypeError, OSError) as error:
        print("Review: " + str(error), file=sys.stderr)
        sys.exit(2)
