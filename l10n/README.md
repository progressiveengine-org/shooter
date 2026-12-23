# Localization Directory (`l10n/`)

This directory is the **only** location where non-English user-facing translations (UI strings, HUD labels, weapon/equipment display names, and tutorial translations) are stored, while keeping the entire codebase, documentation, commit history, and canonical English strings strictly English-only.

## Rules

1. **English source of truth**: `l10n/ui/en.json` is the canonical English locale and is validated by `tools/check_english_only.py`.
2. **Automatic user locale detection**: Native and web runtimes resolve the user's preferred language via `pe_i18n`, falling back to `en`.
3. **No technical code or documentation here**: Only localized user-facing UI strings and translated guides belong in `l10n/`. All source files, comments, filenames, build scripts, and technical specs outside `l10n/` remain strictly English-only.
