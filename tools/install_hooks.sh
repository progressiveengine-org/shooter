#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
chmod +x "${ROOT}/.githooks/pre-commit" "${ROOT}/.githooks/commit-msg" "${ROOT}/tools/check_english_only.py"
git -C "${ROOT}" config core.hooksPath .githooks
echo "Installed local English-only git hooks (.githooks)."
