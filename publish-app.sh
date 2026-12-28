#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Build the overlay apps on the feature branch and publish them on main, where
# UV Studio reads them (archive/apps/v<firmware version>/).
#
# Usage:
#   ./publish-app.sh                # build and publish every default app
#   ./publish-app.sh badapple       # build one app (names as compile-app.sh)
#   ./publish-app.sh fm foxhunt     # build several apps
#
# Steps:
#   1. compile-app.sh builds the apps from the committed sources;
#   2. the .app files go into the latest archive/apps/v<version>/;
#   3. the list of what changes on main is shown, to confirm;
#   4. "Update apps" is committed and pushed on the feature branch, then on
#      main, which only takes archive/apps from it.
# main is handled in a temporary worktree: this checkout stays on the feature
# branch. Nothing is committed before the confirmation, and a run that failed
# halfway can simply be started again.
# ---------------------------------------------------------------------------
set -euo pipefail
cd "$(dirname "$0")"

ARCHIVE=archive/apps
BUILD=build/Apps
MESSAGE="Update apps"

die() { echo "❌ $*" >&2; exit 1; }

# Version of an app in a commit (<rev>:<path>) or in the index (:<path>):
# app_header_t.version, 16 bytes at offset 36. Empty when the app is not there.
app_version() {
    { git cat-file blob "$1" 2>/dev/null | head -c 52 | tail -c 16 | LC_ALL=C tr '\0' '\n' | head -n 1; } || true
}

# --- checks: the published apps must match what the branch holds on GitHub ---
BRANCH=$(git branch --show-current)
[[ "$BRANCH" == feature_update_* ]] || die "On '${BRANCH:-no branch}': switch to the feature_update_* branch first."
dirty=$(git status --porcelain -- . ":(exclude)$ARCHIVE")
[ -z "$dirty" ] || die "Commit or stash these changes first:"$'\n'"$dirty"
git fetch -q origin
git merge-base --is-ancestor "origin/$BRANCH" HEAD || die "$BRANCH is behind GitHub: git pull first."
VERSION=$(ls "$ARCHIVE" | grep '^v[0-9]' | sort -t. -k1.2,1n -k2,2n -k3,3n | tail -n 1) || die "No version folder in $ARCHIVE/"
DEST=$ARCHIVE/$VERSION

TMP=$(mktemp -d)
cleanup() {
    git worktree remove --force "$TMP/main" 2>/dev/null || true
    rm -rf "$TMP"
}
trap cleanup EXIT

# --- 1. build ---
touch "$TMP/start"
./compile-app.sh "$@" || die "Build failed: nothing published."

# --- 2. archive the apps just built ---
find "$BUILD" -name '*.app' -newer "$TMP/start" -exec cp -f {} "$DEST/" \;
git add "$ARCHIVE"

# --- 3. what changes on main ---
changes=$(git diff --cached --name-status --no-renames --diff-filter=AM origin/main -- "$ARCHIVE")
if [ -z "$changes" ]; then
    echo "✅ main already has these apps: nothing to publish."
    exit 0
fi
echo
echo "📤 To publish on main:"
while IFS=$'\t' read -r _ file; do
    old=$(app_version "origin/main:$file"); new=$(app_version ":$file")
    note=""; [ "$old" = "$new" ] && note="  ⚠️  same version number"
    printf '   %-40s %s -> %s%s\n' "${file#"$ARCHIVE"/}" "${old:-new}" "$new" "$note"
done <<< "$changes"
echo
answer=""
read -r -p "Publish? [y/N] " answer || true
if [[ "$answer" != [yY]* ]]; then
    git reset -q -- "$ARCHIVE"
    echo "Nothing committed. The new .app files are still in $DEST/."
    exit 1
fi

# --- 4. commit and push: the feature branch, then main ---
git diff --cached --quiet || git commit -q -m "$MESSAGE"
git push -q origin "$BRANCH"

git worktree add -q --detach "$TMP/main" origin/main
git -C "$TMP/main" checkout "$BRANCH" -- "$ARCHIVE"
git -C "$TMP/main" commit -q -m "$MESSAGE"
git -C "$TMP/main" push -q origin HEAD:main

# Bring the local main up to date too, unless it holds commits of its own.
git fetch -q origin main:main 2>/dev/null || echo "note: the local main was left as it is."
echo "🎉 Published on main ($(git rev-parse --short origin/main)). Still on $BRANCH."
