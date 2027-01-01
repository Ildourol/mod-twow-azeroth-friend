#!/usr/bin/env python3
"""Reproducible release packager for AzerothFriendNext.

Packages ONLY runtime addon files listed in AzerothFriendNext.toc plus
Bindings.xml, LICENSE (if present in addon dir), and THIRD_PARTY_NOTICES.md.
Never ships AddonDocs/, Tests/, Tools/, or any files outside AzerothFriendNext/.
"""

from __future__ import annotations

import argparse
import hashlib
import zipfile
from pathlib import Path

from validate_addon import ADDON_ROOT, TOC_NAME, check_toc, validate_all

FIXED_ZIP_TIME = (2027, 1, 1, 0, 0, 0)


def build_zip(out_path: Path) -> str:
    validation = validate_all()
    if not validation["ok"]:
        raise RuntimeError(f"Validation failed with {validation['error_count']} error(s)")

    _, toc_entries, meta = check_toc(ADDON_ROOT / TOC_NAME)
    rel_files = [TOC_NAME] + list(toc_entries)
    for extra in ("Bindings.xml", "THIRD_PARTY_NOTICES.md"):
        if (ADDON_ROOT / extra).exists():
            rel_files.append(extra)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    seen = set()
    with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for rel in sorted(rel_files):
            if rel in seen:
                continue
            seen.add(rel)
            src = ADDON_ROOT / rel
            info = zipfile.ZipInfo(filename=f"AzerothFriendNext/{rel}", date_time=FIXED_ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            zf.writestr(info, src.read_bytes())

    digest = hashlib.sha256(out_path.read_bytes()).hexdigest()
    ver = meta.get("Version", "0.0.0")
    print(f"Packaged AzerothFriendNext v{ver}: {len(seen)} files -> {out_path}")
    print(f"SHA256: {digest}")
    return digest


def main() -> int:
    parser = argparse.ArgumentParser(description="Package AzerothFriendNext release ZIP")
    parser.add_argument(
        "--out",
        default=str(ADDON_ROOT / "dist" / "AzerothFriendNext-1.0.0.zip"),
        help="Output ZIP path",
    )
    args = parser.parse_args()
    build_zip(Path(args.out))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
