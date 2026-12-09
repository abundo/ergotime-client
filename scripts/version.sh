#!/bin/sh
# Print the client version.
# A clean checkout of the tag vX.Y.Z, where X.Y.Z is project() VERSION in
# CMakeLists.txt, prints X.Y.Z. Every other build prints X.Y.Z+<git sha1>
# (and .dirty when a tracked file is modified). Untracked files do not count:
# release CI leaves the Qt cache and installer archives in the checkout.
# The client treats a trailing sha as the signal to use ~/.ergotime2-dev.
# ERGOTIME_RELEASE=1 or ERGOTIME_RELEASE=release prints X.Y.Z anyway, so a
# local static build can use ~/.ergotime2 without moving the git tag.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
base=$(sed -n 's/^project(ergotime VERSION \([0-9][0-9.]*\).*/\1/p' "$root/CMakeLists.txt" | head -n 1)
if [ -z "$base" ]; then
  echo "version.sh: set project(ergotime VERSION x.y.z) in CMakeLists.txt" >&2
  exit 1
fi
release=0
case "${ERGOTIME_RELEASE:-}" in
  1|release) release=1 ;;
esac
git() {
  command git -c safe.directory="$root" "$@"
}
if ! git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  if [ "$release" -eq 1 ]; then
    echo "version.sh: ERGOTIME_RELEASE stamps $base (no git checkout)" >&2
    printf '%s\n' "$base"
    exit 0
  fi
  printf '%s+unknown\n' "$base"
  exit 0
fi
sha=$(git -C "$root" rev-parse HEAD)
dirty=0
# --untracked-files=no: a new untracked file is not an edit of this commit.
changes=$(git -C "$root" status --porcelain --untracked-files=no)
if [ -n "$changes" ]; then
  dirty=1
  echo "version.sh: tracked changes:" >&2
  printf '%s\n' "$changes" >&2
fi
exact=0
if [ "${GITHUB_REF:-}" = "refs/tags/v${base}" ]; then
  exact=1
fi
if tag=$(git -C "$root" describe --tags --exact-match HEAD 2>/dev/null); then
  if [ "$tag" = "v${base}" ]; then
    exact=1
  fi
fi
if [ "$release" -eq 1 ]; then
  if [ "$exact" -ne 1 ] || [ "$dirty" -eq 1 ]; then
    echo "version.sh: ERGOTIME_RELEASE stamps $base" >&2
  fi
  printf '%s\n' "$base"
  exit 0
fi
if [ "$exact" -eq 1 ] && [ "$dirty" -eq 0 ]; then
  printf '%s\n' "$base"
  exit 0
fi
if [ "$dirty" -eq 1 ]; then
  printf '%s+%s.dirty\n' "$base" "$sha"
else
  printf '%s+%s\n' "$base" "$sha"
fi
