"""Pure projections shared by the notes CLI and read-only dashboard. No Git or file access."""
import re

VERSION = re.compile(r"[1-9]\d{0,4}\.\d{1,5}\.\d{1,5}\.0", re.ASCII)
KINDS = {"feature": ("新功能", "New features"), "improvement": ("优化", "Improvements"),
         "fix": ("Bug 修复", "Bug fixes")}
SECTIONS = {**KINDS, "widget-api": ("组件 API", "Widget API")}
CHANNELS = ("development", "steam", "github")
STATES = ("include", "hold", "ignore", "withdraw", "merged")
EVIDENCE = ("pending", "checked", "user", "failed")


def drafts(rows):
    """Only explicitly written public text may cross the export boundary."""
    public = [row for row in rows if row["visible"]]

    def render(en=False, steam=False):
        sections = []
        for section, labels in SECTIONS.items():
            lines = []
            for item in public:
                if item["section"] != section:
                    continue
                title = item["enTitle" if en else "title"]
                detail = item["enDetail" if en else "detail"]
                lead = "[*][b]{}[/b]".format(title) if steam else "- **{}**".format(title)
                lines.append(lead + (" " + detail if detail else ""))
            if lines:
                header = "[h2]{}[/h2]\n[list]" if steam else "### {}\n"
                sections.append(header.format(labels[int(en)]) + "\n" + "\n".join(lines)
                                + ("\n[/list]" if steam else ""))
        return "\n\n".join(sections)

    zh = render()
    bilingual = public and all(r["enTitle"] and (not r["detail"] or r["enDetail"]) for r in public)
    return {"zh": zh, "steam": render(steam=True),
            "github": "## 中文\n\n" + zh + "\n\n---\n\n## English\n\n" + render(True) if bilingual else ""}


STEAM_KINDS = {"test": "测试增量", "candidate": "当时的正式版到测试版", "public": "正式更新", "review": "CSV 对照"}


def reachable(parents, start):
    seen, todo = set(), [start]
    while todo:
        sha = todo.pop()
        if sha in parents and sha not in seen:
            seen.add(sha)
            todo.extend(parents[sha])
    return seen


def steam_window(book, segment):
    """Resolve the moving draft from the same indexed history as the branch view."""
    info = book.get("steam", {})
    if segment != "since-public":
        return info.get("windows", {}).get(segment)
    latest = info.get("latest") or {}
    base = latest.get("source")
    if not base:
        return None
    dev = book["ranges"]["development"]
    scope = dict(base=base, target=dev["target"], baseBuild=latest["build"])
    if base == dev["base"] or (base in info.get("parents", {}) and base in dev["commits"]):
        return scope
    # A previous release branch may have been squashed. Only use a verified mapping.
    bridge = info.get("publicBridge")
    if bridge and bridge["base"] == base and bridge["mappedBase"] == dev["base"]:
        return dict(scope, **bridge)
    return None


def steam_scope(book, segment):
    info = book["steam"]
    scope = steam_window(book, segment)
    dev = book["ranges"]["development"]
    # Quiet commit indexing appends to development without rebuilding the Steam graph.
    # Its full sequence already represents all ancestors of the current tip in this cycle.
    if segment == "since-public":
        end = set(dev["commits"])
        label = "上次公开发版至今 · Build " + scope["baseBuild"] + " → 分支最新提交"
    else:
        end = reachable(info["parents"], scope["target"])
        label = STEAM_KINDS[scope["kind"]] + " · " + scope["baseBuild"] + " → " + scope["build"]
    before = reachable(info["parents"], scope["base"])
    tail = info["tail"]
    offset = scope.get("tailStart", len(tail))
    active = end - before
    commits = tail[offset:] + [s for s in dev["commits"] if s in active]
    return dict(scope, label=label, commits=commits, prior=tail[:offset] + sorted(before))


def steam_summary(book):
    info = book.get("steam", {})
    options = [dict(value=k, label=STEAM_KINDS[v["kind"]] + " · " + v["baseBuild"] + " → " + v["build"])
               for k, v in reversed(list(info.get("windows", {}).items()))]
    builds = {b["build"]: b for b in info.get("builds", [])}
    history = []
    for p in info.get("promotions", []):
        b = builds.get(p["build"])
        match = b and b.get("source") and b["manifest"] == p["manifest"]
        if not match or b["version"] != book["version"]:
            continue
        history.append(dict(build=p["build"], source=b["source"], time=p["time"],
                            recorded=bool(p.get("publication"))))
    return dict(options=options, history=history, warnings=info.get("warnings", []),
                sincePublic=steam_window(book, "since-public") is not None,
                latest=info.get("latest"), lastTest=info.get("lastTest"), review=info.get("review"))


def project(book, channel, segment=None):
    """Replay only revisions backed by the selected source range, in recorded order."""
    scope = steam_scope(book, segment) if segment else book["ranges"][channel]
    # Retain backup nodes in the ancestry graph for exact Steam/GitHub endpoints.
    sequence = [s for s in scope["commits"] if not book["sources"][s].get("ledgerBackup")]
    active = set(sequence)
    # An earlier revision can precede this channel's baseline. Never borrow a
    # later decision from outside the target's ancestry.
    prior = set(scope.get("prior", []))
    prior.add(scope["base"])
    prior.add(scope.get("mappedBase", scope["base"]))
    covered = {}
    rows = []
    facts = {}
    for fact in book["checks"].values():
        key = (fact["task"], fact["batch"], fact["edit"])
        facts.setdefault(key, []).append(fact)
    sources = {}
    for sha in sequence:
        source = book["sources"][sha]
        key = (source.get("task"), source.get("batch"), source.get("edit"))
        checks = facts.get(key, []) if all(key[:2]) and key[2] is not None else []
        sources[sha] = dict(source, sha=sha, checks=checks)

    for name, events in book["entries"].items():
        history = [e for e in events if e["at"] in active and set(e["commits"]) <= (active | prior)]
        if not history:
            continue
        row = history[-1].copy()
        # Only baseline applicability may be reviewed retrospectively.
        # Never import wording, evidence or later commits into this interval.
        for review in book.get("baselineReviews", []):
            if (review["id"] == name and review["rev"] == row["rev"] and review["base"] == scope["base"]
                    and review["changeAt"] == row.get("changeAt", row["at"]) and row["kind"] == "fix"):
                row["affectedBases"] = sorted(set(row.get("affectedBases", [])) | {scope["base"]})
                row["baselineReview"] = review
        # Only overrides are stored. The change kind still governs fix evidence.
        row.setdefault("section", row["kind"])
        refs = [sha for sha in row["commits"] if sha in active]
        for sha in refs:
            covered.setdefault(sha, []).append(name)
        # Acceptance covers a specific task/candidate. Never infer that all
        # behaviours in the commit passed. A recorded failure needs review.
        failures = {f["id"] for sha in refs for f in sources[sha]["checks"] if f["status"] == "failed"}
        conflict = bool(failures.difference(row["reviewedFailures"]))
        eligible = channel == "development" or channel in row["channels"]
        omission = ""
        if channel != "development" and eligible and row["state"] == "include":
            if row.get("changeAt", row["at"]) not in active:
                omission = "只补了验收，行为已在基线中"
            elif row["kind"] == "fix":
                if row.get("introduced") in active:
                    omission = "本段内引入又修复"
                elif row.get("introduced") not in prior and scope["base"] not in row.get("affectedBases", []):
                    omission = "待核对基线是否受影响"
                elif row["evidence"] == "pending":
                    omission = "待核对修复效果"
        visible = (eligible and row["state"] == "include" and not conflict and not omission
                   and row["evidence"] != "failed")
        rows.append(dict(row, id=name, history=history, refs=refs, conflict=conflict,
                         eligible=eligible, visible=visible, omission=omission,
                         tasks=sorted({sources[s].get("task") for s in refs if sources[s].get("task")}
                                      | set(row["tasks"]))))
    order = list(SECTIONS) + ["internal"]
    rows.sort(key=lambda r: (order.index(r["section"]), r["rank"], r["id"]))
    commits = [dict(sources[sha], entries=covered.get(sha, [])) for sha in sequence]
    missing = []
    for row in rows:
        fields = [field for field in ("enTitle", "enDetail")
                  if not row[field] and (field == "enTitle" or row["detail"])]
        if row["visible"] and fields:
            missing.append(dict(id=row["id"], rev=row["rev"], fields=fields))
    return dict(missingTranslations=missing, version=book["version"], revision=book["revision"], channel=channel,
                segment=segment, steam=steam_summary(book),
                base=scope["base"], mappedBase=scope.get("mappedBase", scope["base"]),
                target=scope["target"], label=scope.get("label", ""),
                updated=book["updated"], rows=rows, commits=commits,
                pending=sum(not c["entries"] for c in commits), drafts=drafts(rows),
                publications=book["publications"], channels=list(book["ranges"]))
