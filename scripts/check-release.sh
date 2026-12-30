#!/bin/sh
# Before a release: is everything that it is built from on GitHub?
# Checks the launcher commit (default HEAD) and every GitHub commit in deps.json.
set -eu
cd "$(git rev-parse --show-toplevel)"
commit=$(git rev-parse --verify "${1:-HEAD}^{commit}")
missing=0
check() {
    # Without a login: what everyone sees.
    status=$(curl -s -o /dev/null -w '%{http_code}' "https://api.github.com/repos/$1/commits/$2" || true)
    case $status in
        200) echo "ok       $1 $2" ;;
        404|422) echo "MISSING  $1 $2"; missing=1 ;;
        *) echo "error: no answer about $1 (HTTP $status); try again later" >&2; exit 2 ;;
    esac
}
sources=$(git show "$commit:ps5/release/deps.json" | python3 -c '
import json, re, sys
for source in json.load(sys.stdin)["sources"]:
    match = re.fullmatch(r"https://github.com/([^/]+/[^/]+?)(\.git)?", source["url"])
    if match: print(match[1], source["commit"])')
check dorupopacaliman/ps5-forever "$commit"
while read -r repository revision; do check "$repository" "$revision"; done <<EOF
$sources
EOF
exit "$missing"
