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

# `make cacert` over a good bundle. The console toolchain is only needed for the
# Makefile to load, so an empty rules file stands in for it.
mkdir -p "$tmp/dkp/wut/share" && : > "$tmp/dkp/wut/share/wut_rules"
make_cacert() { # source
    SRC_PEM=$1 PATH="$tmp:$PATH" COBALT_CACERT_SOURCE=remote COBALT_CACERT_FULL=0 make -C "$here/.." cacert \
        DEVKITPRO="$tmp/dkp" DEVKITPPC="$tmp/dkp" CACERT="$tmp/out.pem" > "$tmp/log" 2>&1
}

check "make cacert writes a bundle" make_cacert "$tmp/all.pem"
check "with the wanted roots" certs "$total"
cp "$tmp/out.pem" "$tmp/good.pem"
check "make cacert fails when the download fails" not make_cacert "$tmp/no-such-file"
check "and the previous bundle survives" cmp -s "$tmp/out.pem" "$tmp/good.pem"
check "make cacert fails when the source is refused" not make_cacert "$tmp/few.pem"
check "and the previous bundle still survives" cmp -s "$tmp/out.pem" "$tmp/good.pem"
check "make cacert replaces it once a good source is back" make_cacert "$tmp/short.pem"
check "with the new roots" certs "$((total - 2))"

# The Makefile's own rules around the bundle, run from a scratch directory.
# wut's packaging rule is stood in for by one of the same shape.
printf '%%.wuhb: %%.rpx\n\t@echo packed > $@\n' > "$tmp/dkp/wut/share/wut_rules"
mk() { # directory target...
    dir=$1; shift
    make -C "$dir" -f "$here/../Makefile" TOPDIR="$here/.." \
        DEVKITPRO="$tmp/dkp" DEVKITPPC="$tmp/dkp" "$@" > "$tmp/log" 2>&1
}

# `bundle`, taking the build itself as done.
mkdir -p "$tmp/pkg/build"
ln -s "$here/../Makefile" "$tmp/pkg/Makefile"
: > "$tmp/pkg/app.elf"; : > "$tmp/pkg/app.rpx"
bundle() { # bundle-file
    rm -rf "$tmp/pkg/dist"
    mk "$tmp/pkg" -o all bundle TARGET=app OUTPUT="$tmp/pkg/app" WOLFRAM_LIBS=x OFILES= CACERT="$1"
}
packaged() { [ -f "$tmp/pkg/dist/wiiu/apps/app.wuhb" ]; }
echo wuhb > "$tmp/pkg/app.wuhb"

check "bundle refuses a missing trust store" not bundle "$tmp/nowhere.pem"
check "and packages nothing" not packaged
check "saying why" grep -q "no usable trust store" "$tmp/log"
: > "$tmp/empty.pem"
check "bundle refuses an empty one" not bundle "$tmp/empty.pem"
source_of "$tmp/few" > "$tmp/small.pem"
check "bundle refuses one with too few certificates" not bundle "$tmp/small.pem"
check "bundle accepts a good one" bundle "$tmp/good.pem"
check "and packages the app" packaged
cp "$tmp/good.pem" "$tmp/old.pem"; touch -t 202001010000 "$tmp/old.pem"
check "an old but sound one still packages" bundle "$tmp/old.pem"
# A refusal must not leave an earlier build looking like the new one.
rebundle() { # bundle-file, keeping what is in dist/
    mk "$tmp/pkg" -o all bundle TARGET=app OUTPUT="$tmp/pkg/app" WOLFRAM_LIBS=x OFILES= CACERT="$1"
}
seed="$tmp/pkg/dist/wiiu/apps/app/entropy.bin"
cp "$seed" "$tmp/seed"
check "a refused bundle fails" not rebundle "$tmp/nowhere.pem"
check "leaving no earlier package in dist/" not packaged
check "but moved aside under build/" [ -s "$tmp/pkg/build/app.wuhb.previous" ]
check "and saying so" grep -q "app.wuhb.previous" "$tmp/log"
check "with the entropy seed untouched" cmp -s "$seed" "$tmp/seed"
check "the next good bundle packages again" rebundle "$tmp/good.pem"
check "into dist/" packaged
check "without Wolfram it is refused too" not mk "$tmp/pkg" -o all bundle TARGET=app OUTPUT="$tmp/pkg/app" WOLFRAM_LIBS= OFILES= CACERT="$tmp/good.pem"
check "and again leaves nothing in dist/" not packaged
rebundle "$tmp/good.pem"
check "a build that fails is an error" not mk "$tmp/pkg" -o buildinfo bundle TARGET=app OUTPUT="$tmp/pkg/app" WOLFRAM_LIBS=x OFILES="$tmp/absent.o" CACERT="$tmp/good.pem"
check "with nothing left in dist/ either" not packaged
rebundle "$tmp/good.pem"

# An openssl that writes part of a seed, then fails or, as LibreSSL can after a
# failed write, says it succeeded.
mkdir -p "$tmp/badssl"
# shellcheck disable=SC2016 # the stub expands these, not this script
printf '#!/bin/sh\n: > "$0.ran"\nprintf half\nexit "${SSL_EXIT:-1}"\n' > "$tmp/badssl/openssl"
chmod +x "$tmp/badssl/openssl"
whole_seed() { [ "$(wc -c < "$seed" | tr -d ' ')" = 64 ]; }
mv "$seed" "$tmp/seed.aside"
check "bundle fails when openssl fails" not mk "$tmp/pkg" -o all bundle TARGET=app OUTPUT="$tmp/pkg/app" WOLFRAM_LIBS=x OFILES= CACERT="$tmp/good.pem" PATH="$tmp/badssl:$PATH"
check "because openssl did" [ -f "$tmp/badssl/openssl.ran" ]
check "leaving no entropy seed behind" [ ! -e "$seed" ]
check "nor a package without one" not packaged
check "bundle refuses a short seed openssl calls good" not mk "$tmp/pkg" -o all bundle TARGET=app OUTPUT="$tmp/pkg/app" WOLFRAM_LIBS=x OFILES= CACERT="$tmp/good.pem" PATH="$tmp/badssl:$PATH" SSL_EXIT=0
check "saying why" grep -q "whole entropy seed" "$tmp/log"
check "and installing none" [ ! -e "$seed" ]
check "or a package without one" not packaged
check "the next bundle succeeds" rebundle "$tmp/good.pem"
check "with a whole seed" whole_seed
check "and no temporary seed left" [ -z "$(find "$tmp/pkg/dist" "$tmp/pkg/build" -name 'entropy.bin?*')" ]

# Each bundle writes a new seed, and replaces the old one only with a whole one.
cp "$seed" "$tmp/seed.before"
check "another bundle succeeds" rebundle "$tmp/good.pem"
check "with a new seed" not cmp -s "$seed" "$tmp/seed.before"
check "that is whole" whole_seed
cp "$seed" "$tmp/seed.before"
check "with a seed there, a failing openssl is still an error" not mk "$tmp/pkg" -o all bundle TARGET=app OUTPUT="$tmp/pkg/app" WOLFRAM_LIBS=x OFILES= CACERT="$tmp/good.pem" PATH="$tmp/badssl:$PATH"
check "leaving the old seed as it was" cmp -s "$seed" "$tmp/seed.before"
check "and no package" not packaged

# A bad seed already in dist/ is for its owner to delete: never packaged beside,
# never replaced.
: > "$tmp/seed.empty"
printf half > "$tmp/seed.short"
head -c 65 /dev/zero > "$tmp/seed.long"
for kind in empty short long; do
    rebundle "$tmp/good.pem"
    cp "$tmp/seed.$kind" "$seed"
    check "bundle refuses a seed that is $kind" not rebundle "$tmp/good.pem"
    check "saying which file to delete" grep -q "Delete dist/wiiu/apps/app/entropy.bin" "$tmp/log"
    check "with no package beside the $kind seed" not packaged
    check "and the $kind seed left alone" cmp -s "$seed" "$tmp/seed.$kind"
    mv "$seed" "$tmp/seed.$kind.refused"
done
rebundle "$tmp/good.pem"
chmod 000 "$seed"
# root reads it regardless, so there is nothing to show there.
if [ ! -r "$seed" ]; then
    check "bundle refuses a seed it cannot read" not rebundle "$tmp/good.pem"
    check "with no package beside it either" not packaged
fi
chmod 600 "$seed"
mv "$seed" "$tmp/seed.unreadable"
mkdir "$seed"
check "bundle refuses a directory in the seed's place" not rebundle "$tmp/good.pem"
check "with no package beside it" not packaged
check "and nothing put inside it" [ -z "$(ls -A "$seed")" ]
mv "$seed" "$tmp/seed.directory"
check "once it is deleted, bundle succeeds" rebundle "$tmp/good.pem"
check "with a new whole seed" whole_seed
check "and the package" packaged

# A .wuhb built without the store, newer than the one now being bundled.
echo stale > "$tmp/pkg/app.wuhb"
check "bundle packs again whatever the dates say" bundle "$tmp/old.pem"
check "so the package is not the old one" grep -qx packed "$tmp/pkg/dist/wiiu/apps/app.wuhb"

check "fetching for a plain build with no network is not an error" \
    env SRC_PEM="$tmp/no-such-file" PATH="$tmp:$PATH" COBALT_CACERT_SOURCE=remote \
        make -C "$tmp/pkg" -f "$here/../Makefile" TOPDIR="$here/.." \
        DEVKITPRO="$tmp/dkp" DEVKITPPC="$tmp/dkp" CACERT="$tmp/offline.pem" "$tmp/offline.pem"
check "no bundle is left behind" [ ! -e "$tmp/offline.pem" ]

# Whatever a killed fetch leaves must not be where the packaging looks.
mkdir -p "$tmp/app/romfs" "$tmp/spy"
cat > "$tmp/spy/curl" <<'F'
#!/bin/sh
while [ $# -gt 1 ]; do [ "$1" = "-o" ] && { echo "$2" > "$WHERE"; exec cp "$SRC_PEM" "$2"; }; shift; done
exit 1
F
chmod +x "$tmp/spy/curl"
check "a fetch into romfs/ succeeds" env WHERE="$tmp/where" SRC_PEM="$tmp/all.pem" PATH="$tmp/spy:$PATH" \
    COBALT_CACERT_SOURCE=remote COBALT_CACERT_FULL=0 sh "$here/fetch_cacert.sh" "$tmp/app/romfs/cacert.pem"
check "downloading somewhere outside romfs/" not grep -q "/romfs/[^/]*$" "$tmp/where"
bare_name() {
    (cd "$tmp/app/romfs" && env WHERE="$tmp/where" SRC_PEM="$tmp/all.pem" PATH="$tmp/spy:$PATH" \
        COBALT_CACERT_SOURCE=remote COBALT_CACERT_FULL=0 sh "$here/fetch_cacert.sh" cacert.pem)
}
check "a bare file name from inside romfs/ succeeds" bare_name
check "and still downloads outside it" not grep -q -e "/romfs/[^/]*$" -e "^\./" "$tmp/where"

# cd prints the folder it lands in when CDPATH finds it.
with_cdpath() {
    (cd "$tmp/app" && env CDPATH=. WHERE="$tmp/where" SRC_PEM="$tmp/all.pem" PATH="$tmp/spy:$PATH" \
        COBALT_CACERT_SOURCE=remote COBALT_CACERT_FULL=0 sh "$here/fetch_cacert.sh" romfs/cacert.pem)
}
check "a relative path works with CDPATH set" with_cdpath

# A fetch that dies part-way. The stub signals the script that called it.
mkdir -p "$tmp/die" "$tmp/killed/romfs"
cat > "$tmp/die/curl" <<'F'
#!/bin/sh
while [ "$1" != -o ]; do shift; done
echo partial > "$2"
kill -"$SIG" "$PPID"
F
chmod +x "$tmp/die/curl"
die() { # signal
    env SIG="$1" PATH="$tmp/die:$PATH" COBALT_CACERT_SOURCE=remote \
        sh "$here/fetch_cacert.sh" "$tmp/killed/romfs/cacert.pem" > "$tmp/log" 2>&1
}
stray() { [ -n "$(find "$tmp/killed" "$tmp/killed/romfs" -maxdepth 1 -name '.cacert*' -o -maxdepth 1 -name 'cacert.pem.tmp*')" ]; }
echo "previous bundle" > "$tmp/killed/romfs/cacert.pem"
check "a fetch hung up on fails" not die HUP
check "leaving no temporary file" [ -z "$(find "$tmp/killed" -name '.cacert*')" ]
check "and the previous bundle" grep -qx "previous bundle" "$tmp/killed/romfs/cacert.pem"
for sig in INT TERM; do
    check "a fetch stopped by $sig fails" not die $sig
    check "and leaves no temporary file after $sig" [ -z "$(find "$tmp/killed" -name '.cacert*')" ]
    check "nor touches the bundle on $sig" grep -qx "previous bundle" "$tmp/killed/romfs/cacert.pem"
done
check "a fetch killed outright fails" not die KILL
check "leaving nothing in the root or romfs/" not stray
check "only under build/, which make clean removes" [ -n "$(find "$tmp/killed/build" -name '.cacert*')" ]

# wget keeps the server's date, which would make a new bundle look old to make.
sed 's/exec cp "/exec cp -p "/' "$tmp/spy/curl" > "$tmp/spy/dated" && cat "$tmp/spy/dated" > "$tmp/spy/curl"
touch -t 202001010000 "$tmp/all.pem"; : > "$tmp/ref"; touch -t 202101010000 "$tmp/ref"
check "a download carrying an old date is accepted" env WHERE="$tmp/where" SRC_PEM="$tmp/all.pem" PATH="$tmp/spy:$PATH" \
    COBALT_CACERT_SOURCE=remote COBALT_CACERT_FULL=1 sh "$here/fetch_cacert.sh" "$tmp/dated.pem"
check "and the bundle is dated when it was fetched" [ "$tmp/dated.pem" -nt "$tmp/ref" ]

# The .wuhb is repacked when the trust store is newer than it, and only then.
mkdir -p "$tmp/pkg/build" "$tmp/content"
repack() { # bundle-time
    cp "$tmp/good.pem" "$tmp/content/cacert.pem"; touch -t "$1" "$tmp/content/cacert.pem"
    : > "$tmp/pkg/app.elf"; touch -t 202001010000 "$tmp/pkg/app.elf"
    : > "$tmp/pkg/app.rpx"; touch -t 202001020000 "$tmp/pkg/app.rpx"
    echo stale > "$tmp/pkg/app.wuhb"; touch -t 202001030000 "$tmp/pkg/app.wuhb"
    mk "$tmp/pkg/build" OUTPUT="$tmp/pkg/app" APP_CONTENT="$tmp/content" OFILES= "$tmp/pkg/app.wuhb"
}
check "a newer trust store is accepted by the packaging rule" repack 202001040000
check "and repacks the .wuhb" grep -qx packed "$tmp/pkg/app.wuhb"
check "an older one is accepted too" repack 202001010000
check "and leaves the .wuhb alone" grep -qx stale "$tmp/pkg/app.wuhb"

# A killed fetch cannot clean up after itself.
: > "$tmp/good.pem.tmp.123"; : > "$tmp/good.pem.tmp.123.f"
mk "$tmp/pkg" -n all CACERT="$tmp/good.pem"
check "the build tidies a killed fetch's leftovers first" grep -q "good.pem.tmp" "$tmp/log"
mk "$tmp/pkg" tidy-cacert CACERT="$tmp/good.pem"
check "and they are removed" [ ! -e "$tmp/good.pem.tmp.123" ]
check "including the trimming file" [ ! -e "$tmp/good.pem.tmp.123.f" ]
check "but not the bundle" [ -s "$tmp/good.pem" ]

# A system store has no name labels above its certificates.
awk 'BEGIN { for (i = 0; i < 60; i++) printf "-----BEGIN CERTIFICATE-----\nbody %d\n-----END CERTIFICATE-----\n", i }' > "$tmp/system.pem"
system_store() {
    COBALT_CACERT_SYSTEM_STORE=$1 COBALT_CACERT_SOURCE=system \
        sh "$here/fetch_cacert.sh" "$tmp/out.pem" > "$tmp/log" 2>&1
}
check "a system store is accepted" system_store "$tmp/system.pem"
check "and kept whole" cmp -s "$tmp/out.pem" "$tmp/system.pem"
echo "previous bundle" > "$tmp/out.pem"
check "a named store that is not there is an error" not system_store "$tmp/typo.pem"
check "and no other store takes its place" grep -qx "previous bundle" "$tmp/out.pem"

[ "$bad" -eq 0 ] && echo "all fetch_cacert selftests passed" || exit 1
