"""Commit public feedback, static review records and release notes under the coordinator's Git lease."""
import contextlib
import json
import time
import os
from pathlib import Path
import re
import subprocess
import sys

from build_resource_commit import commit_lease, output
from build_shared_resources import COMMIT_PENDING, GIT_CHECKOUT_OVERRIDES, strict_json
from build_wait_tasks import atomic_bytes, lease

ROOT = Path(__file__).resolve().parents[1]
STORE = ROOT / ".build" / "collaboration"
DIRECTORY = "collaboration-backups"
INTERVAL = 5
LEDGER = re.compile(r"(?:feedback|review)/ledger\.json|release-notes/[1-9][0-9]{0,4}(?:\.[0-9]{1,5}){2}\.0\.json")
PRIVATE = re.compile(r"(?i)SnowDesktop_Discussions|\.codex-(?:probes|remote-attachments)|"
                     r"(?<![a-z])[a-z]:[\\/]|/(?:home|Users)/|(?:password|passwd|token|secret|api[_-]?key|authorization|nonce)"
                     r"""["']?\s*[:=]|\b(?:github_pat_|gh[pousr]_|sk-)[a-z0-9_-]{16,}""")


def plain(path):
    if path.is_symlink() or (path.exists() and getattr(path.stat(), "st_file_attributes", 0) & 0x400):
        raise ValueError("Unexpected link in backup path: " + path.name)
    return path


LIMIT = 8 * 1024 * 1024


def safe(path):
    for item in (path, *path.parents):
        plain(item)
    return path


def read(path):
    with safe(path).open("rb") as stream:
        data = stream.read(LIMIT + 1)
    if len(data) > LIMIT:
        raise ValueError("Ledger exceeds 8 MiB")
    return json.loads(data.decode("utf-8-sig"))


@contextlib.contextmanager
def writing(folder, name):
    safe(folder).mkdir(parents=True, exist_ok=True)
    deadline = time.monotonic() + 5
    with contextlib.ExitStack() as stack:
        while True:
            try:
                stack.enter_context(lease(safe(folder / (name + ".lock"))))
                break
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    raise ValueError(name.capitalize() + " is busy. Retry with the same revision.")
                time.sleep(.05)
        yield


def destination(source):
    relative = source.relative_to(STORE)
    if not LEDGER.fullmatch(relative.as_posix()):
        raise ValueError("Only feedback, static reviews and release notes can be backed up")
    directory = plain(ROOT / DIRECTORY)
    plain(directory / relative.parent)
    return plain(directory / relative)


def ledger_path(source):
    """Seed a new checkout from a clean snapshot. Never replace existing live data."""
    if source.exists():
        return source
    target = destination(source)
    if not target.exists():
        return source
    name = target.relative_to(ROOT).as_posix()
    if output(ROOT, "status", "--porcelain", "--", name):
        raise ValueError("Inspect local backup changes before reading " + name)
    output(ROOT, "ls-files", "--error-unmatch", "--", name)
    return target


def is_backup_commit(git, sha, subject):
    if not subject.startswith("chore(backup): "):
        return False
    paths = git("diff-tree", "--no-commit-id", "--name-only", "--no-renames", "-r", sha).splitlines()
    prefix = DIRECTORY + "/"
    return bool(paths) and all(p.startswith(prefix) and LEDGER.fullmatch(p[len(prefix):]) for p in paths)


def development(book):
    return [sha for sha in book["ranges"]["development"]["commits"]
            if not book["sources"][sha].get("ledgerBackup")]


def notes_content(book):
    # Export and Steam can use a backup commit as an exact endpoint. Keep it in
    # the ledger, but do not publish a new snapshot just to index the last one.
    content = dict(book)
    for field in ("revision", "updated"):
        content.pop(field, None)
    content["sources"] = {key: item for key, item in book["sources"].items() if not item.get("ledgerBackup")}
    ranges = dict(book["ranges"])
    ranges["development"] = dict(ranges["development"], commits=development(book), target=None)
    content["ranges"] = ranges
    if "steam" in book:
        parents = book["steam"].get("parents", {})
        content["steam"] = dict(book["steam"], parents={s: parents[s] for s in parents if s in content["sources"]})
    return content


def due(previous, value, required):
    if "events" in value:
        events = previous["events"]
        if value["events"][:len(events)] != events:
            raise ValueError("Ledger history diverged from the backup. Check live data.")
    else:
        if previous["version"] != value["version"] or previous["revision"] > value["revision"]:
            raise ValueError("Notes version or revision conflicts with the backup. Check live data.")
        for key, history in previous["entries"].items():
            if value["entries"].get(key, [])[:len(history)] != history:
                raise ValueError("Notes history diverged for " + key + ". Check live data.")
        old, new = development(previous), development(value)
        if not required:
            return new[:len(old)] != old or len(new) - len(old) >= INTERVAL
        return notes_content(previous) != notes_content(value)
    return previous != value


def publish(source, value, required):
    target = destination(source)
    name = target.relative_to(ROOT).as_posix()
    if any(key in os.environ for key in GIT_CHECKOUT_OVERRIDES):
        raise ValueError("Backup requires the ordinary checkout and index")
    with commit_lease(plain(STORE / "git.lock")):
        if (STORE / COMMIT_PENDING).exists():
            raise ValueError("Finish the pending language commit before backing up")
        ver = strict_json((ROOT / "version.json").read_bytes())["version"]
        top, branch = output(ROOT, "rev-parse", "--show-toplevel", "--abbrev-ref", "HEAD").decode().splitlines()
        if Path(top).resolve() != ROOT or branch != "release/v" + ver:
            raise ValueError("Run backups from the current release/v" + ver + " checkout")
        status = output(ROOT, "status", "--porcelain", "--", name)
        data = json.dumps(value, indent=2, ensure_ascii=False) + "\n"
        if PRIVATE.search(data):
            raise ValueError("Potentially private data in " + name + ". Review before public backup.")
        raw = data.encode("utf-8")
        if len(raw) > 8 * 1024 * 1024:
            raw = json.dumps(value, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        # An explicit retry can finish the exact uncommitted file left by a failed
        # git commit. Never replace a manual edit or an already staged version.
        if status and not (required and status[:2] in (b" M", b" A", b"??")
                           and target.is_file() and target.read_bytes() == raw):
            raise ValueError("Uncommitted backup changes in " + name + ". Inspect them before retrying.")
        if target.exists() and status[:2] not in (b" A", b"??"):
            previous = strict_json(output(ROOT, "show", "HEAD:" + name))
            if not due(previous, value, required):
                if not required:
                    return None
                return dict(status="unchanged", path=name,
                            commit=output(ROOT, "log", "-1", "--format=%H", "--", name).decode().strip())
        if "events" in value:
            event = value["events"][-1]
            label = "{} r{}".format(event["id"], event["rev"])
            if source.parent.name == "review":
                subject = "chore(backup): 备份静态审查 {} / Back up static reviews {}".format(label, label)
            else:
                subject = "chore(backup): 备份协作反馈 {} / Back up feedback {}".format(label, label)
        else:
            label = "v{} r{}".format(value["version"], value["revision"])
            subject = "chore(backup): 备份更新日志 {} / Back up release notes {}".format(label, label)
        target.parent.mkdir(parents=True, exist_ok=True)
        atomic_bytes(target, raw)
        output(ROOT, "add", "--intent-to-add", "--", name)
        output(ROOT, "commit", "--only", "--quiet", "-m", subject, "--", name)
        commit = output(ROOT, "rev-parse", "HEAD").decode().strip()
        paths = output(ROOT, "diff-tree", "--no-commit-id", "--name-only", "-r", commit).decode().splitlines()
        if paths != [name] or strict_json(output(ROOT, "show", commit + ":" + name)) != value:
            raise ValueError("Committed backup differs from the ledger")
        return dict(status="committed", path=name, commit=commit)


def backup(source, value, *, required=False):
    # A rejected snapshot must never make the caller replay a saved feedback event.
    try:
        return publish(source, value, required)
    except (ValueError, KeyError, TypeError, IndexError, OSError, subprocess.SubprocessError) as error:
        if required:
            raise ValueError("Backup failed: " + str(error)) from error
        command = "notes backup --version " + value["version"] if "version" in value else source.parent.name + " backup"
        print("Ledger saved. Retry only the backup: scripts/build.bat " + command +
              " (" + str(error) + ")", file=sys.stderr)
        return dict(status="failed", retry=command)
