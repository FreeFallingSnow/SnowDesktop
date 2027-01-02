"""Review disconnected definitions and resources without removing anything."""
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET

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
            # Calls with a lambda argument can look like a definition up to its first brace.
            if re.search(r"\[[^]]*\]\s*\(", match[0]):
                continue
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


def icon_sources(review, files, images):
    """Follow maintained artwork to the derivative embedded by the Windows resource script."""
    registered = {}
    for line, text in enumerate(files["src/resources/resource.rc"].splitlines(), 1):
        match = re.fullmatch(r'\s*(IDR_\w+)\s+RCDATA\s+"\.\./(assets/[^"]+)"\s*(?://.*)?',
                             text.replace("\\", "/"))
        if match:
            registered[match[2]] = (match[1], line)
    consumers = {}
    for name, text in files.items():
        if name.startswith("src/") and name not in ("src/resources/resource.h", "src/resources/resource.rc"):
            for token in re.findall(r"\bIDR_\w+\b", text):
                consumers.setdefault(token, name)
    definitions = set(re.findall(r"^\s*#define\s+(IDR_\w+)\s+\d+", files["src/resources/resource.h"], re.M))
    verified, declared = {}, set()

    def check(source, output, declaration, errors):
        if source in declared:
            raise ValueError(f"Duplicate icon source in {declaration}: {source}")
        declared.add(source)
        for path in (source, output):
            if path not in images:
                errors.append(f"缺少文件 {path}")
        resource, line = registered.get(output, (None, None))
        if not resource:
            errors.append(f"未找到 {output} 的 RCDATA 注册")
        elif resource not in definitions or resource not in consumers:
            errors.append(f"未找到 {resource} 的定义或使用方")
        record = dict(declaration=declaration, output=output, resource=resource,
                      resourceLine=line, consumer=consumers.get(resource))
        if errors:
            review.add("image-source-mismatch", source, "，".join(errors), dict(record, errors=errors),
                       identity=output)
        else:
            verified[source] = record

    for folder in ("assets/menu/icons", "assets/quick-navigation/icons"):
        manifest = f"{folder}/sources.json"
        icons = json.loads(Path(manifest).read_text(encoding="utf-8-sig"))["icons"]
        if not isinstance(icons, list) or not icons:
            raise ValueError(f"Missing icon definitions in {manifest}")
        for icon in icons:
            name = icon["file"]
            if not re.fullmatch(r"[\w-]+", name):
                raise ValueError(f"Invalid icon name in {manifest}")
            errors = []
            for ext in ("svg", "png"):
                path = f"{folder}/{name}.{ext}"
                if path in images:
                    data = Path(path).read_bytes()
                    hashes = {hashlib.sha256(data).hexdigest()}
                    if ext == "svg":
                        hashes.add(hashlib.sha256(data.replace(b"\r\n", b"\n")).hexdigest())
                    if icon[ext + "Sha256"] not in hashes:
                        errors.append(f"{ext.upper()} 摘要与清单不符")
            check(f"{folder}/{name}.svg", f"{folder}/{name}.png", manifest, errors)

    # Gallery artwork drops the backplate. Confirm the documented paths themselves are reused.
    gallery = "assets/preview/icons/README.md"
    text = Path(gallery).read_text(encoding="utf-8-sig")
    links = re.findall(r"`([\w-]+\.svg)`, paths from `(assets/settings/icons/[\w-]+\.svg)`", text)
    if text.count("paths from") != len(links):
        raise ValueError(f"Unrecognized SVG source declarations in {gallery}")
    for name, source in links:
        output = "assets/preview/icons/" + name
        errors = []
        if source in images and output in images:
            paths = [Counter(node.attrib["d"] for node in ET.parse(path).iter()
                             if node.tag.split("}")[-1] == "path" and node.get("d"))
                     for path in (source, output)]
            if not paths[0] or paths[0] != paths[1]:
                errors.append("预览图形路径与标注来源不符")
        check(source, output, gallery, errors)
    review.evidence["verifiedIconSources"] = verified
    return declared


def preview_icon_consumers(files):
    """Recover only the names passed to the two WinUI preview URI builders."""
    path = "src/winui/desktop_style_page_presenter.cpp"
    text = files.get(path, "")
    used = {}
    # A glyph fallback does not load an image. Require the SVG consumer as well.
    source = re.search(r"(?ms)^mux::UIElement PreviewAppIcon\(.*?^\}", text)
    if not source or "SvgImageSource" not in source[0] or "hstring(asset)" not in source[0]:
        return used

    def record(name, offset, via):
        image = f"assets/settings/icons/preview-{name}.svg"
        used.setdefault(image, []).append(dict(path=path, line=position(text, offset), via=via))

    uri = r'L"ms-appx:///Assets/Settings/Icons/preview-"\s*\+\s*std::wstring\(%s\)\s*\+\s*L"\.svg"'
    collection = re.search(r"(?ms)^    mux::UIElement PreviewCollection\(.*?^    \}", text)
    if (collection and re.search(uri % r"icons\[i\]\.first", collection[0])
            and "PreviewAppIcon(asset," in collection[0] and "append(PreviewCollection(" in text):
        table = re.search(r"\bicons\s*\{\{(.*?)\}\};", collection[0], re.S)
        if table:
            for item in re.finditer(r'\{\s*L"([\w-]+)"\s*,', table[1]):
                record(item[1], collection.start() + table.start(1) + item.start(), "PreviewCollection")

    apps = re.search(r"(?ms)^    muxc::StackPanel PreviewApps\(.*?^    \}", text)
    if apps and re.search(uri % "name", apps[0]) and "PreviewAppIcon(asset," in apps[0]:
        for call in re.finditer(r"\bapp\(([^,\n]+),", apps[0]):
            for name in re.findall(r'L"([\w-]+)"', call[1]):
                record(name, apps.start() + call.start(), "PreviewApps")
    return used


def language_consumers(files, keys):
    """Resolve specific catalog readers. Do not treat an entire dynamic prefix as referenced."""
    uses = {}

    def record(key, path, text, offset, via):
        if key in keys:
            uses[key] = dict(path=path, line=position(text, offset), via=via)

    for path in ("cmake/targets/Launcher.cmake", "cmake/SnowDesktop.ProcessNames.cmake"):
        text = Path(path).read_text(encoding="utf-8-sig")
        for m in re.finditer(r'^\s*string\(JSON\s+\S+\s+GET\s+"\$\{catalog_json\}"\s+"([\w.]+)"\)', text, re.M):
            record(m[1], path, text, m.start(1), "CMake catalog_json")
        roles = re.search(r"^set\(launcher_role_keys\b([^)]*)\)", text, re.M)
        if roles and re.search(r'foreach\(key IN LISTS launcher_role_keys\)\s*'
                               r'string\(JSON role GET "\$\{catalog_json\}" "\$\{key\}"\)', text):
            for m in re.finditer(r'"([\w.]+)"', roles[1]):
                record(m[1], path, text, roles.start(1) + m.start(1), "launcher_role_keys")

    path = "steam_bridge/src/manager_main.cpp"
    text = files[path]
    loader = files["steam_bridge/src/manager_localization.cpp"]
    if ('key.starts_with("workshop_manager.")' in loader and "byEnglishValue.emplace(englishValue," in loader
            and "byEnglishValue.find(english)" in loader and "localization_.Translate(english, chinese)" in text):
        reverse = {}
        for key, value in keys.items():
            if key.startswith("workshop_manager.") and isinstance(value, str):
                reverse.setdefault(value, []).append(key)
        for m in re.finditer(r'\bT\(\s*"(?:[^"\\]|\\.)*"\s*,\s*("(?:[^"\\]|\\.)*")\s*[,)]', text):
            if "//" in text[text.rfind("\n", 0, m.start()) + 1:m.start()]:
                continue
            try:
                matches = reverse.get(json.loads(m[1]), [])
            except ValueError:
                continue  # C++ escape without a JSON equivalent
            if len(matches) == 1:
                record(matches[0], path, text, m.start(), "ManagerLocalization::Translate")

    path = "src/winui/edge_light_editor.h"
    text = files[path]
    if '"edgeLight." + std::string(name)' in text and 'row.SetText(L(key)' in text:
        exclusions = re.search(r"const bool needsHelp = ([^;]+);", text)
        for m in re.finditer(r'^\s*Number\(\w+,\s*"(\w+)",\s*&EdgeLightSettings::\w+', text, re.M):
            key = "edgeLight." + m[1]
            record(key, path, text, m.start(1), "EdgeLightEditor::Number")
            if (exclusions and 'needsHelp ? L(key + ".description")' in text
                    and key not in re.findall(r'key != "([^"]+)"', exclusions[1])):
                record(key + ".description", path, text, m.start(1), "EdgeLightEditor::Number")

    path = "src/winui/desktop_style_page_presenter.cpp"
    text = files[path]
    presets = re.search(r'\bkPresets\{([^}]+)\};', text)
    if presets and '"settings.desktopStyle." + key' in text and 'L(prefix + ".changes")' in text:
        for m in re.finditer(r'"([\w-]+)"', presets[1]):
            record(f"settings.desktopStyle.{m[1]}.changes", path, text, presets.start(1) + m.start(), "kPresets")

    path = "src/system/panel/system_panel_model.cpp"
    text = files[path]
    # Only accept a finite set when the loop body passes its own variable to localization.
    for loop in re.finditer(r'for\s*\(const auto\*\s+(\w+)\s*:\s*\{([^}]+)\}\)\s*\{([^{}]+)', text):
        lookup = re.search(r'_LW\(\(std::string\("([\w.]+)"\)\s*\+\s*(\w+)\)\.c_str\(\)\)', loop[3])
        if lookup and loop[1] == lookup[2]:
            for suffix in re.findall(r'"([\w-]+)"', loop[2]):
                record(lookup[1] + suffix, path, text, loop.start(), "panel mode loop")
    modes = re.search(r'if\((id!="\w+"(?:&&id!="\w+")*)\)continue;\s*'
                      r'[^;]+;\s*[^;]*"controlCenter\.projection\."\+id', text)
    if modes:
        for mode in re.findall(r'id!="(\w+)"', modes[1]):
            record("controlCenter.projection." + mode, path, text, modes.start(), "projection mode")
    days = re.search(r'for\(int day=1;day<=(\d+);\+\+day\)\s*\{\s*[^;]*'
                     r'key="settings\.calendar\.weekday\."\+std::to_string\(day\)', text)
    if days and int(days[1]) == 7 and "_LW(key.c_str())" in text[days.end():days.end()+300]:
        for day in range(1, 8):
            record(f"settings.calendar.weekday.{day}", path, text, days.start(), "calendar weekday")
    return uses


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
    declared = icon_sources(review, files, set(images))
    previews = preview_icon_consumers(files)
    review.evidence["previewIconConsumers"] = previews
    for path, consumers in previews.items():
        if path not in images:
            review.add("image-reference-missing", path, Path(path).name, consumers)
    for path in sorted(set(images) - declared - previews.keys()):
        if path.lower() not in corpus:
            basename = Path(path).name.lower() in corpus
            review.add("image-indirect" if basename else "image-no-literal", path, Path(path).name,
                       "Check same-name references, directory packaging and dynamically formed paths")
    keys = json.loads(Path("lang/en-US.json").read_text(encoding="utf-8-sig"))
    indirect = language_consumers(files, keys)
    literals = set(re.findall(r'"([\w.-]+)"', "\n".join(files.values())))
    review.evidence["indirectLanguageKeys"] = {k: v for k, v in indirect.items() if k not in literals}
    prefixes = {k for k in literals if k.endswith(".")}
    for key in sorted(keys.keys() - literals - indirect.keys()):
        pieces = key.split(".")
        dynamic = any(".".join(pieces[:i]) + "." in prefixes for i in range(1, len(pieces)))
        review.add("language-dynamic" if dynamic else "language-no-literal", "lang/en-US.json",
                   key, dict(indirectReadersChecked=review.scope["languageConsumers"],
                             dynamicPrefix=dynamic, english=keys[key]))
    review.evidence.update(images=len(images), languageKeys=len(keys), resourceFile=ids)


def check(review):
    inventory = audit(review.args.build_dir)
    review.scope.update(inventory=inventory["scope"], buildTesting=inventory["buildTesting"],
                        iconSources=2, languageConsumers=1, definitionFilter=2)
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
        "Settings sampled through SD_IPC_FIELDS. Icon sources are checked against declared derivatives and resource bindings. WinUI preview icons and known language key builders are resolved separately. Other dynamic names require review."
    ])
