"""Per-version release notes managed by the collaboration CLI (Python 3.8+)."""
import argparse
import contextlib
import json
from pathlib import Path
import re
import subprocess
import sys
import time

sys.dont_write_bytecode = True
from build_wait_tasks import atomic, lease, utc, HEX, TASK
from build_ledger_backup import backup, is_backup_commit, ledger_path
from build_notes_view import CHANNELS, EVIDENCE, KINDS, STATES, VERSION, project, steam_summary, steam_window
from build_notes_steam import index_steam
from build_notes_receipts import refresh_public, upload_receipt

ROOT = Path(__file__).resolve().parents[1]
STORE = ROOT / ".build" / "collaboration"
MAX_BYTES = 8 * 1024 * 1024
KEY = re.compile(r"[a-z0-9][a-z0-9._-]{0,79}")
SHA = re.compile(r"[0-9a-f]{40}")
SECRET = re.compile(r"(?i)\b(password|passwd|token|secret|api[_-]?key|authorization|nonce)\s*[:=]")
PUBLIC_INTERNAL = re.compile(r"(?i)(?:[a-z]:\\|\.codex-probes|SnowDesktop_Discussions|"
                             r"\b[0-9a-f]{32,64}\b|编译通过，待验证|build passed, validation pending)")


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def safe(path):
    for node in (path, *path.parents):
        check(not node.is_symlink() and not (node.exists() and
              getattr(node.stat(), "st_file_attributes", 0) & 0x400), "Unexpected link in notes path")
    return path


def read(path):
    with safe(path).open("rb") as stream:
        data = stream.read(MAX_BYTES + 1)
    check(len(data) <= MAX_BYTES, "Metadata too large; existing file retained")
    return json.loads(data.decode("utf-8-sig"))


@contextlib.contextmanager
def transaction(directory):
    safe(directory).mkdir(parents=True, exist_ok=True)
    deadline = time.monotonic() + 5
    with contextlib.ExitStack() as stack:
        while True:
            try:
                stack.enter_context(lease(safe(directory / "notes.lock")))
                break
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    raise ValueError("Notes writer is busy; retry without changing revision")
                time.sleep(.05)
        yield


def git(*args):
    result = subprocess.run(["git", "--no-optional-locks", *args], cwd=ROOT, timeout=15,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    check(result.returncode == 0, "Git lookup failed: " + result.stderr.decode("utf-8", "replace")[:250])
    return result.stdout.decode("utf-8", "replace").rstrip("\r\n")


def resolve(value):
    check(re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9./_-]{0,150}", value), "Expected commit, tag or branch")
    sha = git("rev-parse", "--verify", value + "^{commit}")
    check(SHA.fullmatch(sha), "Unexpected commit ID")
    return sha


def index_sources(book, base, target):
    log = git("log", "--topo-order", "--reverse", "--format=%H%x09%s", base + ".." + target)
    commits = []
    for line in log.split("\n") if log else []:
        sha, _, subject = line.partition("\t")
        check(SHA.fullmatch(sha), "Invalid log entry")
        commits.append(sha)
        source = book["sources"].setdefault(sha, {"subject": "[已隐藏]" if SECRET.search(subject) else subject[:500]})
        if is_backup_commit(git, sha, subject):
            source["ledgerBackup"] = True
    return commits


def capture(book, channel, base, target, label=""):
    """Pin both endpoints, including merges, and retain sources after branch or task retirement."""
    original = base
    if channel != "development":
        # Steam can point at the tip of an older development branch, whose
        # squash on main has a different ID. Only exact tree identity qualifies.
        first = book["ranges"]["development"]["base"]
        if base != first and git("rev-parse", base + "^{tree}") == git("rev-parse", first + "^{tree}"):
            base = first
    check(git("merge-base", base, target) == base,
          "Base is not an ancestor. Check the channel baseline and map squashed commits to the development branch.")
    commits = index_sources(book, base, target)
    prior = []
    if channel != "development":
        active = book["ranges"]["development"]
        check(target in active["commits"] or target == first, "Select a target in the indexed development history")
        if base != first:
            prior = git("rev-list", first + ".." + base).splitlines()
    book["ranges"][channel] = dict(base=original, mappedBase=base, target=target, label=label,
                                    commits=commits, prior=prior)


def sync(book, args, observation=None):
    head = resolve("release/v" + args.version if args.version else "HEAD")
    check(json.loads(git("show", head + ":version.json"))["version"] == book["version"], "Wrong version branch")
    old = book["ranges"].get("development")
    if old and not args.base and head != old["target"] and git("merge-base", old["target"], head) == old["target"]:
        # Only the new tail needs reading on the normal commit path.
        capture(book, "development", old["target"], head)
        fresh = book["ranges"]["development"]
        fresh.update(base=old["base"], mappedBase=old["base"], commits=old["commits"] + fresh["commits"])
    elif not old or args.base:
        # The version change itself belongs to this cycle. This is a working
        # baseline only; release channels require their own explicit endpoints.
        base = resolve(args.base) if args.base else old and old["base"]
        if not base:
            start = git("log", "-1", "--format=%H", head, "--", "version.json")
            check(SHA.fullmatch(start), "Use sync --base with a reviewed starting commit")
            base = git("rev-parse", "--verify", start + "^1")
        capture(book, "development", base, head)
    else:
        check(old["target"] == head, "HEAD diverged. Review history before using sync --base")
    if not args.quiet or not old or args.base or (args.receipt and any(
            book["sources"][s]["subject"].startswith("chore(steam): 记录 ")
            for s in book["ranges"]["development"]["commits"][len(old["commits"]):])):
        index_steam(book, ROOT, git, read, safe, index_sources, observation, args.build)
    if args.receipt:
        check(HEX.fullmatch(args.receipt), "Invalid receipt")
        receipt = read(STORE / (args.receipt + ".commit.json"))
        sha = receipt["commit"]
        check(sha in book["sources"], "Commit outside current notes range; review sync --base")
        source = book["sources"][sha]
        task = receipt["participant"]
        check(TASK.fullmatch(task) and source.get("task", task) == task, "Mismatched commit owner")
        source.update(task=task, batch=receipt.get("batchId"), edit=receipt.get("editRevision"))
        name = receipt.get("taskName", "")
        if name and not SECRET.search(name):
            source["taskName"] = name[:160]
        if receipt.get("acceptanceId"):
            source["acceptance"] = receipt["acceptanceId"]
    if args.acceptance:
        check(HEX.fullmatch(args.acceptance), "Invalid acceptance")
        records = read(STORE / "state.json")["taskLedger"].get("acceptances", [])
        item = next((r for r in records if r["id"] == args.acceptance), None)
        check(item and item["status"] in ("passed", "failed"), "Missing completed acceptance")
        # Never copy private feedback, paths or conversation into this store.
        book["checks"][item["id"]] = dict(id=item["id"], task=item.get("candidateTask") or item["task"],
                                           batch=item.get("batchId"), edit=item.get("editRevision"),
                                           status=item["status"], utc=item["completedUtc"])


def clean(text, limit=500, public=False, field="text"):
    text = text.strip()
    check(len(text) <= limit, "{} length {} exceeds limit {}".format(field, len(text), limit))
    check(all(c.isprintable() or c == "\u3000" for c in text)
          and not SECRET.search(text), "Invalid or sensitive " + field)
    if public:
        check(not PUBLIC_INTERNAL.search(text), "Remove internal identifiers from public copy")
    return text


def revision(book, name, rev):
    check(KEY.fullmatch(name), "Use a short lowercase slug")
    events = book["entries"].get(name, [])
    check(rev == len(events), "Stale entry {}. Current revision: {}".format(name, len(events)))
    return events[-1].copy() if events else {}


def append(book, name, row, action):
    row.update(action=action, utc=utc(), rev=row.get("rev", 0) + 1)
    book["entries"].setdefault(name, []).append(row)


def edit(book, args):
    row = revision(book, args.id, args.rev)
    check(row.get("state") != "merged", "Edit the surviving entry instead")
    seq = book.get("steam", {}).get("tail", []) + book["ranges"]["development"]["commits"]
    seq = [s for s in seq if not book["sources"][s].get("ledgerBackup")]
    refs = set(row.get("commits", []))
    added = set()
    if args.commits:
        for short in args.commits.split(","):
            matches = [sha for sha in seq if sha.startswith(short)]
            check(len(short) >= 7 and len(matches) == 1, "Expected a unique current commit: " + short)
            added.add(matches[0])
    if args.task:
        check(TASK.fullmatch(args.task), "Invalid task")
        linked = [s for s in seq if book["sources"][s].get("task") == args.task]
        if not args.commits:
            check(linked, "No linked commits; provide --commits for manual attribution")
            added.update(linked)
    refs.update(added)
    check(refs and refs <= set(seq), "Explicit current sources required; check --commits or --task")
    row["tasks"] = sorted(set(row.get("tasks", [])) | ({args.task} if args.task else set()))
    row["commits"] = [s for s in seq if s in refs]
    previous = row.get("changeAt", row.get("at"))
    row["at"] = row["commits"][-1]
    check(not args.evidence_only or previous, "An evidence-only revision needs an existing change")
    new_source = not args.rev or added.difference(book["entries"][args.id][-1]["commits"])
    row["changeAt"] = row["at"] if new_source and not args.evidence_only else previous
    row["state"] = args.state or row.get("state", "include")
    row["kind"] = args.kind or row.get("kind", "internal" if row["state"] == "ignore" else "")
    if args.section == "auto":
        row.pop("section", None)
    elif args.section:
        check(row["kind"] in KINDS, "A section needs a public change kind")
        row["section"] = args.section
    if args.introduced or args.affected_base:
        check(row["kind"] == "fix", "Only fixes take regression evidence")
    if args.introduced:
        origin = resolve(args.introduced)
        check(origin != row["changeAt"] and (git("merge-base", origin, row["changeAt"]) == origin or
              (origin in book.get("steam", {}).get("tail", []) and
               row["changeAt"] in book["ranges"]["development"]["commits"])),
              "The introduction must precede the fix")
        row.update(introduced=origin, affectedBases=[])
    if args.affected_base:
        check(args.reason, "Describe why the baseline was affected")
        base = resolve(args.affected_base)
        row["affectedBases"] = sorted(set(row.get("affectedBases", [])) | {base})
    row["rank"] = args.rank if args.rank is not None else row.get("rank", 50)
    check(0 <= row["rank"] <= 999, "Rank must be 0..999")
    if args.channels:
        row["channels"] = sorted(set(args.channels.split(",")))
        check(set(row["channels"]) <= {"steam", "github"}, "Unknown channel")
    row.setdefault("channels", ["github", "steam"])
    prior_en = {k: row.get(k) for k in ("enTitle", "enDetail")}
    if any(x is not None for x in (args.title, args.detail)):
        row.update(enTitle="", enDetail="")
    for key in ("title", "detail", "enTitle", "enDetail"):
        value = getattr(args, key)
        row[key] = clean(value, 600 if key.lower().endswith("detail") else 180, True,
                         "--" + re.sub(r"([A-Z])", r"-\1", key).lower()) if value is not None else row.get(key, "")
    if row["state"] != "ignore":
        check(row["title"] and row["kind"] in KINDS, "A public change needs a title and kind")
    row["reason"] = clean(args.reason or "")
    check(row["reason"] or (not args.rev and row["state"] == "include"), "Provide a reason for this decision")
    # A later source change cannot silently inherit a previous verification.
    if args.rev and set(row["commits"]) != set(book["entries"][args.id][-1]["commits"]):
        row.update(evidence="pending", proof="", reviewedFailures=[])
    row["evidence"] = args.evidence or row.get("evidence", "pending")
    row["proof"] = clean(args.proof or "") if args.evidence else row.get("proof", "")
    check(not args.proof or args.evidence, "Specify --evidence with --proof")
    check(row["evidence"] == "pending" or row["proof"], "Describe what was actually checked with --proof")
    row.setdefault("reviewedFailures", [])
    if args.evidence in ("checked", "user"):
        identities = {(s.get("task"), s.get("batch"), s.get("edit"))
                      for s in (book["sources"][sha] for sha in refs)}
        row["reviewedFailures"] = [f["id"] for f in book["checks"].values()
                                   if f["status"] == "failed" and (f["task"], f["batch"], f["edit"]) in identities]
    args.cleared = [key for key, old in prior_en.items() if old and not row[key]]
    append(book, args.id, row, "edit" if args.rev else "add")


def review_baseline(book, args):
    latest = revision(book, args.id, args.rev)
    check(latest and latest["kind"] == "fix" and latest["state"] != "merged", "Expected an existing fix")
    check(1 <= args.source_rev <= args.rev, "Unknown source revision")
    original = book["entries"][args.id][args.source_rev - 1]
    anchor = original.get("changeAt", original["at"])
    check(original["kind"] == "fix" and anchor == latest.get("changeAt", latest["at"]),
          "Later behaviour cannot supply an earlier baseline review")
    base = resolve(args.affected_base)
    reason = clean(args.reason, field="--reason")
    check(reason and base != anchor, "Specify the affected baseline and review basis")
    scopes = list(book["ranges"].values()) + list(book.get("steam", {}).get("windows", {}).values())
    check(any(scope.get("base") == base for scope in scopes), "Expected a recorded range baseline")
    reviews = book.setdefault("baselineReviews", [])
    check(not any(r["id"] == args.id and r["rev"] == args.source_rev and r["base"] == base
                  for r in reviews), "Baseline review already recorded")
    reviews.append(dict(id=args.id, rev=args.source_rev, changeAt=anchor, base=base,
                        reason=reason, reviewedAtRev=args.rev, utc=utc()))


def merge(book, args):
    check(args.id != args.into, "Cannot merge an entry into itself")
    src = revision(book, args.id, args.rev)
    dest = revision(book, args.into, args.into_rev)
    check(src and dest and src["state"] != "merged" and dest["state"] in ("hold", "include"),
          "Check source and destination states")
    seq = book.get("steam", {}).get("tail", []) + book["ranges"]["development"]["commits"]
    refs = set(src["commits"] + dest["commits"])
    check(refs <= set(seq), "Merge requires current sources")
    combined = [s for s in seq if s in refs]
    reason = clean(args.reason)
    check(reason, "A merge requires a reason")
    src.update(state="merged", into=args.into, reason=reason, at=combined[-1])
    dest.update(commits=combined, tasks=sorted(set(src["tasks"] + dest["tasks"])), at=combined[-1], changeAt=combined[-1],
                reason=reason, evidence="pending", proof="", reviewedFailures=[])
    append(book, args.id, src, "merge")
    append(book, args.into, dest, "absorb")

def parser():
    p = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = p.add_subparsers(dest="action", required=True)
    update = commands.add_parser("sync", help="Index the development branch, including manual commits")
    update.add_argument("--receipt")
    update.add_argument("--acceptance")
    update.add_argument("--quiet", action="store_true")
    update.add_argument("--backup", action="store_true", help="Require a development branch backup after indexing")
    update.add_argument("--base")
    update.add_argument("--version", help="Index a local release branch without switching the checkout")
    update.add_argument("--public", action="store_true", help="Read Steam public anonymously before drafting CSV")
    update.add_argument("--build", help="Steam Build ID for CSV review")
    update.add_argument("--upload", help="Successful SteamPipe upload log filename")
    update.add_argument("--steamcmd")
    snapshot = commands.add_parser("backup", help="Commit an existing version ledger without reindexing")
    snapshot.add_argument("--version")
    change = commands.add_parser("edit", help="Add or revise one user-visible change")
    change.add_argument("id")
    change.add_argument("--rev", type=int, required=True)
    change.add_argument("--kind", choices=KINDS)
    change.add_argument("--section", choices=("auto", "widget-api"),
                        help="Group widget API changes separately or restore grouping by kind")
    change.add_argument("--commits")
    change.add_argument("--task")
    change.add_argument("--introduced", help="Source that introduced the regression")
    change.add_argument("--affected-base", help="Exact source independently confirmed to have the issue")
    change.add_argument("--evidence-only", action="store_true")
    change.add_argument("--title")
    change.add_argument("--detail")
    change.add_argument("--en-title", dest="enTitle")
    change.add_argument("--en-detail", dest="enDetail")
    change.add_argument("--reason")
    change.add_argument("--channels")
    change.add_argument("--state", choices=STATES[:-1])
    change.add_argument("--evidence", choices=EVIDENCE)
    change.add_argument("--proof")
    change.add_argument("--rank", type=int)
    baseline = commands.add_parser("baseline", help="Record an earlier baseline for an exact fix revision")
    baseline.add_argument("id")
    baseline.add_argument("--rev", type=int, required=True)
    baseline.add_argument("--source-rev", type=int, required=True)
    baseline.add_argument("--affected-base", required=True)
    baseline.add_argument("--reason", required=True)
    combine = commands.add_parser("merge")
    combine.add_argument("id")
    combine.add_argument("--rev", required=True, type=int)
    combine.add_argument("--into", required=True)
    combine.add_argument("--into-rev", required=True, type=int)
    combine.add_argument("--reason", required=True)
    scope = commands.add_parser("range", help="Pin a reviewed release comparison")
    scope.add_argument("channel", choices=CHANNELS[1:])
    scope.add_argument("--base", required=True)
    scope.add_argument("--target", required=True)
    scope.add_argument("--label", required=True)
    shipped = commands.add_parser("shipped", help="Record a confirmed publication; never uploads")
    shipped.add_argument("channel", choices=CHANNELS[1:])
    shipped.add_argument("--proof", required=True)
    shipped.add_argument("--rev", type=int, required=True)
    shipped.add_argument("--segment")
    listing = commands.add_parser("list")
    listing.add_argument("--task")
    listing.add_argument("--pending", action="store_true")
    listing.add_argument("--full", action="store_true")
    export = commands.add_parser("export", help="Print a review draft. Does not publish.")
    export.add_argument("--format", choices=["zh", "steam", "github"], default="zh")
    for cmd in (listing, export):
        cmd.add_argument("--channel", choices=CHANNELS, default="development")
        cmd.add_argument("--version")
        cmd.add_argument("--segment")
    for cmd in (change, combine, scope, shipped):
        cmd.add_argument("--version")
    return p


def output(view, args):
    if args.action == "export":
        if args.format == "github" and view["missingTranslations"]:
            raise ValueError("Missing translations: " + json.dumps(view["missingTranslations"]))
        check(view["drafts"][args.format], "No eligible entries or incomplete English translation")
        print(view["drafts"][args.format])
        print("Review draft only. Unassigned commits: {}. Check channel scope and evidence.".format(
            view["pending"]), file=sys.stderr)
        return
    if args.full:
        check(not args.task and not args.pending, "--full cannot be combined with a filter")
        print(json.dumps(view, ensure_ascii=False))
        return
    commits, rows = view["commits"], view["rows"]
    if args.task:
        rows = [r for r in rows if args.task in r["tasks"]]
        ids = {r["id"] for r in rows}
        commits = [c for c in commits if c.get("task") == args.task or ids.intersection(c["entries"])]
    pending = [c for c in commits if not c["entries"]]
    result = dict(version=view["version"], revision=view["revision"], channel=view["channel"],
                  base=view["base"], target=view["target"], commits=len(commits),
                  pending=[{"sha": c["sha"][:12], "task": c.get("task"), "subject": c["subject"]} for c in pending])
    if not args.pending:
        result["entries"] = [{k: r[k] for k in ("id", "rev", "kind", "section", "title", "state", "visible", "omission",
                                                "evidence", "conflict", "tasks")} for r in rows]
        included = {x["id"] for x in rows}
        result["missingTranslations"] = [r for r in view["missingTranslations"] if r["id"] in included]
        result["steam"] = view["steam"]
    print(json.dumps(result, ensure_ascii=False))


def main():
    argv = sys.argv[1:]
    args = parser().parse_args(argv[1:] if argv and argv[0] == "notes" else argv)
    version = getattr(args, "version", None) or read(ROOT / "version.json")["version"]
    check(VERSION.fullmatch(version), "Invalid version")
    folder = STORE / "release-notes"
    path = folder / (version + ".json")
    action = args.action
    observation = None
    segment = getattr(args, "segment", None)
    if segment:
        check(args.channel == "steam", "Use --channel steam or shipped steam with --segment")
    if action == "sync":
        check(not args.build or args.public, "CSV review requires --public")
        check(not args.upload or not args.version, "Upload indexing uses the current checkout")
        if args.public or args.upload:
            pipe = ROOT / "artifacts" / ("v" + version) / "steampipe"
            identity = read(ROOT / "packaging" / "steam-identity.json")
            app, depot = str(identity["appId"]), str(identity["windowsDepotId"])
            if args.upload:
                branch = read(ROOT / "packaging" / "steam-pipe.json")["privateDevelopmentBranch"]
                upload_receipt(pipe, args.upload, app, depot, branch, git, safe, read)
            if args.public:
                observation = refresh_public(pipe / "receipts", app, depot, safe, args.steamcmd)
    with transaction(folder):
        source = ledger_path(safe(path))
        if source.exists():
            book = read(source)
            check(book["schemaVersion"] == 1 and book["version"] == version, "Incompatible ledger")
        else:
            check(action == "sync", "No version record. Run scripts/build.bat notes sync first")
            book = dict(schemaVersion=1, version=version, revision=0, sources={}, ranges={},
                        entries={}, checks={}, publications=[], updated="")
        if action == "backup":
            print(json.dumps(backup(path, book, required=True)))
            return
        if segment:
            check(steam_window(book, segment) is not None, "Unknown Steam segment; sync and check Build IDs")
        if action in ("list", "export"):
            check(segment or args.channel in book["ranges"], "Set the reviewed channel range first")
            output(project(book, args.channel, segment), args)
            return
        before = json.dumps(book, ensure_ascii=False)
        if action == "sync":
            sync(book, args, observation)
        elif action == "edit":
            edit(book, args)
        elif action == "baseline":
            review_baseline(book, args)
        elif action == "merge":
            merge(book, args)
        elif action == "range":
            label = clean(args.label, 120)
            check(label, "A build or release label is required")
            capture(book, args.channel, resolve(args.base), resolve(args.target), label)
        elif action == "shipped":
            check(args.rev == book["revision"], "Changed since review; check the current projection")
            check(segment or args.channel in book["ranges"], "Set a reviewed range first")
            check(not segment or segment.startswith("public-"), "Only public Steam intervals can be recorded")
            view = project(book, args.channel, segment)
            proof = clean(args.proof)
            check(proof and not view["pending"], "Publication needs evidence and complete commit coverage")
            check(not any(r["eligible"] and r["state"] == "include" and
                          (r["conflict"] or r["evidence"] == "failed" or r["omission"].startswith("待核对"))
                          for r in view["rows"]), "Unresolved failure or missing fix evidence. Review before recording.")
            check(not any(p["channel"] == args.channel and p["label"] == view["label"]
                          for p in book["publications"]), "Already recorded")
            book["publications"].append(dict(channel=args.channel, label=view["label"], proof=proof,
                                              base=view["base"], target=view["target"], utc=utc(),
                                              entries={r["id"]: r["rev"] for r in view["rows"] if r["visible"]}))
        changed = before != json.dumps(book, ensure_ascii=False)
        if changed:
            book["revision"] += 1
            book["updated"] = utc()
        if changed or source != path:
            check(len(json.dumps(book, ensure_ascii=False, separators=(",", ":")).encode("utf-8")) <= MAX_BYTES,
                  "Version ledger exceeds limit; existing file retained")
            atomic(path, book, compact=True)
        if action == "sync":
            saved = backup(path, book, required=args.backup)
            if args.backup and args.quiet:
                print(json.dumps(saved))
        if not getattr(args, "quiet", False):
            view = project(book, getattr(args, "channel", "development"), segment)
            print(json.dumps(dict(version=version, revision=book["revision"], channel=view["channel"],
                                  commits=len(view["commits"]), pending=view["pending"],
                                  steam=steam_summary(book) if action == "sync" else None,
                                  backup=saved if action == "sync" else None,
                                  clearedTranslations=getattr(args, "cleared", []),
                                  entries=len(view["rows"]), entryRevision=len(book["entries"].get(
                                      getattr(args, "id", None), [])))))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, TypeError, OSError, subprocess.SubprocessError) as error:
        print("Notes: " + str(error), file=sys.stderr)
        sys.exit(2)
