"""Record collaboration feedback independently of builds and the task archive."""
import argparse
import contextlib
import json
from pathlib import Path
import re
import sys
import time

sys.dont_write_bytecode = True
from build_wait_tasks import HEX, TASK, atomic, lease, utc
from build_ledger_backup import PRIVATE as BACKUP_PRIVATE, backup, destination, ledger_path
from build_feedback_view import AREAS, FIELDS, PRIORITIES, PRIVATE, STATES, detail, listing, project, require

ROOT = Path(__file__).resolve().parents[1]
ARCHIVE = ROOT / "scripts" / "collaboration_feedback.json"
FOLDER = ROOT / ".build" / "collaboration" / "feedback"
LIMIT = 8 * 1024 * 1024
TEXT = {"title": 140, "area": 40, "priority": 2, "status": 10, "summary": 600, "next": 400,
        "proof": 1200, "impact": 500, "check": 400, "source": 16, "task": 80, "batch": 32, "run": 32, "commit": 40}


def safe(path):
    for item in (path, *path.parents):
        require(not item.is_symlink() and not (item.exists() and
                getattr(item.stat(), "st_file_attributes", 0) & 0x400), "Unsafe feedback path")
    return path


def read(path):
    with safe(path).open("rb") as stream:
        data = stream.read(LIMIT + 1)
    require(len(data) <= LIMIT, "Feedback data exceeds 8 MiB")
    return json.loads(data.decode("utf-8-sig"))


@contextlib.contextmanager
def writing():
    safe(FOLDER).mkdir(parents=True, exist_ok=True)
    deadline = time.monotonic() + 5
    with contextlib.ExitStack() as stack:
        while True:
            try:
                stack.enter_context(lease(safe(FOLDER / "feedback.lock")))
                break
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    raise ValueError("Feedback is busy. Retry with the same revision.")
                time.sleep(.05)
        yield


def incoming(args):
    fields = {k: getattr(args, k) for k in TEXT if getattr(args, k) is not None}
    if args.stdin:
        raw = sys.stdin.buffer.read(32769)
        require(len(raw) <= 32768, "Feedback input too large")
        extra = json.loads(raw.decode("utf-8-sig"))
        require(isinstance(extra, dict) and extra.keys() <= TEXT.keys() and not fields.keys() & extra.keys(),
                "Expected unique feedback fields on stdin")
        fields.update(extra)
    for key, value in fields.items():
        require(isinstance(value, str) and value.strip() and len(value) <= TEXT[key] and
                all(c.isprintable() or c == "\u3000" for c in value) and not PRIVATE.search(value),
                "Invalid, sensitive or overlong field: " + key)
        require(not BACKUP_PRIVATE.search(json.dumps(value, ensure_ascii=False)),
                "Private backup data in --" + key + ". Remove local paths or credentials before saving.")
        fields[key] = value.strip()
    require(TASK.fullmatch(fields.get("task", "")), "Supply the originating --task ID")
    require(fields.get("summary"), "Describe the current finding with --summary")
    require(fields.get("source") in ("report", "code", "observed"), "Use --source report, code or observed")
    for k in ("batch", "run"):
        require(k not in fields or HEX.fullmatch(fields[k]), "Invalid " + k)
    require("commit" not in fields or re.fullmatch("[0-9a-f]{7,40}", fields["commit"]), "Invalid commit ID")
    return fields


def record(view, args, fields):
    if args.action == "add":
        key = "CF-{:03d}".format(max((int(r["id"][3:]) for r in view["records"]), default=0) + 1)
        require(fields.get("title") and fields.get("impact"), "Supply --title and --impact")
        require(all(r["title"].casefold() != fields["title"].casefold() for r in view["records"]),
                "Existing title. Update the original ID instead.")
        prior = dict(rev=0, area="其他", priority="P2", status="open")
    else:
        key = args.id
        prior = detail(view, key)
        require(args.rev == prior["rev"], "Stale revision for {}. Read revision {} first.".format(key, prior["rev"]))
    if "status" in fields:
        require(args.action == "update" and fields["status"] in ("open", "resolved", "closed"),
                "Use close or reopen for a status change")
        if fields["status"] == "resolved":
            fields["status"] = "closed"
        require(prior["status"] != "closed" or fields["status"] != "open", "Use reopen or repeat for a closed issue")
    event = {k: prior[k] for k in FIELDS if k in prior}
    event.update(fields)
    if args.action == "close":
        require(prior["status"] == "open", "Already closed. Use update to supplement evidence")
        event["status"] = "closed"
    if args.action in ("repeat", "reopen"):
        require(args.action == "repeat" or prior["status"] == "closed", "Already open. Use update or repeat")
        event["status"] = "open"
    if event["status"] == "closed":
        require(fields.get("proof") and fields["source"] != "report" and "next" not in fields,
                "Closing requires a code check or observation, --proof and no next step")
        event["next"] = ""
    else:
        require("check" not in fields, "Use --next for open issues")
    require("next" in event, "Supply the next step with --next")
    return dict(event, id=key, rev=prior["rev"] + 1, action=args.action, utc=utc())


def redact_unpublished(args, ledger, path):
    # Only the originating task may remove a rejected field from its
    # uncommitted tail. Never rewrite the archived prefix or status.
    target = destination(path)
    prior = read(target)["events"] if target.exists() else []
    require(ledger["events"][:len(prior)] == prior, "Inspect divergent backup history first")
    tail = ledger["events"][len(prior):]
    require(tail and tail[-1]["id"] == args.id and tail[-1]["rev"] == args.rev
            and tail[-1]["task"] == args.task, "Expected your last unbacked event and exact revision")
    event = tail[-1]
    fields = [key for key in ("title", "summary", "next", "check", "proof", "impact")
              if key in event and BACKUP_PRIVATE.search(json.dumps(event[key], ensure_ascii=False))]
    require(fields, "No sensitive feedback text to redact")
    for key in fields:
        event[key] = "已移除未备份的敏感内容，请补录 " + key
    event["redactedFields"] = fields
    event["redactedUtc"] = utc()
    return event


def parser():
    p = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = p.add_subparsers(dest="action", required=True)
    ls = commands.add_parser("list")
    ls.add_argument("--status", choices=STATES, type=lambda s: "closed" if s == "resolved" else s)
    ls.add_argument("--priority", choices=PRIORITIES)
    ls.add_argument("--area", choices=AREAS)
    ls.add_argument("--query")
    commands.add_parser("show").add_argument("id", type=str.upper)
    redact = commands.add_parser("redact", help="Remove private text from your rejected, unbacked last event")
    redact.add_argument("id", type=str.upper)
    redact.add_argument("--rev", type=int, required=True)
    redact.add_argument("--task", required=True)
    commands.add_parser("backup", help="Commit the feedback ledger on the development branch")
    for action in ("add", "update", "close", "reopen", "repeat"):
        cmd = commands.add_parser(action, allow_abbrev=False)
        if action != "add":
            cmd.add_argument("id", type=str.upper)
            cmd.add_argument("--rev", type=int, required=True)
        for k in TEXT:
            cmd.add_argument("--" + k)
        cmd.add_argument("--stdin", action="store_true", help="Read additional fields as a single UTF-8 JSON object")
    return p


def main():
    argv = sys.argv[1:]
    args = parser().parse_args(argv[1:] if argv and argv[0] == "feedback" else argv)
    edit = args.action not in ("list", "show", "backup")
    fields = incoming(args) if edit and args.action != "redact" else None
    archive = read(ARCHIVE)
    with writing() if edit or args.action == "backup" else contextlib.nullcontext():
        path = safe(FOLDER / "ledger.json")
        source = ledger_path(path)
        ledger = read(source) if source.exists() else dict(schemaVersion=1, events=[])
        view = project(archive, ledger)
        if args.action == "backup":
            require(ledger["events"], "No feedback events to back up")
            print(json.dumps(backup(path, ledger, required=True)))
            return
        if args.action == "list":
            result = listing(view, args.status, args.priority, args.area, args.query)
        elif args.action == "show":
            result = detail(view, args.id)
        else:
            if args.action == "redact":
                event = redact_unpublished(args, ledger, path)
            else:
                event = record(view, args, fields)
                ledger["events"].append(event)
            require(not BACKUP_PRIVATE.search(json.dumps(ledger, ensure_ascii=False, indent=2)),
                    "Private data in ledger; correct the rejected event with feedback redact before adding more.")
            # Replay before replacement. Reject invalid transitions without altering prior evidence.
            updated = project(archive, ledger)
            require(len(json.dumps(ledger, ensure_ascii=False, separators=(",", ":")).encode("utf8")) <= LIMIT,
                    "Feedback ledger exceeds 8 MiB; previous data retained")
            atomic(path, ledger, compact=True)
            result = dict(id=event["id"], rev=event["rev"], status=event["status"], counts=updated["counts"],
                          backup=backup(path, ledger))
    print(json.dumps(result, ensure_ascii=False))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, TypeError, OSError) as error:
        print("Feedback: " + str(error), file=sys.stderr)
        sys.exit(2)
