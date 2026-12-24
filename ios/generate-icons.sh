#!/usr/bin/env bash
# ============================================================================
# SpeedyNote iOS App Icon Generator
# ============================================================================
# Renders resources/icons/mainicon.svg into the single 1024x1024 PNG used by
# the Asset Catalog.  Modern iOS (14+) auto-generates all other sizes from
# this single universal icon.  Uses rsvg-convert (brew install librsvg).
#
# Usage:
#   cd <SpeedyNote root>
#   ./ios/generate-icons.sh
# ============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
SVG="${PROJECT_ROOT}/resources/icons/mainicon.svg"
OUTDIR="${SCRIPT_DIR}/Assets.xcassets/AppIcon.appiconset"

if [ ! -f "${SVG}" ]; then
    echo "ERROR: SVG not found at ${SVG}"
    exit 1
fi

mkdir -p "${OUTDIR}"

# A pre-rendered 1024x1024 icon is committed to the repo. Reuse it whenever
# available so runners without librsvg (e.g. Intel macOS runners, where
# Homebrew no longer ships bottles) do not have to compile rust/llvm just to
# render one PNG. Only fall back to rsvg-convert if the committed icon is
# missing (e.g. after intentionally refreshing it from mainicon.svg).
if [ -s "${OUTDIR}/icon-1024.png" ]; then
    echo "=== Reusing committed iPad app icon ==="
    echo "  ${OUTDIR}/icon-1024.png  (1024x1024)"
else
    if ! command -v rsvg-convert &>/dev/null; then
        echo "ERROR: rsvg-convert not found. Install with: brew install librsvg"
        exit 1
    fi
    echo "=== Generating iPad app icon from mainicon.svg ==="
    echo "  icon-1024.png  (1024x1024)"
    rsvg-convert -w 1024 -h 1024 "${SVG}" -o "${OUTDIR}/icon-1024.png"
fi

XCASSETS_DIR="${SCRIPT_DIR}/Assets.xcassets"

cat > "${XCASSETS_DIR}/Contents.json" <<'JSON'
{
  "info" : {
    "author" : "xcode",
    "version" : 1
  }
}
JSON

cat > "${OUTDIR}/Contents.json" <<'JSON'
{
  "images" : [
    {
      "filename" : "icon-1024.png",
      "idiom" : "universal",
      "platform" : "ios",
      "size" : "1024x1024"
    }
  ],
  "info" : {
    "author" : "xcode",
    "version" : 1
  }
}
JSON

echo ""
echo "=== Done — icon and asset catalog written to ${XCASSETS_DIR} ==="
