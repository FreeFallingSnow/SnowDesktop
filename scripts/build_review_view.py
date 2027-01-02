"""Shared projection for static review tickets, independent of the collaboration feedback archive."""
from collections import Counter
import json
import re

STATES = {"open": "待核实", "recheck": "待复查", "deferred": "暂缓", "accepted": "无需处理", "fixed": "已修复"}
SECTIONS = {"cleanup": "代码与资源", "logic": "静态诊断", "structure": "结构与依赖", "contracts": "公共契约"}


PRIORITIES = {"P0": "立即核查", "P1": "优先处理", "P2": "计划清理", "unrated": "未定级"}


def detail(view, key):
    for row in view["records"]:
        if row["id"] == key:
            return row
    raise ValueError("Unknown static review ID " + key)


def listing(view, args):
    result = []
    query = (args.query or "").strip().casefold()
    exact = re.fullmatch(r"sr-[0-9]{3,9}", query)
    for row in view["records"]:
        if args.status == "pending" and row["status"] not in ("open", "recheck"):
            continue
        if args.status in STATES and row["status"] != args.status:
            continue
        if any(getattr(args, field) and getattr(args, field) != row[field]
               for field in ("section", "rule", "priority")):
            continue
        if exact and row["id"].casefold() != query:
            continue
        if query and not exact and query not in json.dumps(row, ensure_ascii=False).casefold():
            continue
        result.append({k: row[k] for k in ("id", "rev", "priority", "status", "section", "rule",
                                           "title", "path", "line", "summary")})
    return dict(counts=view["counts"], matched=len(result),
                records=result[args.offset:args.offset + args.limit])


def project(ledger):
    if ledger.get("schemaVersion") != 1 or not isinstance(ledger.get("events"), list):
        raise ValueError("Invalid review ledger")
    rows, keys = {}, set()
    for event in ledger["events"]:
        key, action = event["id"], event["action"]
        row = rows.get(key)
        if (not re.fullmatch(r"SR-\d{3,9}", key) or action not in ("add", "evidence", "decide")
                or event.get("priority","unrated") not in PRIORITIES
                or event["status"] not in STATES or (action == "add") != (row is None)
                or event["rev"] != (1 if row is None else row["rev"] + 1)):
            raise ValueError("Invalid static review revision: " + key)
        if row is None:
            if event["key"] in keys or event["section"] not in SECTIONS:
                raise ValueError("Duplicate or invalid review identity")
            keys.add(event["key"])
            row = rows[key] = dict(id=key, key=event["key"], section=event["section"],
                                   rule=event["rule"], path=event["path"], title=event["title"],
                                   area=SECTIONS[event["section"]], priority="unrated", events=[])
        if action != "decide":
            row.update(digest=event["digest"], line=event.get("line"), proof=event["proof"])
            if "title" in event:
                row["title"] = event["title"]
        else:
            row["decision"] = event["summary"]
        row.update(status=event["status"], rev=event["rev"], summary=event["summary"],
                   priority=event.get("priority", row["priority"]), updated=event["utc"])
        row["events"].append(event)
    data = sorted(rows.values(), key=lambda r: int(r["id"][3:]))
    counts = Counter(r["status"] for r in data)
    return dict(records=data, states=STATES, sections=SECTIONS, priorities=PRIORITIES,
                counts={k: counts[k] for k in STATES}, revision=len(ledger["events"]))
