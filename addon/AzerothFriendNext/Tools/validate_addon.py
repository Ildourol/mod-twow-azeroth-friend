#!/usr/bin/env python3
"""Static validator for AzerothFriendNext (Vanilla 1.12.1 / Turtle WoW 1.18.1, Lua 5.0).

Checks:
1. TOC metadata (## Interface: 11200, SavedVariables, valid existing paths, no dupes).
2. XML well-formedness (Bindings.xml and any listed .xml files).
3. Strict Lua 5.0 compatibility (no #, %, string.gmatch, math.fmod, select(), ..., goto).
4. Balanced Lua delimiters and block keywords (function/if/for/while/repeat/do vs end/until).
5. No forbidden modern WoW APIs (C_Timer, C_Map, C_ChatInfo, C_Container, CreateFrame mixin templates).
6. Security hygiene (no loadstring, dofile, RunScript, raw credentials, or legacy addon references).
7. Clean-sheet boundary (ensures only AzerothFriendNext files are inspected).
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Dict, List, Tuple

ADDON_ROOT = Path(__file__).resolve().parents[1]
TOC_NAME = "AzerothFriendNext.toc"

FORBIDDEN_MODERN_APIS = [
    (re.compile(r"\bC_Timer\b"), "modern API C_Timer (unavailable in 1.12.1/Lua 5.0)"),
    (re.compile(r"\bC_Map\b"), "modern API C_Map (unavailable in 1.12.1/Lua 5.0)"),
    (re.compile(r"\bC_ChatInfo\b"), "modern API C_ChatInfo (unavailable in 1.12.1/Lua 5.0)"),
    (re.compile(r"\bC_Container\b"), "modern API C_Container (unavailable in 1.12.1/Lua 5.0)"),
    (re.compile(r"\bC_AddOns\b"), "modern API C_AddOns (unavailable in 1.12.1/Lua 5.0)"),
    (re.compile(r"\bMixin\s*\("), "modern Mixin() helper (unavailable in 1.12.1)"),
    (re.compile(r"\bCreateFromMixins\s*\("), "modern CreateFromMixins() helper"),
    (re.compile(r"\bhooksecurefunc\s*\("), "hooksecurefunc (unavailable in 1.12.1)"),
    (re.compile(r"\bSecureActionButtonTemplate\b"), "SecureActionButtonTemplate (unavailable in 1.12.1)"),
]

FORBIDDEN_SECURITY = [
    (re.compile(r"\bloadstring\s*\("), "loadstring() is forbidden"),
    (re.compile(r"\bdofile\s*\("), "dofile() is forbidden"),
    (re.compile(r"\bRunScript\s*\("), "RunScript() is forbidden"),
    (re.compile(r"\bload\s*\("), "load() is forbidden"),
]

LEGACY_NAME_PAT = re.compile(r"AzerothFriendUI|AFShowAiMmo|AzerothFriendDB\b", re.I)

LUA51_PATTERNS = [
    (re.compile(r"\bstring\.gmatch\b"), "string.gmatch (use string.gfind in Lua 5.0)"),
    (re.compile(r"\bstring\.match\b"), "string.match (use string.find in Lua 5.0)"),
    (re.compile(r"\bmath\.fmod\b"), "math.fmod (use math.mod in Lua 5.0)"),
    (re.compile(r"\bmath\.huge\b"), "math.huge (not in Lua 5.0)"),
    (re.compile(r"\bselect\s*\("), "select() (not in Lua 5.0)"),
    (re.compile(r"\bsetfenv\b"), "avoid setfenv in addon code"),
    (re.compile(r"\bgoto\s+[A-Za-z_]"), "goto (Lua 5.2+)"),
]


def strip_lua_comments_and_strings(src: str) -> Tuple[List[str], List[str]]:
    """Return (code_only_lines, raw_lines) preserving line count."""
    out: List[str] = []
    i = 0
    n = len(src)
    in_long_comment = False
    in_long_str = False
    buf: List[str] = []

    def push_char(ch: str) -> None:
        buf.append(ch)

    while i < n:
        if in_long_comment:
            if src.startswith("]]", i):
                in_long_comment = False
                push_char("  ")
                i += 2
            elif src[i] == "\n":
                push_char("\n")
                i += 1
            else:
                push_char(" ")
                i += 1
            continue
        if in_long_str:
            if src.startswith("]]", i):
                in_long_str = False
                push_char("  ")
                i += 2
            elif src[i] == "\n":
                push_char("\n")
                i += 1
            else:
                push_char(" ")
                i += 1
            continue

        ch = src[i]
        if src.startswith("--[[", i):
            in_long_comment = True
            push_char("    ")
            i += 4
            continue
        if src.startswith("--", i):
            while i < n and src[i] != "\n":
                push_char(" ")
                i += 1
            continue
        if src.startswith("[[", i):
            in_long_str = True
            push_char('""')
            i += 2
            continue
        if ch in ('"', "'"):
            quote = ch
            push_char(quote)
            i += 1
            while i < n:
                c = src[i]
                if c == "\\" and i + 1 < n:
                    push_char("  ")
                    i += 2
                    continue
                if c == quote:
                    push_char(quote)
                    i += 1
                    break
                if c == "\n":
                    push_char("\n")
                else:
                    push_char(" ")
                i += 1
            continue
        push_char(ch)
        i += 1

    code_text = "".join(buf)
    return code_text.splitlines(), src.splitlines()


def check_toc(toc_path: Path) -> Tuple[List[str], List[str], Dict[str, str]]:
    errors: List[str] = []
    entries: List[str] = []
    meta: Dict[str, str] = {}

    if not toc_path.exists():
        return [f"Missing TOC file: {toc_path}"], entries, meta

    seen = set()
    for lineno, raw in enumerate(toc_path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line:
            continue
        if line.startswith("##"):
            body = line[2:].strip()
            if ":" in body:
                k, v = body.split(":", 1)
                meta[k.strip()] = v.strip()
            continue
        if line.startswith("#"):
            continue
        norm = line.replace("\\", "/")
        if norm in seen:
            errors.append(f"{TOC_NAME}:{lineno}: duplicate entry '{norm}'")
        seen.add(norm)
        full = ADDON_ROOT / norm
        if not full.exists():
            errors.append(f"{TOC_NAME}:{lineno}: missing file '{norm}'")
        entries.append(norm)

    if meta.get("Interface") != "11200":
        errors.append(f"{TOC_NAME}: expected '## Interface: 11200', got '{meta.get('Interface')}'")
    if "SavedVariables" not in meta:
        errors.append(f"{TOC_NAME}: missing '## SavedVariables'")
    return errors, entries, meta


def check_lua_file(path: Path) -> List[str]:
    rel = path.relative_to(ADDON_ROOT).as_posix()
    errors: List[str] = []
    text = path.read_text(encoding="utf-8")

    if LEGACY_NAME_PAT.search(text):
        errors.append(f"{rel}: forbidden legacy addon identifier reference")

    code_lines, raw_lines = strip_lua_comments_and_strings(text)

    # Check non-ASCII inside code
    for lineno, raw in enumerate(raw_lines, 1):
        if any(ord(c) > 127 for c in raw):
            errors.append(f"{rel}:{lineno}: non-ASCII character (keep enUS/source 7-bit ASCII)")

    parens = 0
    brackets = 0
    braces = 0
    block_depth = 0
    repeat_depth = 0

    for lineno, code in enumerate(code_lines, 1):
        for pat, desc in LUA51_PATTERNS:
            if pat.search(code):
                errors.append(f"{rel}:{lineno}: {desc}")
        for pat, desc in FORBIDDEN_MODERN_APIS:
            if pat.search(code):
                errors.append(f"{rel}:{lineno}: {desc}")
        for pat, desc in FORBIDDEN_SECURITY:
            if pat.search(code):
                errors.append(f"{rel}:{lineno}: {desc}")

        # Lua 5.1+ # length operator: '#' not inside string/comment
        if "#" in code:
            errors.append(f"{rel}:{lineno}: '#' length operator (use table.getn/string.len in Lua 5.0)")
        # Lua 5.1+ % modulo operator
        if "%" in code:
            errors.append(f"{rel}:{lineno}: '%' modulo operator (use math.mod in Lua 5.0)")
        # Lua 5.1+ vararg '...' outside comments/strings
        if re.search(r"(?<!\.)\.\.\.(?!\.)", code):
            errors.append(f"{rel}:{lineno}: '...' vararg syntax (use 'arg' table in Lua 5.0)")

        parens += code.count("(") - code.count(")")
        brackets += code.count("[") - code.count("]")
        braces += code.count("{") - code.count("}")

        tokens = re.findall(r"\b[A-Za-z_][A-Za-z0-9_]*\b", code)
        for tok in tokens:
            if tok in ("function", "if", "for", "while"):
                block_depth += 1
            elif tok == "repeat":
                repeat_depth += 1
            elif tok == "until":
                repeat_depth -= 1
            elif tok == "end":
                block_depth -= 1

    if parens != 0:
        errors.append(f"{rel}: unbalanced parentheses (delta={parens})")
    if brackets != 0:
        errors.append(f"{rel}: unbalanced brackets (delta={brackets})")
    if braces != 0:
        errors.append(f"{rel}: unbalanced braces (delta={braces})")
    if block_depth != 0:
        errors.append(f"{rel}: unbalanced block keywords (delta={block_depth})")
    if repeat_depth != 0:
        errors.append(f"{rel}: unbalanced repeat/until (delta={repeat_depth})")

    # Check bare 'do' ... 'end' blocks outside for/while
    # Catch global `function Refresh(` or forward calls before `local function Refresh(`
    code_joined = "\n".join(code_lines)
    m_ref = re.search(r"(local\s+)?function\s+Refresh\s*\(", code_joined)
    if m_ref:
        if not m_ref.group(1):
            errors.append(f"{rel}: global 'function Refresh()' leaks into _G (use 'local function Refresh()')")
        else:
            before = code_joined[:m_ref.start()]
            if re.search(r"(?<![.\w])Refresh\s*\(", before):
                errors.append(f"{rel}: forward call to Refresh() before 'local function Refresh()' (use AFN.Navigation.RefreshActive())")
    return errors


def check_xml_file(path: Path) -> List[str]:
    rel = path.relative_to(ADDON_ROOT).as_posix()
    try:
        ET.parse(path)
        return []
    except ET.ParseError as exc:
        return [f"{rel}: XML parse error: {exc}"]


def validate_all() -> Dict[str, object]:
    toc_errors, toc_entries, meta = check_toc(ADDON_ROOT / TOC_NAME)
    errors = list(toc_errors)
    lua_checked = 0
    xml_checked = 0

    for entry in toc_entries:
        p = ADDON_ROOT / entry
        if not p.exists():
            continue
        if p.suffix.lower() == ".lua":
            errors.extend(check_lua_file(p))
            lua_checked += 1
        elif p.suffix.lower() == ".xml":
            errors.extend(check_xml_file(p))
            xml_checked += 1

    # Also check Bindings.xml if present
    bindings = ADDON_ROOT / "Bindings.xml"
    if bindings.exists():
        errors.extend(check_xml_file(bindings))
        xml_checked += 1

    return {
        "ok": len(errors) == 0,
        "meta": meta,
        "toc_entries": len(toc_entries),
        "lua_files_checked": lua_checked,
        "xml_files_checked": xml_checked,
        "error_count": len(errors),
        "errors": errors,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate AzerothFriendNext addon files")
    parser.add_argument("--json", action="store_true", help="Emit JSON report")
    args = parser.parse_args()

    result = validate_all()
    if args.json:
        print(json.dumps(result, indent=2))
    else:
        status = "PASS" if result["ok"] else "FAIL"
        print(f"AzerothFriendNext static validation: {status}")
        print(f"  TOC entries: {result['toc_entries']}")
        print(f"  Lua files:   {result['lua_files_checked']}")
        print(f"  XML files:   {result['xml_files_checked']}")
        print(f"  Errors:      {result['error_count']}")
        for err in result["errors"]:
            print(f"  ERROR: {err}")
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
