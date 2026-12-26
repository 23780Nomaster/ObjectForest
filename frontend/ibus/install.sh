#!/usr/bin/env bash
# Install the ObjectForest IBus component XML (uses sudo when not root).
# Usage: install.sh [--dry-run] [--output PATH]
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TEMPLATE="$PROJECT_ROOT/frontend/ibus/objectforest.xml.in"
EXEC_PATH="$PROJECT_ROOT/frontend/ibus/main.py"
TARGET="/usr/share/ibus/component/objectforest.xml"

DRY_RUN=false
OUTPUT=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --dry-run) DRY_RUN=true ;;
        --output) OUTPUT="$2"; shift ;;
        *) echo "unknown option: $1" >&2; exit 1 ;;
    esac
    shift
done

render() {
    sed -e "s|@PROJECT_ROOT@|$PROJECT_ROOT|g" \
        -e "s|@EXEC_PATH@|$EXEC_PATH|g" "$TEMPLATE"
}

if [[ -n "$OUTPUT" ]]; then
    render > "$OUTPUT"
    echo "wrote $OUTPUT"
    exit 0
fi

if [[ "$DRY_RUN" == true ]]; then
    echo "would install to $TARGET:"
    render
    exit 0
fi

if [[ "$(id -u)" -eq 0 ]]; then
    render > "$TARGET"
    ibus write-cache
else
    render | sudo tee "$TARGET" > /dev/null
    sudo ibus write-cache
fi
echo "installed $TARGET"
