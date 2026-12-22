#!/bin/sh
# Builds bplist-bounds.m against the binary plist reader of src/plist.m. Needs
# clang and the GCC Objective-C runtime library (libobjc).
# usage: run-bplist-bounds.sh [libxpc source tree]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "${1:-$here/../..}" && pwd)
out=$(mktemp -d)
trap 'rm -f "$out/extracted.h" "$out/test"; rmdir "$out"' EXIT
awk '/^@implementation XPC_CLASS\(plist_binary_v0_deserializer\)/ { on = 1 }
     /^static xpc_object_t xpc_create_from_plist_binary_v1/ { on = 0 }
     /^#define XPC_BPLIST_/ || on' "$tree/src/plist.m" > "$out/extracted.h"
grep -q '^static xpc_object_t xpc_create_from_plist_binary_v0' "$out/extracted.h"
${CC:-clang} -x objective-c -fobjc-runtime=gcc -g -O1 -fno-strict-aliasing -Wno-objc-method-access \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$here/bplist-stubs" -I"$tree/internal-include" -DEXTRACTED="\"$out/extracted.h\"" \
	"$here/bplist-bounds.m" -o "$out/test" -lobjc
ASAN_OPTIONS=detect_leaks=0:allocator_may_return_null=1:hard_rss_limit_mb=1024 "$out/test" "$here/../fixtures/binary-sample.plist"
