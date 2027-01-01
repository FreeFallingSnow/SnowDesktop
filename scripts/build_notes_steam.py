"""Steam Build boundaries are independent of the version number and of editing the announcement."""
from datetime import datetime
import json
import re

from build_notes_receipts import HASH, NUMBER, log_text, public_info, require
from build_notes_view import reachable


def publication_records(git, app, depot, branch, versions):
    # Read the release branches too. A squash on main does not contain their publication commits.
    log = git("log", "--format=%H%x00%ct%x00%B%x00", "--grep=^chore(steam): 记录 ",
              "--branches=release/v*", "--remotes=origin/release/v*", "--branches=steam/publication-log", "HEAD")
    parts = log.split("\0")
    for i in range(0, len(parts) - 2, 3):
        sha, stamp, message = parts[i].strip(), parts[i+1], parts[i+2]
        title = re.match(r"chore\(steam\): 记录 (\S+) Build (\d+) 发布", message)
        runtime = re.search(r"runtimeBuildId\s+([\d.]+)-([a-fA-F0-9]+)", message)
        if not title or title[1] not in (branch, "public") or not runtime or runtime[1] not in versions:
            continue
        source = re.search(r"\bsourceCommit\s+([a-f0-9]{40})\b", message)
        manifest = re.search(r"Depot\s+" + depot + r"\s+Manifest\s+(\d+)", message)
        digest = re.search(r"(?i)manifest SHA-256\s+([a-f0-9]{64})", message)
        valid = source and manifest and digest and re.search(r"\bApp\s+" + app + r"\b", message)
        when = re.search(r"(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) UTC([+-]\d\d:\d\d)", message)
        if when:
            stamp = datetime.fromisoformat(when[1] + when[2]).timestamp()
        yield dict(build=title[2], branch=title[1], version=runtime[1], record=sha, time=int(stamp),
                   source=source[1] if valid else "", manifest=manifest[1] if manifest else "",
                   runtime=runtime[1] + "-" + runtime[2], digest=digest[1].lower() if digest else "")


def collect(root, git, read, safe, version, previous, app, depot, branch, saved):
    builds, promotions, warnings, published = {}, {}, [], {}
    partial = set()
    conflicts = set()

    def register(item):
        key = item["build"]
        prior = builds.get(key)
        if prior and any(prior.get(k) and item.get(k) and prior[k] != item[k]
                         for k in ("manifest", "source", "runtime", "digest", "version")):
            conflicts.add(key)
        if not prior or not prior.get("source") or (item["branch"] == branch and prior["branch"] != branch):
            builds[key] = item
        if item["branch"] == "public" and item.get("record") and item.get("source"):
            published[key, item["manifest"]] = item["record"]
            promotions.setdefault((key, item["manifest"]), dict(build=key, manifest=item["manifest"],
                                   time=item["time"], proof=item["record"]))

    for item in saved.get("builds", []):
        register(item)
    for event in saved.get("promotions", []):
        promotions[event["build"], event["manifest"]] = event
    versions = [previous, version]
    for item in publication_records(git, app, depot, branch, versions):
        register(item)
    for v in versions:
        folder = safe(root / "artifacts" / ("v" + v) / "steampipe" / "receipts")
        for path in sorted(folder.glob("*/notes-upload.json")):
            item = read(path)
            if (item["app"] == app and item["depot"] == depot and item["version"] == v and
                    item["branch"] in (branch, "public") and NUMBER.fullmatch(item["build"]) and
                    NUMBER.fullmatch(item["manifest"])):
                register(item)
        for path in sorted(folder.glob("*/*app-info*.log")):
            try:
                text = log_text(safe(path))
                # Some historical receipts saved just the public branch. A complete
                # readback of the same Build and timestamp is still required.
                if text.startswith("time=") and ("app=" + app) in text:
                    short = re.search(r'"public"\s*\{\s*"buildid"\s*"(\d+)"\s*"timeupdated"\s*"(\d+)"', text)
                    if short:
                        partial.add((short[1], int(short[2])))
                        continue
                event = public_info(text, app, depot)
            except (OSError, KeyError, ValueError, TypeError):
                if v == version:
                    warnings.append("有 Steam 回查文件无法解析，需核对发布顺序。")
                continue
            key = event["build"], event["manifest"]
            old = promotions.get(key)
            if not old or old.get("recorded") != "readback" or event["time"] > old["time"]:
                event.update(proof=path.name, recorded="readback")
                promotions[key] = event
    for key in conflicts:
        builds[key]["source"] = ""
        warnings.append("Build " + key + " 的发布证据冲突。")
    for key, sha in published.items():
        promotions[key]["publication"] = sha
    if partial.difference((p["build"], p["time"]) for p in promotions.values()):
        warnings.append("有历史正式版缺少完整的 Depot 清单回查，需核对。")
    return (sorted(builds.values(), key=lambda b: (b["time"], int(b["build"]))),
            sorted(promotions.values(), key=lambda p: p["time"]), warnings)


def index_steam(book, root, git, read, safe, index_sources, observation, build):
    dev = book["ranges"]["development"]
    version = book["version"]
    previous = json.loads(git("show", dev["base"] + ":version.json"))["version"]
    require(re.fullmatch(r"\d+\.\d+\.\d+\.0", previous), "Invalid previous version")
    identity = read(root / "packaging" / "steam-identity.json")
    branch = read(root / "packaging" / "steam-pipe.json")["privateDevelopmentBranch"]
    app, depot = str(identity["appId"]), str(identity["windowsDepotId"])
    builds, promotions, warnings = collect(root, git, read, safe, version, previous, app, depot, branch,
                                           book.get("steam", {}))
    by_id = {b["build"]: b for b in builds}
    tests = [b for b in builds if b["branch"] == branch]
    public = []
    for p in promotions:
        match = by_id.get(p["build"])
        if not match or p["manifest"] != match["manifest"]:
            public.append(dict(p, source="", version=""))
        else:
            public.append(dict(match, time=p["time"]))
    windows = {}
    active = set(dev["commits"])
    # One graph supports ancestry checks and all subsequent read-only projections.
    parents = {}
    if any(b["version"] == version for b in builds):
        for line in git("rev-list", "--parents", dev["base"] + ".." + dev["target"]).splitlines():
            sha, *ancestors = line.split()
            parents[sha] = ancestors
    # A prior Steam build may precede the exact tree squashed into main.
    # Preserve that tail separately. Never treat the squash as the previous Steam build.
    tail, bridge, origin = [], None, None
    bases = [b for b in [next((i for i in reversed(items) if i["version"] == previous), None)
                         for items in (tests, public)] if b and b.get("source")]
    if bases:
        release = git("log", "-1", "--format=%B", dev["base"])
        marker = re.search(r"Release branch\s+([a-f0-9]{40})\b", release)
        if marker and git("rev-parse", marker[1] + "^{tree}") == git("rev-parse", dev["base"] + "^{tree}"):
            bridge = marker[1]
            for b in sorted(bases, key=lambda b: b["time"]):
                if git("merge-base", b["source"], bridge) == b["source"]:
                    origin = b["source"]
                    tail = index_sources(book, b["source"], bridge)
                    break
    mapped = {}
    for b in bases:
        if b["source"] in tail:
            mapped[b["source"]] = tail.index(b["source"]) + 1
        elif b["source"] == bridge or git("rev-parse", b["source"] + "^{tree}") == git("rev-parse", dev["base"] + "^{tree}"):
            mapped[b["source"]] = len(tail)
        elif b["source"] == origin:
            mapped[b["source"]] = 0

    def add(kind, base, target):
        build = target["build"]
        name = kind + "-" + build
        start = base.get("source") if base else None
        end = target.get("source")
        if not start or not end or end not in active or not HASH.fullmatch(start):
            warnings.append("Build " + build + " 缺少可核实的上次发布或本次源码。")
            return
        meta = dict(base=start, target=end, baseBuild=base["build"], build=build, kind=kind,
                    time=target["time"], manifest=target["manifest"])
        if start in active or start == dev["base"]:
            if start != dev["base"] and start not in reachable(parents, end):
                warnings.append("Build " + build + " 的源码分叉或回退，需单独核对。")
                return
        elif start in mapped:
            meta.update(mappedBase=dev["base"], tailStart=mapped[start])
        else:
            warnings.append("Build " + base["build"] + " 的跨版本源码尚未对齐。")
            return
        windows[name] = meta

    for i, target in enumerate(tests):
        if target["version"] != version:
            continue
        add("test", tests[i-1] if i else None, target)
        baseline = next((p for p in reversed(public) if p["time"] < target["time"]), None)
        add("candidate", baseline, target)
    for i, target in enumerate(public):
        if target["version"] == version:
            add("public", public[i-1] if i else None, target)
    latest = public[-1] if public else None
    if latest and not latest.get("source"):
        warnings.append("公开 Build " + latest["build"] + " 未匹配到发行源码，暂不能确定 CSV 范围。")
    review = None
    if observation:
        require(latest and observation["build"] == latest["build"] and observation["manifest"] == latest["manifest"],
                "Steam public and local history disagree. Check for a rollback before preparing CSV.")
        for point, promotion in zip(public, promotions):
            if (point["version"] == version or point is latest) and point.get("source") and not promotion.get("publication"):
                warnings.append("请补登 public Build " + point["build"] + " 的生效记录，源码 " + point["source"][:12] + "。")
        if build:
            require(build in by_id and by_id[build]["version"] == version, "Unknown target Build for this version")
            if build == latest["build"]:
                review = "public-" + build
            else:
                add("review", latest, by_id[build])
                review = "review-" + build
            if review not in windows:
                review = None
                warnings.append("CSV 比较范围尚未核实。")
    def endpoint(item):
        if item:
            return dict(build=item["build"], source=item.get("source"), time=item["time"], manifest=item["manifest"])

    # A plain sync after editing must not invalidate a reviewed interval with unchanged endpoints.
    saved = book.get("steam", {})
    old_review = saved.get("review")
    if not observation and old_review and saved.get("latest") == endpoint(latest):
        old = saved["windows"][old_review]
        if old["kind"] == "review" and by_id.get(old["build"], {}).get("source") == old["target"]:
            add("review", latest, by_id[old["build"]])
        if windows.get(old_review) == old:
            review = old_review
    book["steam"] = dict(builds=builds, promotions=promotions, windows=windows, parents=parents,
                         latest=endpoint(latest), lastTest=endpoint(tests[-1]) if tests else None, review=review,
                         tail=tail, warnings=sorted(set(warnings)), branch=branch)
    if latest and latest.get("source") in mapped:
        base = latest["source"]
        book["steam"]["publicBridge"] = dict(base=base, mappedBase=dev["base"], tailStart=mapped[base])
