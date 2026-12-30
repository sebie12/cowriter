#!/usr/bin/env bash
set -euo pipefail

# Clone or update the local BamboUI reference checkout and rebuild docs/bamboui/.
# Usage:
#   ./docs/bamboui/sync.sh            # clone (if missing) & checkout pinned SHA, then index
#   ./docs/bamboui/sync.sh --update   # fetch latest upstream HEAD and re-index

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_URL="https://github.com/Scrakk-Team/bamboui.git"
MANIFEST="$SCRIPT_DIR/manifest.json"
UPDATE=0

if [[ "${1:-}" == "--update" ]]; then
    UPDATE=1
fi

COMMON_GIT_DIR="$(git -C "$SCRIPT_DIR" rev-parse --git-common-dir)"
if [[ "$COMMON_GIT_DIR" != /* ]]; then
    COMMON_GIT_DIR="$(cd "$SCRIPT_DIR/$COMMON_GIT_DIR" && pwd)"
fi
MAIN_ROOT="$(dirname "$COMMON_GIT_DIR")"
VENDOR_DIR="$MAIN_ROOT/vendor/bamboui"

if [[ ! -d "$VENDOR_DIR/.git" ]]; then
    mkdir -p "$(dirname "$VENDOR_DIR")"
    git clone --depth 1 "$REPO_URL" "$VENDOR_DIR"
fi

if ((UPDATE)); then
    git -C "$VENDOR_DIR" fetch --depth 1 origin HEAD
    git -C "$VENDOR_DIR" checkout --detach FETCH_HEAD
elif [[ -f "$MANIFEST" ]]; then
    PINNED_SHA="$(python3 -c "import json; print(json.load(open('$MANIFEST')).get('commit_sha', ''))")"
    CUR_SHA="$(git -C "$VENDOR_DIR" rev-parse HEAD)"
    if [[ -n "$PINNED_SHA" && "$PINNED_SHA" != "unknown" && "$CUR_SHA" != "$PINNED_SHA" ]]; then
        git -C "$VENDOR_DIR" fetch --depth 1 origin "$PINNED_SHA"
        git -C "$VENDOR_DIR" checkout --detach "$PINNED_SHA"
    fi
fi

python3 "$SCRIPT_DIR/index.py" --source "$VENDOR_DIR" --out "$SCRIPT_DIR"
