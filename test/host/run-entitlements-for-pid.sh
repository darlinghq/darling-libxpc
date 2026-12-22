#!/bin/sh
# Builds and runs entitlements-for-pid.c against the functions in src/misc.m.
# usage: run-entitlements-for-pid.sh [path/to/misc.m]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
source=${1:-$here/../../src/misc.m}
out=$(mktemp -d)
trap 'rm -f "$out/extracted.h" "$out/test"; rmdir "$out"' EXIT
awk '/^static int readEntitlementBlob/ { on = 1 }
     /^xpc_object_t xpc_copy_entitlements_for_self/ { on = 0 }
     on' "$source" > "$out/extracted.h"
grep -q '^xpc_object_t xpc_copy_entitlements_for_pid' "$out/extracted.h"
${CC:-cc} -std=gnu11 -O2 -g -Wall -Wno-unused-function -fsanitize=address,undefined \
	-fno-sanitize-recover=all -DEXTRACTED="\"$out/extracted.h\"" "$here/entitlements-for-pid.c" -o "$out/test"
"$out/test"
