#!/bin/sh
#
# Fetch the CA trust store Cobalt ships in its romfs.
#
# Why this exists
# ---------------
# devkitPro's wiiu-curl is built against mbedTLS, and the Wii U has no system
# certificate store for it to fall back on. Without an explicit CURLOPT_CAINFO
# every HTTPS request fails verification, which means no XRPC at all — this is
# the first thing that blocks AGENTS.md §12's step 2. Wolfram exposes the knob
# as wf_xrpc_client_set_ca_bundle(); this script provides the file it points at.
#
# The bundle is deliberately NOT committed. It expires, it is large, and a stale
# copy fails in a way that looks like a network bug rather than an out-of-date
# trust store. Fetch it at build time instead (the Makefile does this for you)
# and re-run this script when certificates start being rejected.
#
# Usage:
#   tools/fetch_cacert.sh [output-path]
#
# Environment:
#   COBALT_CACERT_SOURCE=system   Copy the build machine's own trust store
#                                 instead of downloading. Useful offline, but
#                                 note it inherits whatever that machine trusts,
#                                 including any corporate/proxy MITM roots — do
#                                 not ship a bundle built this way. The store is
#                                 kept whole: trimming needs curl.se's labels.
#   COBALT_CACERT_SYSTEM_STORE=path  With the above (ignored without it), copy
#                                 this file and no other. Like any source it
#                                 must hold at least 50 certificates.
#
set -eu

OUT="${1:-romfs/cacert.pem}"
URL="https://curl.se/ca/cacert.pem"

# The Mozilla set is a little over 100 certificates; anything far below that is
# a truncated download or an error page that happened to save successfully.
# The trimmed bundle below keeps only the roots the AT Protocol network actually
# chains to (a few dozen), so a checked bundle only needs MIN_CHECK_CERTS.
MIN_CERTS=50
MIN_CHECK_CERTS=20

# How old a checked bundle may be before a caller refuses it. The Mozilla set
# expires, and a stale trust store fails on a console the same way a network
# outage does (AGENTS.md §13). tools/publish.sh always fetches before a release
# and runs --check, with this age limit, on the bundle after building.
MAX_CA_AGE_DAYS="${MAX_CA_AGE_DAYS:-30}"

# `tools/fetch_cacert.sh --check [path]` validates an existing bundle without
# fetching: present and non-empty, at least MIN_CHECK_CERTS certificates, and
# no older than MAX_CA_AGE_DAYS. Exit 0 if publishable, 1 otherwise, so a
# release gate can hard-fail on a stale or missing store.
if [ "${1:-}" = "--check" ]; then
   FILE="${2:-romfs/cacert.pem}"
   if [ ! -s "$FILE" ]; then
      echo "fetch_cacert: $FILE is missing or empty" >&2
      exit 1
   fi
   count=$(grep -c -- '-----BEGIN CERTIFICATE-----' "$FILE" || true)
   if [ "${count:-0}" -lt "$MIN_CHECK_CERTS" ]; then
      echo "fetch_cacert: $FILE has only ${count:-0} certificates" >&2
      exit 1
   fi
   if [ -n "$(find "$FILE" -mtime +"$MAX_CA_AGE_DAYS")" ]; then
      echo "fetch_cacert: $FILE is older than ${MAX_CA_AGE_DAYS} days; re-fetch it" >&2
      exit 1
   fi
   echo "fetch_cacert: $FILE passes ($count certificates)" >&2
   exit 0
fi

# romfs/ is packaged whole, so work outside it, in the build/ that `make clean`
# removes: a fetch killed outright cannot clean up after itself.
mkdir -p "$(dirname "$OUT")"
work=$(CDPATH='' cd "$(dirname "$OUT")" && pwd)
if [ "$(basename "$work")" = romfs ]; then
   work="$(dirname "$work")/build"
   mkdir -p "$work"
fi
TMP="$work/.$(basename "$OUT").tmp.$$"
cleanup() { rm -f "$TMP" "$TMP.f" "$TMP.m"; }
trap cleanup EXIT
# Exit on a signal, so the line above runs: dash skips it otherwise.
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

fetch_system() {
   # A named store is the only one tried: falling back would bundle roots the
   # caller did not choose.
   if [ -n "${COBALT_CACERT_SYSTEM_STORE:-}" ]; then
      echo "fetch_cacert: copying $COBALT_CACERT_SYSTEM_STORE" >&2
      cat "$COBALT_CACERT_SYSTEM_STORE" > "$TMP"
      return
   fi
   for candidate in \
      /etc/ssl/certs/ca-certificates.crt \
      /etc/pki/tls/certs/ca-bundle.crt \
      /etc/ssl/cert.pem \
      /usr/local/etc/openssl/cert.pem
   do
      if [ -r "$candidate" ]; then
         echo "fetch_cacert: copying $candidate" >&2
         cat "$candidate" > "$TMP"
         return 0
      fi
   done
   echo "fetch_cacert: no system trust store found" >&2
   return 1
}

fetch_remote() {
   if command -v curl >/dev/null 2>&1; then
      echo "fetch_cacert: downloading $URL" >&2
      curl -fsS --retry 3 --connect-timeout 15 --retry-max-time 60 --max-time 120 --proto '=https' --tlsv1.2 -o "$TMP" "$URL"
   elif command -v wget >/dev/null 2>&1; then
      echo "fetch_cacert: downloading $URL" >&2
      wget -q --https-only -O "$TMP" "$URL"
   else
      echo "fetch_cacert: neither curl nor wget is available" >&2
      return 1
   fi
}

if [ "${COBALT_CACERT_SOURCE:-remote}" = "system" ]; then
   fetch_system
else
   if ! fetch_remote; then
      echo "fetch_cacert: download failed." >&2
      echo "  Retry with network access, or re-run with" >&2
      echo "  COBALT_CACERT_SOURCE=system to use this machine's own store" >&2
      echo "  (local builds only: a release always downloads)." >&2
      exit 1
   fi
fi

# Count the source before trimming it: a badly cut-off one can still hold enough
# wanted roots to pass the smaller count below. A cut after this many gets by.
count=$(grep -c -- '-----BEGIN CERTIFICATE-----' "$TMP" || true)
if [ "${count:-0}" -lt "$MIN_CERTS" ]; then
   echo "fetch_cacert: refusing a source with only ${count:-0} certificates" >&2
   exit 1
fi
MISSING=""

# Trim to the roots the AT Protocol network actually chains to.
#
# libcurl's mbedTLS backend re-parses the whole CA file on every new
# connection, and a Wii U's PowerPC cores take on the order of a second to chew
# through the ~120-certificate Mozilla set. That cost was paid on every XRPC
# call and every avatar fetch, so the app felt frozen. The roots below cover
# Let's Encrypt, DigiCert, Amazon, Google, GlobalSign, Sectigo, Cloudflare's and
# the other common issuers; COBALT_CACERT_FULL=1 keeps the complete set for a
# PDS on something exotic.
if [ "${COBALT_CACERT_FULL:-0}" != "1" ] && [ "${COBALT_CACERT_SOURCE:-remote}" != "system" ]; then
   FILTERED="${TMP}.f"
   MISSING="${TMP}.m"
   awk -v missing="$MISSING" '
      BEGIN {
         n = split("ISRG Root X1|ISRG Root X2|DigiCert Global Root CA|DigiCert Global Root G2|DigiCert Global Root G3|DigiCert TLS RSA4096 Root G5|DigiCert TLS ECC P384 Root G5|DigiCert High Assurance EV Root CA|Amazon Root CA 1|Amazon Root CA 2|Amazon Root CA 3|Amazon Root CA 4|GTS Root R1|GTS Root R2|GTS Root R3|GTS Root R4|GlobalSign Root CA|GlobalSign Root CA - R3|GlobalSign Root CA - R6|GlobalSign ECC Root CA - R4|GlobalSign ECC Root CA - R5|USERTrust RSA Certification Authority|USERTrust ECC Certification Authority|Starfield Services Root Certificate Authority - G2|Starfield Root Certificate Authority - G2|Go Daddy Root Certificate Authority - G2|Baltimore CyberTrust Root|COMODO RSA Certification Authority|COMODO ECC Certification Authority|SSL.com Root Certification Authority RSA|SSL.com TLS RSA Root CA 2022|SSL.com TLS ECC Root CA 2022|SSL.com Root Certification Authority ECC|Microsoft RSA Root Certificate Authority 2017|Microsoft ECC Root Certificate Authority 2017|Entrust Root Certification Authority - G2|Certum Trusted Network CA|Sectigo Public Server Authentication Root R46|Sectigo Public Server Authentication Root E46", names, "|")
         for (i = 1; i <= n; i++) want[names[i]] = 1
         total = n
      }
      { lines[++c] = $0 }
      END {
         for (i = 1; i <= c; i++) {
            if (lines[i] ~ /^=+$/ && i > 1) label = lines[i-1]
            if (lines[i] == "-----BEGIN CERTIFICATE-----") { keep = (label in want); seen[label] = 1 }
            if (keep) print lines[i]
            if (lines[i] == "-----END CERTIFICATE-----") keep = 0
         }
         # Mozilla does drop roots. Say which, so a server that stops verifying
         # is not a mystery. Not an error: some are already gone.
         for (i = 1; i <= total; i++)
            if (!(names[i] in seen))
               print "fetch_cacert: wanted root not in the source, so not shipped: " names[i] > missing
      }' "$TMP" > "$FILTERED"
   mv "$FILTERED" "$TMP"
   MIN_CERTS=20
fi

# Validate before installing. A half-written or HTML-error-page bundle would
# otherwise be discovered on the console, which is the expensive place to find
# out (AGENTS.md §10 — there is no emulator in this loop).
count=$(grep -c -- '-----BEGIN CERTIFICATE-----' "$TMP" || true)
if [ "${count:-0}" -lt "$MIN_CERTS" ]; then
   echo "fetch_cacert: refusing to install a bundle with only ${count:-0} certificates" >&2
   exit 1
fi

mv "$TMP" "$OUT"
# wget dates a file as the server does. make repacks by date.
touch "$OUT"
# Only now: for a refused source the list would bury the real reason.
if [ -n "$MISSING" ] && [ -f "$MISSING" ]; then
   cat "$MISSING" >&2
   rm -f "$MISSING"
fi
trap - EXIT HUP INT TERM
echo "fetch_cacert: wrote $OUT ($count certificates)" >&2
