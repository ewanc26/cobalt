#!/usr/bin/env bash
# Proves tools/flow-extra.sh fails on each deliberate violation.
set -u
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
bad=0
cd "$tmp" || exit 1
git init -q -b main . && git config user.email t@t && git config user.name t
mkdir src docs && echo a > src/a.c && echo "# c" > CHANGELOG.md && git add -A && git commit -qm "chore: seed"
base=$(git rev-parse HEAD)
echo b > src/a.c && git commit -qam "feat(app): change a thing"
code=$(git rev-parse HEAD)
echo n >> CHANGELOG.md && git commit -qam "docs: changelog"
withlog=$(git rev-parse HEAD)
echo d > docs/d.md && git add -A && git commit -qm "docs: a doc"
withboth=$(git rev-parse HEAD)

expect() { # expect pass|fail label head body
    if PR_BODY=$4 BASE_SHA=$base HEAD_SHA=$3 bash "$here/flow-extra.sh" >/dev/null 2>&1; then got=pass; else got=fail; fi
    [ "$got" = "$1" ] && echo "ok   selftest: $2 ($1)" || { echo "FAIL selftest: $2 wanted $1, got $got"; bad=$((bad + 1)); }
}
expect fail "code with no changelog or docs" "$code" ""
expect fail "changelog but no docs" "$withlog" ""
expect pass "changelog and docs" "$withboth" ""
expect pass "both opted out with a reason" "$code" $'Changelog: none (internal)\nDocs: none (internal)'
expect fail "opt-out without a reason" "$code" $'Changelog: none ()\nDocs: none ()'
# The form AGENTS.md gives, which the shared changelog check reads.
for dash in '—' '--' '-'; do
    expect pass "changelog opt-out with $dash" "$code" "Changelog: none $dash internal"$'\n'"Docs: none (internal)"
done
expect pass "dash form with CRLF line ends" "$code" $'Changelog: none — internal\r\nDocs: none (internal)\r'
expect pass "no spaces round the dash" "$code" $'Changelog: none—internal\nDocs: none (internal)'
expect pass "a reason that starts with a dash" "$code" $'Changelog: none — -Werror only\nDocs: none (internal)'
expect fail "a dash without a reason" "$code" $'Changelog: none —\r\nDocs: none (internal)'
expect fail "two dashes without a reason" "$code" $'Changelog: none --\nDocs: none (internal)'
expect fail "a reason without a dash or brackets" "$code" $'Changelog: none internal\nDocs: none (internal)'
expect fail "the next line is not a reason" "$code" $'Changelog: none —\ninternal\nDocs: none (internal)'
# Docs takes the same forms as Changelog.
for dash in '—' '--' '-'; do
    expect pass "docs opt-out with $dash" "$code" "Changelog: none (internal)"$'\n'"Docs: none $dash internal"
done
expect pass "docs dash form with CRLF line ends" "$code" $'Changelog: none (internal)\r\nDocs: none — internal\r'
expect pass "docs, no spaces round the dash" "$code" $'Changelog: none (internal)\nDocs: none—internal'
expect pass "a docs reason that starts with a dash" "$code" $'Changelog: none (internal)\nDocs: none — -Werror only'
expect fail "a docs dash without a reason" "$code" $'Changelog: none (internal)\nDocs: none —\r'
expect fail "two docs dashes without a reason" "$code" $'Changelog: none (internal)\nDocs: none --'
expect fail "a docs reason without a dash or brackets" "$code" $'Changelog: none (internal)\nDocs: none internal'
expect fail "the line after Docs is not a reason" "$code" $'Changelog: none (internal)\nDocs: none —\ninternal'
[ "$bad" -eq 0 ] && echo "all flow-extra selftests passed" || exit 1
