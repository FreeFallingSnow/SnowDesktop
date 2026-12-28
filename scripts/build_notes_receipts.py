"""Read local SteamPipe evidence. Keep raw logs and account data out of the dashboard."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from datetime import datetime, timezone

from build_wait_tasks import atomic

NUMBER = re.compile(r"[1-9][0-9]{0,19}")
HASH = re.compile(r"[a-f0-9]{40}")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def log_text(path):
    with path.open("rb") as stream:
        raw = stream.read(4 * 1024 * 1024 + 1)
    require(len(raw) <= 4 * 1024 * 1024, "Steam evidence log too large")
    return raw.decode("utf-16" if raw.startswith(b"\xff\xfe") else "utf-8-sig", "replace")


def public_info(text, app, depot):
    """Read the named app, depot and branch, never the first buildid or gid in a dump."""
    start = re.search(r'(?m)^\s*"' + app + r'"\s*\{', text)
    require(start, "App missing from SteamCMD readback")
    tokens = iter(re.findall(r'"(?:\\.|[^"\\])*"|[{}]', text[start.end():]))

    def block(depth):
        require(depth < 24, "Malformed Steam app info")
        result = {}
        for token in tokens:
            if token == "}":
                return result
            key = token[1:-1]
            value = next(tokens, "")
            require(token.startswith('"') and (value.startswith('"') or value == "{"), "Invalid Steam app info")
            result[key] = block(depth + 1) if value == "{" else value[1:-1]
        raise ValueError("Truncated Steam app info")

    depots = block(0)["depots"]
    branch = depots["branches"]["public"]
    build, stamp = branch["buildid"], branch["timeupdated"]
    manifest = depots[depot]["manifests"]["public"]["gid"]
    require(all(NUMBER.fullmatch(v) for v in (manifest, stamp, build)), "Invalid public branch")
    return dict(build=build, manifest=manifest, time=int(stamp))


def refresh_public(folder, app, depot, safe, executable=None):
    """Run only on upload or explicit review, never from the read-only web service."""
    exe = executable or os.environ.get("SNOWDESKTOP_STEAMCMD_PATH") or shutil.which("steamcmd.exe")
    require(exe and Path(exe).name.lower() == "steamcmd.exe" and Path(exe).is_file(), "SteamCMD unavailable")
    result = subprocess.run([exe, "+@ShutdownOnFailedCommand", "1", "+@NoPromptForPassword", "1",
                             "+login", "anonymous", "+app_info_update", "1", "+app_info_print", app, "+quit"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=75)
    require(result.returncode == 0, "SteamCMD public readback failed")
    text = result.stdout.decode("utf-8", "replace")
    event = public_info(text, app, depot)
    dest = safe(folder / ("public-" + event["build"]))
    dest.mkdir(parents=True, exist_ok=True)
    name = datetime.now(timezone.utc).strftime("app-info-%Y%m%dT%H%M%S%fZ.log")
    with safe(dest / name).open("x", encoding="utf-8") as stream:
        stream.write(text)
    return dict(event, observed=name)


def snapshot_source(git, safe, provenance):
    """Compare the actual candidate to Git. capturedHead can predate a fix in the package."""
    common = Path(git("rev-parse", "--path-format=absolute", "--git-common-dir"))
    store = common / "snowdesktop-candidates"
    snapshot = provenance["snapshot"]
    require(re.fullmatch("[0-9a-f]{32}", snapshot), "Invalid snapshot")
    raw = safe(store / "manifests" / (snapshot + ".json")).read_bytes()
    require(hashlib.sha256(raw).hexdigest() == provenance["sourceManifestDigest"], "Snapshot digest mismatch")
    saved = json.loads(raw.decode("utf-8-sig"))
    require(saved["id"] == snapshot and saved["captureComplete"] and
            saved["sourceDigest"] == provenance["sourceDigest"], "Wrong package snapshot")
    files = {}
    for item in saved["files"]:
        if item["state"] == "deleted":
            continue
        digest = item["sha256"]
        require(re.fullmatch("[a-f0-9]{64}", digest), "Invalid snapshot hash")
        content = safe(store / "objects" / digest).read_bytes()
        require(hashlib.sha256(content).hexdigest() == digest, "Snapshot file mismatch")
        variants = [content]
        if b"\0" not in content and b"\r\n" in content:
            variants.append(content.replace(b"\r\n", b"\n"))
        files[item["path"]] = {hashlib.sha1(b"blob %d\0" % len(v) + v).hexdigest() for v in variants}
    captured = provenance["capturedHead"]
    require(HASH.fullmatch(captured), "Missing captured source")
    require(git("merge-base", captured, "HEAD") == captured, "Candidate is on another branch")
    # First matching source after capture. Do not use a later publication/verification commit.
    for sha in [captured] + git("rev-list", "--reverse", "--ancestry-path", captured + "..HEAD").splitlines():
        tree = {}
        for line in git("ls-tree", "-rz", sha).split("\0"):
            if not line:
                continue
            meta, path = line.split("\t", 1)
            if not path.startswith((".vscode/", ".vs/")):
                tree[path] = meta.split()[-1]
        if tree.keys() == files.keys() and all(tree[path] in ids for path, ids in files.items()):
            return sha
    raise ValueError("No exact source for Steam package. Record the verified sourceCommit in the publication commit.")


def upload_receipt(pipe, name, app, depot, branch, git, safe, read):
    """Called after a successful SteamPipe exit. Preview and partial uploads never create a boundary."""
    require(re.fullmatch(r"upload-(dev|public)-\d{8}-\d{6}\.log", name), "Expected an upload log filename")
    private = name.startswith("upload-dev-")
    mode = "upload-dev" if private else "upload-public"
    target = branch if private else "public"
    log = log_text(safe(pipe / "logs" / name))
    vdf = log_text(safe(pipe / "scripts" / ("app_build_" + app + "_" + mode + ".vdf")))
    request = read(pipe / "last-request.json")
    require(Path(request["log"]).name == name and request["targetBranch"] == target and
            str(request["steamAppId"]) == app and str(request["windowsDepotId"]) == depot and
            re.findall(r'(?i)"SetLive"\s+"([^"]+)"', vdf) == [target], "Upload target mismatch")
    matches = re.findall(r"Successfully finished AppID " + app + r" build \(BuildID (\d+)\)", log)
    require(len(matches) == 1 and NUMBER.fullmatch(matches[0]), "SteamPipe success receipt missing or ambiguous")
    build = matches[0]
    depot_log = log_text(safe(pipe / "output" / ("depot_build_" + depot + ".log")))
    app_log = log_text(safe(pipe / "output" / ("app_build_" + app + ".log")))
    require(re.findall(r"Successfully finished AppID " + app + r" build \(BuildID (\d+)\)", app_log) == matches,
            "SteamPipe output belongs to another upload")
    ids = re.findall(r"Success! New manifestID (\d+) created", depot_log)
    require(len(ids) == 1, "Missing or ambiguous SteamPipe depot result")
    package = pipe.parent / "steam" / "manifest.json"
    meta = read(package)
    require(str(meta["steamAppId"]) == app and str(meta["windowsDepotId"]) == depot and
            meta["version"] == request["version"], "Wrong Steam package")
    proof = dict(build=build, manifest=ids[0], branch=target, app=app, depot=depot,
                 time=int(safe(pipe / "logs" / name).stat().st_mtime), version=meta["version"],
                 runtime=meta["runtimeBuildId"], run=meta["buildProvenance"]["runId"],
                 digest=hashlib.sha256(package.read_bytes()).hexdigest(), log=name)
    folder = safe(pipe / "receipts" / ("build-" + build))
    folder.mkdir(parents=True, exist_ok=True)
    path = safe(folder / "notes-upload.json")
    if path.exists():
        old = read(path)
        require(all(old.get(k) == v for k, v in proof.items()), "Conflicting saved upload")
        if old.get("source"):
            return
    else:
        atomic(path, proof)
    proof["source"] = snapshot_source(git, safe, meta["buildProvenance"])
    atomic(path, proof)
