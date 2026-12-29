#!/bin/bash
# DirDuo for Android's own client code opens a folder shared by DirDuo here.
#   DIRDUO_ANDROID=<checkout of darkuni/dirduo-android> run-phone-client.sh <build folder>
# Needs java, keytool and kotlinc (KOTLINC= says where).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); BUILD=$(cd "$1" && pwd)
S="$DIRDUO_ANDROID/app/src/main/java/com/monroeworld/dirduo"
W=$(mktemp -d); trap 'kill $(jobs -p) 2>/dev/null || true; rm -rf "$W"' EXIT
mkdir "$W/home" "$W/config"
"${KOTLINC:-kotlinc}" "$HERE/phone/PhoneClient.kt" "$S/vfs/FileSystem.kt" "$S/vfs/Jail.kt" "$S/pair/Tls.kt" "$S/pair/Protocol.kt" "$S/pair/PeerClient.kt" \
    -include-runtime -d "$W/client.jar" 2>&1 | grep -E "error:" || true
keytool -genkeypair -alias me -keyalg EC -groupname secp256r1 -dname CN=t -validity 3650 -storetype PKCS12 -keystore "$W/k.p12" -storepass secret 2>/dev/null
"$BUILD/dirduo_shareserver" "$W/home" "$W/config" 18791 > "$W/log" & sleep 1
grep -q READY "$W/log" || { cat "$W/log"; exit 1; }
LC_ALL=C.UTF-8 java -Dfile.encoding=UTF-8 -Dstdout.encoding=UTF-8 -Dsun.jnu.encoding=UTF-8 -cp "$W/client.jar" PhoneClientKt "$W/k.p12" 18791 "$W/home" | tee "$W/out"
code=$(sed -n 's/^ok    a phone pairs, code //p' "$W/out")
grep -q "^CODE $code Pixel 7" "$W/log" && echo "ok    both showed the same six digits" || { cat "$W/log"; exit 1; }
