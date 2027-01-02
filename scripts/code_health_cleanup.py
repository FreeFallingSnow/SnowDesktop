"""Review disconnected definitions and resources without removing anything."""
from collections import Counter
import json
from pathlib import Path
import re

from code_health import sources
from code_health_inventory import ROOTS
from code_health_sources import audit, worktree


def position(text, offset):
    return text.count("\n", 0, offset) + 1


def reflected(text):
    for m in re.finditer(r"SD_IPC_FIELDS\(\s*([\w:]+)\s*,([^)]*)\)", text):
        for field in re.finditer(r"\bv\.(\w+)", m[2]):
            yield m[1], field[1], position(text, m.start(2) + field.start())


def code_candidates(review, files):
    counts = Counter()
    for text in files.values():
        counts.update(re.findall(r"[A-Za-z_]\w*", text))
    # Keep the test conservative: even a name appearing in a string can be a registration.
    functions = re.compile(r"^[ \t]*(?:static\s+)?[\w:<>,*& \t]+\s+((?:\w+::)*(\w+))"
                           r"\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept\s*)?\{", re.M)
    members = re.compile(r"^[ \t]+[\w:<>,*& \t]+\s+(\w+_)\s*(?:[={][^;]*)?;", re.M)
    for path, text in files.items():
        if path.startswith("tests/"):
            continue
        for match in functions.finditer(text):
            name = match[2]
            if counts[name] == 1 and name not in ("main", "wmain", "wWinMain", "DllMain"):
                review.add("single-function", path, match[1], "Only identifier occurrence in scanned sources",
                           position(text, match.start()))
        for match in members.finditer(text):
            if counts[match[1]] == 1:
                review.add("single-state", path, match[1], match[0].strip(), position(text, match.start()))
        for match in re.finditer(r"^[ \t]*#\s*if\s+0\s*(?://[^\n]*)?$|"
                                 r"^[ \t]*if\s*(?:constexpr\s*)?\(\s*(?:false|0)\s*\)", text, re.M):
            review.add("disabled-branch", path, match[0].strip(), text[match.end():].strip()[:120],
                       position(text, match.start()), identity=text[match.end():].strip()[:100])
    ipc = "src/settings/settings_ipc_values.h"
    for owner, name, line in reflected(files[ipc]):
        if counts[name] <= 3:
            review.add("sparse-setting", ipc, f"{owner}.{name}", f"{counts[name]} identifier occurrences", line)
    return counts


def resources(review, files, counts):
    ids = "src/resources/resource.h"
    rc = "\n".join(t for p, t in files.items() if p.endswith(".rc"))
    mapped = Counter(re.findall(r"\bID[A-Z]?_\w+", rc))
    for match in re.finditer(r"^#define\s+(ID[A-Z]?_\w+)\s+(\d+)", files[ids], re.M):
        name = match[1]
        if counts[name] <= mapped[name] + 1 or not mapped[name]:
            review.add("resource-id", ids, name, dict(id=match[2], resourceReferences=mapped[name],
                       otherReferences=counts[name] - mapped[name] - 1), position(files[ids], match.start()))
    packing = "\n".join(Path(p).read_text(encoding="utf-8-sig", errors="replace")
                        for p in worktree("CMakeLists.txt", "cmake/*.cmake", "scripts/*.ps1")
                        if Path(p).is_file())
    corpus = ("\n".join(files.values()) + "\n" + packing).replace("\\", "/").lower()
    images = [p for p in worktree("assets") if Path(p).suffix.lower() in
              (".png", ".jpg", ".ico", ".svg", ".webp", ".bmp", ".jpeg") and Path(p).is_file()]
    for path in sorted(images):
        if path.lower() not in corpus:
            basename = Path(path).name.lower() in corpus
            review.add("image-indirect" if basename else "image-no-literal", path, Path(path).name,
                       "Check same-name references, directory packaging and dynamically formed paths")
    keys = json.loads(Path("lang/en-US.json").read_text(encoding="utf-8-sig"))
    literals = set(re.findall(r'"([\w.-]+)"', "\n".join(files.values())))
    prefixes = {k for k in literals if k.endswith(".")}
    for key in sorted(keys.keys() - literals):
        pieces = key.split(".")
        dynamic = any(".".join(pieces[:i]) + "." in prefixes for i in range(1, len(pieces)))
        review.add("language-dynamic" if dynamic else "language-no-literal", "lang/en-US.json",
                   key, "Check composed keys, generated catalogs and external consumers")
    review.evidence.update(images=len(images), languageKeys=len(keys), resourceFile=ids)


def check(review):
    inventory = audit(review.args.build_dir)
    review.scope.update(inventory=inventory["scope"], buildTesting=inventory["buildTesting"])
    review.evidence["sources"] = inventory
    for key in ("unlisted", "headersWithoutPath", "missingFiles"):
        for path in inventory[key]:
            review.add(key, path, path, inventory["headersWithoutPath"].get(path, []))
    files = sources(*ROOTS, "tests")
    counts = code_candidates(review, files)
    resources(review, files, counts)
    review.limits.extend([
        "Text candidates only. Overloads, declarations, callbacks, external exports, macros, tests and strings affect counts.",
        "Check conditional compilation, generated headers, API compatibility, dynamic keys and packaging before removal.",
        "Settings sampled through SD_IPC_FIELDS. Assets and English keys are searched for literals, not loaded."
    ])
