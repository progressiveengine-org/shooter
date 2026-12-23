#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Strict positive-allowlist English-only checker for Shooter.

Instead of blocklisting specific scripts (e.g. Cyrillic or CJK), this validator
enforces a positive allowlist: every Unicode letter (category starting with 'L')
in checked files, filenames, commit messages, and PR metadata MUST belong to the
English Latin alphabet (A-Z, a-z), optionally with standard Latin diacritics
for proper names and bibliographic citations.

File paths must be strictly printable ASCII (no diacritics, no non-Latin chars).
Localized UI strings and translated tutorials under `l10n/` (except `l10n/README.md`
and `l10n/ui/en.json`) are intentionally excluded from the English-only content gate.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import unicodedata
from pathlib import Path
from typing import Iterable, List

# Non-decomposing standard European Latin letters permitted in proper names/citations.
EXTRA_LATIN_LETTERS = frozenset("ÆæŒœØøŁłĐđÞþÐðßẞ")

# Paths excluded from content check (localized user-facing strings & tutorials only).
EXCLUDED_CONTENT_PREFIXES = (
    "l10n/",
    "external/",
)
# Specific canonical English files inside l10n/ that MUST remain English-only.
FORCE_CHECK_PATHS = frozenset({
    "l10n/README.md",
    "l10n/ui/en.json",
})

BINARY_EXTENSIONS = frozenset({
    ".png", ".jpg", ".jpeg", ".webp", ".gif", ".ico", ".bmp", ".tiff",
    ".woff", ".woff2", ".ttf", ".otf",
    ".gz", ".xz", ".bz2", ".zst", ".zip", ".7z", ".tar",
    ".wasm", ".o", ".a", ".so", ".dll", ".dylib", ".exe",
    ".pdf", ".bin", ".glb", ".gltf", ".wav", ".ogg", ".mp3", ".flac",
})


def is_ascii_english_letter(ch: str) -> bool:
    code = ord(ch)
    return (65 <= code <= 90) or (97 <= code <= 122)


def is_allowed_letter(ch: str, allow_latin_diacritics: bool = True) -> bool:
    """Return True iff `ch` is an allowed English/Latin letter by positive allowlist."""
    if is_ascii_english_letter(ch):
        return True
    if not allow_latin_diacritics:
        return False
    if ch in EXTRA_LATIN_LETTERS:
        return True
    # Positive allowlist check: Unicode NFKD decomposition must yield an ASCII
    # English base letter followed strictly by combining diacritical marks (Mn).
    decomposed = unicodedata.normalize("NFKD", ch)
    if len(decomposed) >= 2 and is_ascii_english_letter(decomposed[0]):
        if all(unicodedata.category(c) == "Mn" for c in decomposed[1:]):
            # Confirm the character itself is formally in the Latin script.
            name = unicodedata.name(ch, "")
            if name.startswith("LATIN "):
                return True
    return False


def check_text(
    text: str,
    label: str,
    *,
    allow_latin_diacritics: bool = True,
    max_errors: int = 20,
) -> List[str]:
    """Validate every Unicode letter in `text` against the positive Latin allowlist."""
    errors: List[str] = []
    for line_no, line in enumerate(text.splitlines(), start=1):
        for col_no, ch in enumerate(line, start=1):
            cat = unicodedata.category(ch)
            if cat.startswith("L"):
                if not is_allowed_letter(ch, allow_latin_diacritics=allow_latin_diacritics):
                    uname = unicodedata.name(ch, "UNKNOWN")
                    snippet = line.strip()[:100]
                    errors.append(
                        f"{label}:{line_no}:{col_no}: disallowed letter U+{ord(ch):04X} "
                        f"({uname}) in: {snippet!r}"
                    )
                    if len(errors) >= max_errors:
                        errors.append(f"{label}: ... truncated after {max_errors} errors")
                        return errors
    return errors


def check_path_ascii(rel_path: str) -> List[str]:
    """Ensure repository file paths contain only printable ASCII characters."""
    errors: List[str] = []
    for idx, ch in enumerate(rel_path, start=1):
        if not (32 <= ord(ch) <= 126):
            uname = unicodedata.name(ch, "UNKNOWN")
            errors.append(
                f"PATH:{rel_path}: col {idx}: non-ASCII character U+{ord(ch):04X} ({uname})"
            )
    return errors


def is_probably_binary(path: Path) -> bool:
    if path.suffix.lower() in BINARY_EXTENSIONS:
        return True
    try:
        with path.open("rb") as fh:
            chunk = fh.read(4096)
        return b"\x00" in chunk
    except OSError:
        return True


def should_check_content(rel_path: str) -> bool:
    norm = rel_path.replace("\\", "/")
    if norm in FORCE_CHECK_PATHS:
        return True
    for prefix in EXCLUDED_CONTENT_PREFIXES:
        if norm.startswith(prefix):
            return False
    return True


def git_tracked_files(repo_root: Path) -> List[str]:
    out = subprocess.check_output(
        ["git", "ls-files", "-z"],
        cwd=str(repo_root),
    )
    return [p for p in out.decode("utf-8", errors="replace").split("\x00") if p]


def git_staged_files(repo_root: Path) -> List[str]:
    out = subprocess.check_output(
        ["git", "diff", "--cached", "--name-only", "--diff-filter=ACM", "-z"],
        cwd=str(repo_root),
    )
    return [p for p in out.decode("utf-8", errors="replace").split("\x00") if p]


def check_files(repo_root: Path, rel_paths: Iterable[str], strict_ascii: bool = False) -> List[str]:
    errors: List[str] = []
    for rel in rel_paths:
        if rel.startswith("external/"):
            continue
        errors.extend(check_path_ascii(rel))
        if not should_check_content(rel):
            continue
        full = repo_root / rel
        if not full.is_file() or full.is_symlink():
            continue
        if is_probably_binary(full):
            continue
        try:
            content = full.read_text(encoding="utf-8")
        except UnicodeDecodeError as exc:
            errors.append(f"{rel}: invalid UTF-8 encoding ({exc})")
            continue
        errors.extend(
            check_text(
                content,
                rel,
                allow_latin_diacritics=not strict_ascii,
            )
        )
    return errors


def check_commit_range(repo_root: Path, rev_range: str, strict_ascii: bool = False) -> List[str]:
    errors: List[str] = []
    commits = subprocess.check_output(
        ["git", "rev-list", rev_range],
        cwd=str(repo_root),
        text=True,
    ).splitlines()
    for sha in commits:
        msg = subprocess.check_output(
            ["git", "show", "-s", "--format=%B", sha],
            cwd=str(repo_root),
            text=True,
        )
        errors.extend(
            check_text(
                msg,
                f"commit:{sha[:12]}",
                allow_latin_diacritics=not strict_ascii,
            )
        )
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Enforce English-only policy via Latin allowlist.")
    parser.add_argument("--repo-root", default=".", help="Repository root directory")
    parser.add_argument("--all", action="store_true", help="Check all git-tracked files")
    parser.add_argument("--staged", action="store_true", help="Check staged files (pre-commit)")
    parser.add_argument("--commit-msg-file", help="Check commit message file (commit-msg hook)")
    parser.add_argument("--commit-range", help="Check commit messages in git rev-range (e.g. HEAD~5..HEAD)")
    parser.add_argument("--text-env", help="Check text from an environment variable (e.g. PR title/body)")
    parser.add_argument("--strict-ascii", action="store_true", help="Disallow Latin diacritics too")
    parser.add_argument("files", nargs="*", help="Explicit relative file paths to check")
    args = parser.parse_args()

    repo_root = Path(args.repo_root).resolve()
    errors: List[str] = []

    if args.all:
        errors.extend(check_files(repo_root, git_tracked_files(repo_root), args.strict_ascii))
    if args.staged:
        errors.extend(check_files(repo_root, git_staged_files(repo_root), args.strict_ascii))
    if args.files:
        errors.extend(check_files(repo_root, args.files, args.strict_ascii))
    if args.commit_msg_file:
        msg_path = Path(args.commit_msg_file)
        raw = msg_path.read_text(encoding="utf-8")
        # Strip git comment lines starting with '#'
        cleaned = "\n".join(ln for ln in raw.splitlines() if not ln.startswith("#"))
        errors.extend(
            check_text(
                cleaned,
                f"commit-msg:{msg_path.name}",
                allow_latin_diacritics=not args.strict_ascii,
            )
        )
    if args.commit_range:
        errors.extend(check_commit_range(repo_root, args.commit_range, args.strict_ascii))
    if args.text_env:
        val = os.environ.get(args.text_env, "")
        errors.extend(
            check_text(
                val,
                f"env:{args.text_env}",
                allow_latin_diacritics=not args.strict_ascii,
            )
        )

    if errors:
        print("ENGLISH-ONLY POLICY VIOLATION DETECTED:", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print("English-only check passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
