# Purpose: validate bundled translations against the English key set.
# Entry: run this script with Python 3 from the workspace.
# Inputs: manifest, locale and HUD JSON, C++ HUD fallback table and callers.
# Ownership: the validation process owns parsed locale data.
# Thread: single-threaded build-time check.
# Output: report invalid keys and substitutions to the caller.
"""Check locale structure and format strings. No third-party dependencies."""
import argparse
import json
import re
import unicodedata
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent
MANIFEST = "languages.manifest.json"
BUNDLES = "zh zh-TW en ja ko ru pt-BR es de fr pl tr vi it id ar".split()
TOOL_KEYS = {"color_picker", "port_process_killer", "awake_night_dimmer", "audio_clean_paste"}
LEGACY = re.compile(
    r"tools[\s_-]*3000|t[3]k|y[y]1|yuan[0-9]{9}|"
    r"/v1/(?:env|mod|latest)\b|(?:compare|stats)\.html|signpath\.io", re.I
)
TOKEN = re.compile(r"\{\{[^{}\n]+\}\}|\{[\w.:-]+\}|%(?:\d+\$)?[sdif]|%[A-Z_]+%")
HUD_EXTENSIONS = set("""
    audio.input dimmer.level process.close process.escalate process.graceful process.grace_tree
    common.cancelled confirm.awake.title confirm.awake.body confirm.awake.action
    awake.reason audio.output color.help process.protected process.loading
    process.tree process.empty process.title process.refresh process.end process.end_tree
    viewer.ocr viewer.pin viewer.fit viewer.rotate viewer.info capture.scroll capture.translate
    capture.done capture.pause capture.resume capture.start pin.ghost
    locksmith.title locksmith.refresh locksmith.unlock locksmith.cancel
    tray.search tray.snip tray.clipboard tray.color tray.awake tray.audio tray.cli ribbon.jump ribbon.sync ribbon.search
    tray.open tray.pause tray.resume tray.exit
""".split())
HUD_ERROR = re.compile(
    r"(?i:\[(?:ok|info|warn(?:ing)?|error)\].*|(?:error|err|hresult|win32|errno|status|code|failed|hr)"
    r"[\s:=#-]*(?:0x[\da-f]+|-?\d+)?|0x[\da-f]+|-?\d+|(?:error|err|e|status|rpc_e)_[\w_]+)"
    r"|(?:\w+::)+\w+|[A-Z][A-Z0-9]*_[A-Z0-9_]+|[a-z]\w*(?:\.[a-z]\w*)+"
    r"|AccessDenied|NotFound|InvalidArgument|InvalidInput|NotSupported|InternalError"
)


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "Duplicate JSON member")
    return obj


def read(path, *, original=False):
    obj = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)
    if not original:
        match = LEGACY.search(json.dumps(obj, ensure_ascii=False))
        require(not match, f"{path}: obsolete reference {match}")
    return obj


def leaves(obj, prefix=""):
    require(isinstance(obj, dict) and obj, f"Missing object at {prefix}")
    for name, value in obj.items():
        key = prefix + name
        require(name and "." not in name, f"Ambiguous key {key}")
        if isinstance(value, dict):
            yield from leaves(value, key + ".")
        else:
            require(isinstance(value, str) and value.strip(), f"Invalid string at {key}")
            yield key, value


def placeholders(s):
    return Counter(TOKEN.findall(s))


def lookup(catalogs, aliases, resolved_code, key):
    """catalogs maps bundle names to flat strings. Missing packs need no entry."""
    bundle = aliases.get(resolved_code.replace("_", "-").casefold())
    for name in (bundle, "en"):
        value = catalogs.get(name, {}).get(key)
        if isinstance(value, str) and value.strip():
            return value
    return key


def compare(pack, reference, context, *, original=False):
    diff = pack.keys() ^ reference.keys()
    require(not diff, f"{context}: unmatched keys {sorted(diff)[:6]}")
    for key, value in pack.items():
        expected = placeholders(reference[key])
        if original and key == "general.portableModeDesc":
            # The new portable-mode instructions include the default Windows path.
            expected["%APPDATA%"] += 1
        actual = placeholders(value)
        require(actual == expected, f"{context}/{key}: {actual} != {expected}")


def hud_fallbacks(workspace):
    cpp = (workspace / "libs/ui_d2d/src/HudI18n.cpp").read_text(encoding="utf-8")
    table = re.search(r"\bkFallbackTable\s*=\s*\{\{(.*?)\}\};", cpp, re.S)
    require(table, "Missing kFallbackTable")
    rows = re.findall(r'\{\s*"([\w.]+)"\s*,\s*L"([^"]+)"\s*,\s*L"([^"]+)"\s*\}', table[1])
    english = unique([(key, en) for key, _, en in rows])
    require(len(english) == 135, "Expected 135 canonical HUD keys")
    compare({key: zh for key, zh, _ in rows}, english, "kFallbackTable")
    return english


# Skip comments and unrelated strings. Inspector, snip and tray helpers also
# forward keys to the HUD. The tray passes the key after its wide-string message.
HUD_CALL = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'
    r'\b(?:ShowGlobalToastKey|ShowKey|ResolveHudText|FormatHudText|local|toast|feedback)'
    r'\s*\(|\btray\.warn\s*\(\s*L"(?:\\.|[^"\\])*"\s*,', re.S
)
HUD_ARG = re.compile(r'//[^\n]*|/\*.*?\*/|"((?:\\.|[^"\\])*)"|[(),;]', re.S)


def check_hud_calls(text, path, keys):
    for call in HUD_CALL.finditer(text):
        if call[0].startswith(("/", '"')):
            continue
        # Include both literals of conditional arguments, excluding later
        # arguments such as language overrides and inline fallback labels.
        depth = 0
        for token in HUD_ARG.finditer(text, call.end()):
            if token[0] == ";" or (not depth and token[0] in (",", ")")):
                break
            if token[0] == "(":
                depth += 1
            elif token[0] == ")":
                depth -= 1
            elif token[1] is not None and token[1] not in keys:
                line = text.count("\n", 0, token.start()) + 1
                raise ValueError(f"{path}:{line}: missing HUD key {token[1]!r}")


def check_hud_rtl(value, context):
    require(any(unicodedata.bidirectional(c) == "AL" and c.isalpha() for c in value),
            f"{context}: missing Arabic text")
    depth = 0
    for c in value:
        direction = unicodedata.bidirectional(c)
        if direction in ("RLI", "LRI", "FSI"):
            depth += 1
        elif direction == "PDI":
            depth -= 1
        require(depth >= 0 and direction not in ("LRO", "RLO", "LRE", "RLE", "PDF"),
                f"{context}: invalid bidi controls")
    require(depth == 0, f"{context}: unclosed bidi isolate")
    for token in placeholders(value):
        require(f"\u2068{token}\u2069" in value, f"{context}: isolate RTL substitution")


def check_hud_packs(packs, canonical):
    require(packs.keys() == set(BUNDLES), "HUD files differ from manifest")
    reference = {**canonical, **dict.fromkeys(HUD_EXTENSIONS, "")}
    for code, pack in packs.items():
        require(isinstance(pack, dict), f"hud/{code}: expected object")
        for key, value in pack.items():
            context = f"hud/{code}/{key}"
            require(isinstance(value, str) and value.strip(), f"{context}: expected text")
            visible = "".join(c for c in value if unicodedata.category(c) != "Cf").strip()
            require(any(c.isalpha() for c in visible) and not HUD_ERROR.fullmatch(visible),
                    f"{context}: empty text, key or raw status")
            require(not re.search(r"[{}]", re.sub(r"\{[01]\}", "", value)),
                    f"{context}: invalid placeholder syntax")
            if code == "ar":
                check_hud_rtl(value, context)
        compare(pack, reference, f"hud/{code}")
        require(pack["process.tree"].startswith("\n"), f"hud/{code}: missing tree line break")
    for code, pack in packs.items():
        if code != "en":
            same = sum(pack[k].strip().casefold() == v.strip().casefold()
                       for k, v in packs["en"].items())
            require(same < len(pack) / 2, f"hud/{code}: mostly English")


def verify_hud():
    workspace = ROOT.parents[1]
    canonical = hud_fallbacks(workspace)
    packs = {p.stem: read(p) for p in (ROOT / "hud").glob("*.json")}
    check_hud_packs(packs, canonical)
    for directory in ("apps", "modules", "libs", "ui_host/photo_viewer"):
        for path in (workspace / directory).rglob("*"):
            if path.suffix not in {".h", ".hpp", ".cpp", ".cc", ".inl"}:
                continue
            if {"tests", "test", "third_party"} & set(path.relative_to(workspace).parts):
                continue
            text = path.read_text(encoding="utf-8")
            check_hud_calls(text, path, packs["en"])
    print(f"PASS HUD {len(packs)} x {len(packs['en'])} keys, C++ fallbacks and calls, "
          "substitutions, status codes, translations and Arabic bidi")


def verify(source):
    manifest = read(ROOT / MANIFEST)
    languages = manifest["languages"]
    require(manifest["schemaVersion"] == 1 and manifest["defaultFallback"] == "en-US",
            "Unexpected manifest version or fallback")
    require([row["bundle"] for row in languages] == BUNDLES, "Unexpected bundles or order")
    require({p.stem for p in (ROOT / "locales").glob("*.json")} == set(BUNDLES),
            "Bundle files differ from manifest")
    aliases = {}
    packs = {}
    for i, row in enumerate(languages):
        code = row["bundle"]
        require(row["id"] == i and row["dir"] == ("rtl" if code == "ar" else "ltr"), code)
        for alias in (row["code"], code):
            require(aliases.setdefault(alias.casefold(), code) == code, f"Ambiguous {alias}")
        tree = read(ROOT / "locales" / f"{code}.json")
        pack = packs[code] = dict(leaves(tree))
        issues = tree["hotkeyIssue"]
        require(set(issues) == {"count", "details", "title", "record", "reset", "disable", "retry",
                                "resolved", "internal", "reserved", "shortcut", "possible", "configured", "unknown",
                                "checking", "duplicate"}, f"{code}: hotkey issue messages")
        require(len(pack) == 10569 + len(issues) and row["labelKey"] in pack, f"{code}: count or label")
        require(pack["app.title"] == pack["tray.brandName"] == "Co-op Tools", code)
        require("CoopTools.exe" in pack["general.portableModeDesc"]
                and "portable.flag" in pack["general.portableModeDesc"]
                and "coop-tools-cli.exe" in pack["searchExternal.connectDesc"]
                and ".ctpack" in pack["backup.localExportBtn"]
                and ".ctlang.json" in pack["general.customLangPackToggle"], f"{code}: product names")
        coop = tree["coop"]
        require(set(coop["tools"]) == TOOL_KEYS and len(coop["featured"]) == 15
                and len(coop["toolbar"]) == 36, f"{code}: actions")
        require(len(coop["shell"]) == 77 and all(isinstance(v, str) and v.strip() for v in coop["shell"].values()), f"{code}: shell")
        descriptions = coop["descriptions"]
        require(len(descriptions) == 32 and all(isinstance(v, str) and v.strip()
                for v in descriptions.values()), f"{code}: tool descriptions")
        require("32" in coop["shell"]["toolSearch"], f"{code}: palette scope")
        theme = coop["theme"]
        require(set(theme) == {"palette","mode","clay","blue","light","dark","system",
                               "clay_light","clay_dark","blue_light","blue_dark"}, f"{code}: theme")
        if code in ("zh", "zh-TW"):
            for key, value in coop["toolbar"].items():
                require(re.fullmatch(r"[\u3400-\u9fff]{2}", value), f"{code}: {key} = {value}")

    for code, pack in packs.items():
        compare(pack, packs["en"], code)
    if source:
        require(read(source / MANIFEST, original=True) == manifest, "Source manifest mismatch")
        old_keys = {k: v for k, v in packs["en"].items() if not k.startswith(("coop.", "hotkeyIssue."))}
        require(len(old_keys) == 10394, "Wrong original key count")
        for code in BUNDLES:
            old = dict(leaves(read(source / "locales" / f"{code}.json", original=True)))
            require(old.keys() == old_keys.keys(), f"{code}: source key drift")
            if code == "en":
                compare(old_keys, old, "source", original=True)
        print("PASS source manifest, 16 x 10394 original keys and English format contract")

    key = "coop.theme.light"
    for code, expected in [("zh_CN", "浅色"), ("zh-tw", "淺色"), ("unknown", "Light")]:
        require(lookup(packs, aliases, code, key) == expected, f"Lookup failed for {code}")
    for missing in ({}, {key: " "}, {key: None}):
        require(lookup({"en": packs["en"], "fr": missing}, aliases, "fr-FR", key) == "Light",
                "English fallback failed")
    require(lookup(packs, aliases, "fr", "coop.missing") == "coop.missing", "Key fallback failed")
    verify_hud()
    print(f"PASS {len(packs)} x {len(packs['en'])} leaves, 175 coop, 36 short actions, "
          "placeholders, legacy scan, RTL and fallback")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, help="Optional original i18n directory")
    verify(parser.parse_args().source)
