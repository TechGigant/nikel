#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# A zip for "adb sideload" in our recovery, from an unpacked complete package (the output of
# nikel-install --make-package): one raw image of Android's super with the four partitions
# inside (cut after the last used block), cust, recovery, boot, and a shell update-binary
# (installer/sideload/update-binary) with their sizes and hashes.
#   [SIGN_KEY=<key>] scripts/mk-sideload-zip.sh <unpacked package> <out.zip>
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PKG=$(cd "$1" && pwd) OUT=$(realpath "$2")
BIN=${LINEAGE_TREE:-$ROOT/../lineage-24/android/lineage}/out/host/linux-x86/bin
mkdir -p "$ROOT/out"
W=$(mktemp -d "$ROOT/out/sideload.XXXXXX")
trap 'rm -rf "$W"' EXIT
(cd "$PKG" && sha256sum -c --quiet SHA256SUMS)

args=()
for p in system system_ext product vendor; do
	args+=(--partition "$p:readonly:$(stat -c %s "$PKG/$p.img"):nikel_dynamic_partitions" --image "$p=$PKG/$p.img")
done
# as BoardConfig.mk: the stock "system" partition is the one block device of super
"$BIN/lpmake" --metadata-size 65536 --metadata-slots 2 --super-name system \
	--device system:3221225472 --group nikel_dynamic_partitions:3217031168 \
	"${args[@]}" --output "$W/super.img" > /dev/null 2>&1
end=$("$BIN/lpdump" "$W/super.img" | awk '$4 == "linear" { e = $6 + $3 - $1 + 1; if (e > m) m = e } END { print m * 512 }')
(( end > 1048576 && end % 4096 == 0 )) || { echo "cannot find the end of the used area" >&2; exit 1; }
truncate -s "$end" "$W/super.img"
super_sha=$(sha256sum "$W/super.img" | cut -c1-64)
# Android recovery's unzip (ziptool -p) allocates the whole entry in RAM before writing to
# stdout. Split super.img into 64 MiB chunks so sideloading fits comfortably in 3 GiB RAM.
split -b 67108864 -d -a 2 "$W/super.img" "$W/super.img."
rm -f "$W/super.img"
super_parts=$(cd "$W" && ls super.img.* | paste -sd, -)
cp "$PKG/boot.img" "$PKG/recovery.img" "$PKG/cust.img" "$W/"

images="cust:cust.img:$(stat -c %s "$W/cust.img"):$(sha256sum "$W/cust.img" | cut -c1-64) "
images+="system:$super_parts:$end:$super_sha "
for e in recovery:recovery.img boot:boot.img; do
	f=$W/${e##*:}
	images+="$e:$(stat -c %s "$f"):$(sha256sum "$f" | cut -c1-64) "
done
mkdir -p "$W/META-INF/com/google/android"
sed "s|^#@IMAGES@\$|IMAGES=\"${images% }\"|" "$ROOT/installer/sideload/update-binary" > "$W/META-INF/com/google/android/update-binary"
grep -q '^IMAGES="cust:' "$W/META-INF/com/google/android/update-binary"
echo "# the work is done by update-binary, a shell script" > "$W/META-INF/com/google/android/updater-script"
[ -f "$PKG/NOTICE" ] && cp "$PKG/NOTICE" "$W/"
(cd "$W" && zip -q -r unsigned.zip META-INF cust.img super.img.* recovery.img boot.img $([ -f NOTICE ] && echo NOTICE))
# Signed with the key the build's recovery accepts: the release key of the Android build
# (SIGN_KEY=<path without .pk8/.x509.pem>), or AOSP's public test key for a build made without
# keys of its own. Unsigned, the recovery would ask on the phone's screen whether to go on.
T=$(dirname "$BIN")
KEY=${SIGN_KEY:-$T/../../../build/make/target/product/security/testkey}
rm -f "$OUT"
java -Djava.library.path="$T/lib64" -jar "$T/framework/signapk.jar" -w \
	"$KEY.x509.pem" "$KEY.pk8" "$W/unsigned.zip" "$OUT"
echo "$OUT: $(( $(stat -c %s "$OUT") >> 20 )) MB, sha256 $(sha256sum "$OUT" | cut -c1-64)"
echo "super: $end bytes"
