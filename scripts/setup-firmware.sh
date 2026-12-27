#!/bin/bash
#
# setup-firmware.sh — Prepare a forked genoqs-community/source repo with
# the Octopus firmware correctness patches, then add it as a submodule.
#
# Prerequisites:
#   1. Fork https://github.com/genoqs-community/source on GitHub
#   2. Run this script from the Octopus repo root:
#
#   ./scripts/setup-firmware.sh git@github.com:YOURUSER/source.git
#
# What this does:
#   - Clones your fork and checks out the upstream Octopus base
#   - Applies the three correctness patches from patches/
#   - Commits and pushes to your fork
#   - Adds the fork as a git submodule at firmware/
#
set -e

FORK_URL="${1:-}"
if [ -z "$FORK_URL" ]; then
    echo "Usage: $0 <fork-url>"
    echo "Example: $0 git@github.com:youruser/source.git"
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
PATCH_DIR="$REPO_DIR/patches"
BASE_COMMIT="a90d2b9b34bbe1d3a7672fb9feabc0c0b4a67f1b"

mkdir -p "$REPO_DIR/.tmp"

echo "=== Octopus firmware correctness setup ==="
echo "Fork URL: $FORK_URL"
echo ""

# Clone fork to a repo-local temp dir and restore the upstream base.
TMPDIR=$(mktemp -d "$REPO_DIR/.tmp/firmware-setup.XXXXXX")
echo "Cloning fork to $TMPDIR ..."
git clone "$FORK_URL" "$TMPDIR"
cd "$TMPDIR"
git checkout "$BASE_COMMIT"

# Apply patches
echo ""
echo "Applying patches..."
for patch in "$PATCH_DIR"/*.patch; do
    echo "  $(basename "$patch")"
    git apply --verbose "$patch"
done

# Commit and push
echo ""
echo "Committing patched firmware..."
git add -A
git commit -m "Apply Octopus firmware correctness fixes

- Init_memory.h: NULL guard in PAGE_init() and dimension-based MIR bounds
- Intr_KEY_functions.h: clear MIR using sizeof(MIR)
- Runtime.h, Track.h, key_functions.h: bound Octopus transpose event arrays
"

echo ""
echo "Pushing to fork..."
git push origin HEAD

FORK_COMMIT=$(git rev-parse HEAD)
echo "Fork commit: $FORK_COMMIT"

# Cleanup
cd "$REPO_DIR"
rm -rf "$TMPDIR"

# Add submodule
echo ""
echo "Adding submodule at firmware/ ..."
if [ -d "$REPO_DIR/firmware" ]; then
    echo "Error: firmware/ already exists. Remove it first."
    exit 1
fi
git submodule add "$FORK_URL" firmware
cd firmware
git checkout "$FORK_COMMIT"
cd "$REPO_DIR"
git add firmware .gitmodules

echo ""
echo "=== Done ==="
echo "The firmware submodule is ready at firmware/"
echo "Octopus firmware is inside firmware/OCT_OS/; the host builds Octopus only."
echo ""
echo "Next: commit the submodule reference:"
echo "  git commit -m 'Add firmware submodule (genoqs-community/source fork)'"
