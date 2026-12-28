"""Shared, read-only projection of the reviewed feedback archive and local revisions."""
import json
import re

ID = re.compile(r"CF-[0-9]{3,9}")
STATES = {"open": "待处理", "closed": "已关闭"}
PRIORITIES = ("P0", "P1", "P2")
AREAS = ("环境与权限", "编译与复用", "任务与等待", "文件与提交", "验收与诊断", "打包与激活", "看板与适配器", "其他")
FIELDS = ("title", "area", "priority", "status", "summary", "next")
PRIVATE = re.compile(r"(?i)SnowDesktop_Discussions|(?:password|passwd|token|secret|api[_-]?key|authorization|nonce)[\"']?\s*[:=]")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def normalize(item):
    # Keep original receipts intact. Follow-up belongs to the next relevant agent.
    if item["status"] in ("verify", "resolved"):
        return dict(item, status="closed", check=item["next"], next="")
    return item


def validate(item):
    require(ID.fullmatch(item["id"]) and item["status"] in STATES and item["area"] in AREAS
            and item["priority"] in PRIORITIES, "Invalid feedback fields")
    for key in FIELDS:
        value = item[key]
        require(isinstance(value, str) and (key == "next" or value.strip()), "Missing " + key)
    require(bool(item["next"].strip()) == (item["status"] == "open"),
            "Open issues need a next step; closed issues need an empty next step")


def revision(ledger):
    require(ledger["schemaVersion"] == 1 and isinstance(ledger["events"], list), "Incompatible feedback ledger")
    events = ledger["events"]
    return events[-1]["utc"] if events else "archive"


def project(archive, ledger):
    token = revision(ledger)
    require(archive["schemaVersion"] == 1, "Incompatible feedback archive")
    rows = {}
    for entry in archive["records"]:
        entry = normalize(entry)
        validate(entry)
        key = entry["id"]
        require(key not in rows, "Duplicate feedback ID")
        rows[key] = dict(entry, rev=1, events=[], repeats=0, baseline={k: entry[k] for k in FIELDS})
    for event in ledger["events"]:
        event = normalize(event)
        key = event["id"]
        initial = event["action"] == "add"
        require(initial == (key not in rows), "Invalid feedback history")
        row = rows.setdefault(key, dict(id=key, rev=0, events=[], history=[], repeats=0))
        require(event["rev"] == row["rev"] + 1, "Invalid feedback revision")
        row.update({k: event[k] for k in FIELDS})
        row["check"] = event.get("check", "")
        validate(row)
        row["events"].append(event)
        row.update(rev=event["rev"], updated=event["utc"], lastEvidenceDate=event["utc"][:10])
        row["repeats"] += int(event["action"] == "repeat")
    records = sorted(rows.values(), key=lambda r: (r.get("lastEvidenceDate", ""), r["id"]), reverse=True)
    records.sort(key=lambda r: (list(STATES).index(r["status"]), r["priority"]))
    return dict(revision=token, records=records, shared=archive["shared"], source=archive["source"],
                counts={s: sum(r["status"] == s for r in records) for s in STATES}, states=STATES, areas=AREAS)


def detail(view, key):
    item = next((r for r in view["records"] if r["id"] == key), None)
    require(item, "Unknown feedback ID")
    return dict(item, shared=[e for e in view["shared"] if key in e["issues"]])


def listing(view, status=None, priority=None, area=None, query=None):
    items = []
    shared = {key for e in view["shared"] if query and query.casefold() in e["text"].casefold()
              for key in e["issues"]}
    for row in view["records"]:
        if ((status and status != row["status"]) or (priority and priority != row["priority"])
                or (area and area != row["area"])):
            continue
        if query and row["id"] not in shared and query.casefold() not in json.dumps(row, ensure_ascii=False).casefold():
            continue
        items.append({k: row.get(k, "") for k in ("id", "rev", "priority", "status", "area", "title", "next", "check", "repeats")})
    return dict(counts=view["counts"], matched=len(items), records=items)
