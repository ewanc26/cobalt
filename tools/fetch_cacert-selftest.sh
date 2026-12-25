#!/bin/sh
# Proves what tools/fetch_cacert.sh keeps, reports and refuses, offline: a fake
# curl hands it a made-up source in the shape of curl.se/ca/cacert.pem.
set -u
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
bad=0

cat > "$tmp/curl" <<'F'
#!/bin/sh
while [ $# -gt 1 ]; do [ "$1" = "-o" ] && exec cp "$SRC_PEM" "$2"; shift; done
exit 1
F
chmod +x "$tmp/curl"

# The script's own wanted names, one per line.
sed -n 's/.*n = split("\([^"]*\)", names.*/\1/p' "$here/fetch_cacert.sh" | tr '|' '\n' > "$tmp/names"
total=$(grep -c . "$tmp/names")

# Mozilla's set has over a hundred roots; pad each source like it.
awk 'BEGIN { for (i = 0; i < 60; i++) print "Unwanted " i }' > "$tmp/padding"

source_of() { # name-per-line file -> PEM-shaped source
    while IFS= read -r name; do
        printf '%s\n====\n-----BEGIN CERTIFICATE-----\nbody of %s\n-----END CERTIFICATE-----\n\n' "$name" "$name"
    done < "$1"
}

run() { # source [full]
    SRC_PEM=$1 PATH="$tmp:$PATH" COBALT_CACERT_FULL=${2:-0} COBALT_CACERT_SOURCE=remote \
        sh "$here/fetch_cacert.sh" "$tmp/out.pem" > "$tmp/log" 2>&1
}

check() { # label command...
    label=$1; shift
    if "$@" > /dev/null 2>&1; then echo "ok   selftest: $label"; else echo "FAIL selftest: $label"; bad=$((bad + 1)); fi
}
certs() { [ "$(grep -c -- '-----BEGIN CERTIFICATE-----' "$tmp/out.pem")" -eq "$1" ]; }
not() { ! "$@"; }

check "the wanted names were read from the script" [ "$total" -ge 20 ]

{ cat "$tmp/names" "$tmp/padding"; echo "Somebody Else Root"; } > "$tmp/all"
source_of "$tmp/all" > "$tmp/all.pem"
check "a complete source is accepted" run "$tmp/all.pem"
check "only the wanted roots are kept" certs "$total"
check "an unwanted root is left out" not grep -q "Somebody Else" "$tmp/out.pem"
check "nothing is reported as missing" not grep -q "not in the source" "$tmp/log"

{ grep -v -x -e "GTS Root R2" -e "Baltimore CyberTrust Root" "$tmp/names"; cat "$tmp/padding"; } > "$tmp/short"
source_of "$tmp/short" > "$tmp/short.pem"
check "a source without two wanted roots is still accepted" run "$tmp/short.pem"
check "the others are kept" certs "$((total - 2))"
check "the first missing root is named" grep -q "not in the source.*GTS Root R2" "$tmp/log"
check "the second missing root is named" grep -q "not in the source.*Baltimore CyberTrust Root" "$tmp/log"

# The full set has no filter, so there is nothing to miss.
awk 'BEGIN { for (i = 0; i < 60; i++) print "Root " i }' > "$tmp/many"
source_of "$tmp/many" > "$tmp/many.pem"
check "the full set is kept whole" run "$tmp/many.pem" 1
check "with every certificate" certs 60
check "and reports nothing missing" not grep -q "not in the source" "$tmp/log"

echo "previous bundle" > "$tmp/out.pem"
head -3 "$tmp/names" > "$tmp/few"
source_of "$tmp/few" > "$tmp/few.pem"
check "a truncated source is refused" not run "$tmp/few.pem"
check "and the previous bundle is kept" grep -qx "previous bundle" "$tmp/out.pem"
check "without calling the roots removed" not grep -q "not in the source" "$tmp/log"

# Cut off after enough wanted roots to get past the trimmed count.
head -25 "$tmp/names" > "$tmp/cut"
source_of "$tmp/cut" > "$tmp/cut.pem"
check "a source cut off part-way is refused" not run "$tmp/cut.pem"
check "and the previous bundle is still kept" grep -qx "previous bundle" "$tmp/out.pem"

# Big enough to pass the source count, with too few of the wanted roots.
{ head -3 "$tmp/names"; cat "$tmp/padding"; } > "$tmp/thin"
source_of "$tmp/thin" > "$tmp/thin.pem"
check "a source with too few wanted roots is refused" not run "$tmp/thin.pem"
check "by the count taken after trimming" grep -q "refusing to install a bundle" "$tmp/log"
check "keeping the previous bundle" grep -qx "previous bundle" "$tmp/out.pem"
check "and listing nothing as missing" not grep -q "not in the source" "$tmp/log"

[ "$bad" -eq 0 ] && echo "all fetch_cacert selftests passed" || exit 1
