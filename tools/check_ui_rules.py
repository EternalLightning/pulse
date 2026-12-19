#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Fast source checks for UI code. No git history or compiler required."""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys

# Preserve offsets so diagnostics point to the actual source lines. Match raw
# strings before normal strings, including embedded quotes and comment markers.
NON_CODE = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"(?P<delim>[^\s()\\]{0,16})\(.*?\)(?P=delim)"'
    r'|"(?:\\.|[^"\\\n])*"|(?<!\w)\x27(?:\\.|[^\x27\\\n])*\x27', re.S)
PAINT = re.compile(r'\b(?:Draw|Paint|Render)\w*\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?\{')
BRACE = re.compile(r'[{}]')
BLOCKING = re.compile(
    r'\b(?:CreateFile|GetFileAttributes(?:Ex)?|FindFirstFile(?:Ex)?|FindNextFile|'
    r'SHGetFileInfo|SHGetKnownFolderPath|GetVolumeInformation|GetDiskFreeSpaceEx|'
    r'PathFileExists|ReadFile|WriteFile|Sleep(?:Ex)?|WaitForSingleObject(?:Ex)?|'
    r'WaitForMultipleObjects(?:Ex)?)[AW]?\s*\('
    r'|\b(?:std::filesystem|filesystem|fs)::(?:exists|status|file_size|last_write_time|'
    r'(?:recursive_)?directory_iterator)\s*[({]|\bstd::this_thread::sleep_(?:for|until)\s*\(')
RULES = {
    "color": (r'\b(?:HexColor|D2D1::ColorF|RGB)\s*[(\{]\s*(?:0x[\da-fA-F]{6,8}\b|\d+\s*,\s*\d+\s*,\s*\d+)',
              "use a theme token or a shared palette"),
    "timer": (r'\bSetTimer\s*\([^,;]+,[^,;]+,\s*(?:8|10|15|16|17|33|USER_TIMER_MINIMUM)\s*,',
              "use the frame scheduler for animation"),
    "easing": (r'\b(?:float|double|auto)\s+\w*Ease\w*\s*\([^;{}]*\)[^;{}]*\{',
               "reuse common motion curves"),
    "control": (r'\b(?:void|auto|bool)\s+(?:\w+::)*Draw(?:Button|Toggle|Switch|Dropdown|'
                r'Check[Bb]ox|MenuItem|Scroll[Bb]ar)\s*\([^;{}]*\)[^;{}]*\{',
                "use the Fluent painter/control"),
    "resolution": (r'\b(?:screen|monitor|display|desktop|viewport|window|client|width|height)\w*'
                   r'\s*(?:==|!=)\s*(?:1280|1920|2160|2560|3840|1080|1440|7680)\b',
                   "base layout on available dimensions and DPI"),
}
PATTERNS = {key: re.compile(pattern, re.I) for key, (pattern, _) in RULES.items()}
PROCESS_MATCH = re.compile(
    r'\b(?:process|exe|executable|image|application|host)_?(?:name|path)?\s*(?:==|!=)\s*'
    r'(?:L|u8)?"[^"\\\n]+\.exe"', re.I)


def findings(path: str, source: str):
    code = NON_CODE.sub(lambda m: " " * len(m[0]), source)
    # Only inspect definitions, not Draw/Render calls elsewhere in a worker.
    if BLOCKING.search(code):
        end = 0
        for paint in PAINT.finditer(code):
            if paint.start() < end:
                continue
            # A condition such as if (RenderReady()) has a closing parenthesis
            # belonging to the surrounding statement, outside the candidate.
            signature = paint[0]
            if signature.count("(") != signature.count(")"):
                continue
            depth = 1
            for brace in BRACE.finditer(code, paint.end()):
                depth += 1 if brace[0] == "{" else -1
                if not depth:
                    end = brace.start()
                    break
            for match in BLOCKING.finditer(code, paint.end(), end):
                yield "blocking", match.start(), "move blocking work off the paint path"
    for name, pattern in PATTERNS.items():
        if name == "color" and path in {"ui/FluentTokens.h", "ui/fluent_components.cpp"}:
            continue
        for match in pattern.finditer(code):
            yield name, match.start(), RULES[name][1]
    for match in PROCESS_MATCH.finditer(source):
        if code[match.start()].isalpha():
            yield "process", match.start(), "use capability checks instead of an application name"


def diagnostics(path: str, source: str, allowances: dict):
    counts = Counter()
    for name, pos, advice in findings(path, source):
        counts[name] += 1
        if counts[name] > allowances.get(name, 0):
            line = source.count("\n", 0, pos) + 1
            yield f"src/{path}:{line}: [{name}] {advice}"


def check_string_range(header: str):
    entries = {name: int(value) for name, value in re.findall(
        r"^\s*#define\s+(IDS_\w+)\s+(\d+)\b", header, re.M)}
    limit = entries.get("IDS_LOCALIZATION_LAST")
    if limit is None:
        yield "missing numeric IDS_LOCALIZATION_LAST"
        return
    for name, value in entries.items():
        if value > limit:
            yield f"{name} ({value}) exceeds IDS_LOCALIZATION_LAST ({limit})"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()
    root = args.root / "src"
    limits = json.loads(Path(__file__).with_name("ui_rule_limits.json").read_text(encoding="utf-8"))
    failures = checked = 0
    for message in check_string_range((root / "common/string_ids.h").read_text(encoding="utf-8-sig")):
        print(f"[FAIL] src/common/string_ids.h: {message}", file=sys.stderr)
        failures += 1
    for area in ("ui", "app"):
        if not (root / area).is_dir():
            parser.error(f"missing {root / area}")
        for file in sorted((root / area).rglob("*")):
            if file.suffix not in {".h", ".hpp", ".cpp", ".inl"} or file.name.endswith(("_test.cpp", "selftest_1b2.cpp")):
                continue
            path = file.relative_to(root).as_posix()
            source = file.read_text(encoding="utf-8-sig")
            checked += 1
            lines = source.count("\n")
            if lines > limits.get(path, {}).get("lines", 2000):
                print(f"[REVIEW] src/{path}: {lines} lines; consider extracting a focused module")
            for message in diagnostics(path, source, limits.get(path, {})):
                print("[FAIL]", message, file=sys.stderr)
                failures += 1
    if not failures:
        print(f"[PASS] {checked} UI and app files checked against UI rules")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
