#!/bin/bash
# tools/next-version.sh -- prints the next release version (X.Y.Z) from the commits since the last vX.Y.Z tag.
# Conventional commit subjects pick the step: "type!:" or a "BREAKING CHANGE" footer -> major, "feat:" -> minor,
# anything else -> patch. With no tag yet the first release is 0.1.0.
set -e
last=$(git describe --tags --abbrev=0 --match 'v[0-9]*.[0-9]*.[0-9]*' 2> /dev/null || true)
if [ -z "$last" ]; then
	echo 0.1.0
	exit 0
fi
IFS=. read -r major minor patch <<< "${last#v}"
log=$(git log --format='%s%n%b' "$last..HEAD")
if grep -qE '^[a-z]+(\([^)]*\))?!:|^BREAKING[ -]CHANGE' <<< "$log"; then
	echo "$((major + 1)).0.0"
elif grep -qE '^feat(\([^)]*\))?:' <<< "$log"; then
	echo "$major.$((minor + 1)).0"
else
	echo "$major.$minor.$((patch + 1))"
fi
