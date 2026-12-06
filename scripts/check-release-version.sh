#!/bin/sh
# Fail a tag build unless the baked version is exactly the tag (X.Y.Z).
# A '+' suffix is a development build and selects ~/.ergotime2-dev.
set -eu
if [ "$#" -ne 1 ]; then
  echo "usage: check-release-version.sh VERSION.cpp" >&2
  exit 1
fi
file=$1
ref=${GITHUB_REF:-}
case "$ref" in
  refs/tags/v*) ;;
  *)
    echo "check-release-version.sh: GITHUB_REF is not a v* tag ($ref)" >&2
    exit 1
    ;;
esac
want=${ref#refs/tags/v}
got=$(sed -n 's/^const char version\[\] = "\(.*\)";/\1/p' "$file")
if [ "$got" != "$want" ]; then
  echo "check-release-version.sh: $file has '$got', tag is $want" >&2
  git status --porcelain >&2 || true
  exit 1
fi
echo "release version $got"
