#!/bin/bash
# Plays the update channel through with the real flatpak and a tiny stand-in
# app: publish a version, install it three ways, publish the next one, update.
# Everything happens in a throwaway home. Needs: flatpak, ostree, gpg, python3.
# With a build folder as argument, DirDuo's own update code is tested too.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/../.." && pwd)
W=$(mktemp -d)
trap 'gpgconf --kill all 2>/dev/null || true; kill $(jobs -p) 2>/dev/null || true; rm -rf "$W"' EXIT
export HOME="$W/home" GNUPGHOME="$W/gpg" XDG_DATA_HOME="$W/home/.local/share" XDG_CONFIG_HOME="$W/home/.config" XDG_CACHE_HOME="$W/home/.cache"
export FLATPAK_SYSTEM_DIR="$W/system" XDG_RUNTIME_DIR="$W/run"
mkdir -p "$HOME" "$XDG_RUNTIME_DIR"; chmod 700 "$XDG_RUNTIME_DIR"; mkdir -m 700 "$GNUPGHOME"
ID=com.monroeworld.DirDuo ARCH=$(flatpak --default-arch) PORT=${PORT:-8123}
URL=http://127.0.0.1:$PORT
ok() { echo "ok    $*"; }
no() { echo "FAIL  $*"; exit 1; }

if [ -n "${CHANNEL_KEY:-}" ]; then gpg --batch -q --import "$CHANNEL_KEY"; # one made by make-update-key.ps1
else gpg --batch -q --pinentry-mode loopback --passphrase '' --quick-gen-key 'Test' rsa3072 sign never; fi

bundle() { # version, folder
    rm -rf "$W/app" "$W/build"; mkdir -p "$W/app/files/bin" "$W/app/export/share/applications" "$W/app/files/share/app-info/xmls" "$W/app/files/share/metainfo" "$2"
    printf '#!/bin/sh\necho %s\n' "$1" > "$W/app/files/bin/dirduo"; chmod +x "$W/app/files/bin/dirduo"
    printf '[Application]\nname=%s\nruntime=org.kde.Platform/%s/6.10\ncommand=dirduo\n' $ID "$ARCH" > "$W/app/metadata"
    printf '<components version="0.8"><component type="desktop-application"><id>%s</id><name>DirDuo</name><summary>x</summary><bundle type="flatpak">app/%s/%s/master</bundle><releases><release version="%s" timestamp="%s"/></releases></component></components>' $ID $ID "$ARCH" "$1" "$(date +%s)" | gzip > "$W/app/files/share/app-info/xmls/$ID.xml.gz"
    flatpak build-export "$W/build" "$W/app" master >/dev/null
    flatpak build-bundle "$W/build" "$2/dirduo-$ARCH.flatpak" $ID master
}
publish() { bundle "$1" "$W/in"; sh "$HERE/scripts/make-update-channel.sh" "$W/in" "$W/next" "$URL" "$W/out" >/dev/null; rm -rf "$W/site"; mv "$W/next" "$W/site"; }
version() { cat "$XDG_DATA_HOME/flatpak/app/$ID/current/active/files/bin/dirduo" 2>/dev/null | sed -n 's/^echo //p'; }
# An empty stand-in for the KDE runtime, so that updating finds what the app needs.
mkdir -p "$W/rt/usr" "$W/rt/files"; printf '[Runtime]\nname=org.kde.Platform\nruntime=org.kde.Platform/%s/6.10\nsdk=org.kde.Sdk/%s/6.10\n' "$ARCH" "$ARCH" > "$W/rt/metadata"
flatpak build-export "$W/rtrepo" "$W/rt" 6.10 >/dev/null
flatpak remote-add --user --no-gpg-verify stand-in "$W/rtrepo"
flatpak install --user -y --noninteractive --no-related stand-in org.kde.Platform//6.10

F="flatpak install --user -y --noninteractive --no-deps --no-related"

publish 1.0.0
python3 "$HERE/tests/channel/serve.py" "$PORT" "$W/site" > "$W/http.log" 2>&1 & sleep 1
curl -fsS "$URL/dirduo.flatpakref" > "$W/dirduo.flatpakref"
sed -i '/^RuntimeRepo=/d' "$W/dirduo.flatpakref" # no Flathub here

$F "$W/dirduo.flatpakref"; [ "$(version)" = 1.0.0 ] || no "install from the channel"; ok "installs from the channel"
[ "$(flatpak remotes --user --columns=name,options | grep -v stand-in | grep -c no-gpg-verify)" = 0 ] || no "signature checking is off"; ok "signatures are checked"
sleep 1; publish 1.0.1
flatpak update --user -y --noninteractive --no-deps --no-related $ID; [ "$(version)" = 1.0.1 ] || no "update"; ok "updates"
flatpak uninstall --user -y --noninteractive $ID

$F "$W/out/dirduo-$ARCH.flatpak"; [ "$(version)" = 1.0.1 ] || no "install a release's file"
sleep 1; publish 1.0.2
flatpak update --user -y --noninteractive --no-deps --no-related $ID; [ "$(version)" = 1.0.2 ] || no "update after installing the file"; ok "a downloaded file updates too"
flatpak uninstall --user -y --noninteractive $ID

bundle 0.9.0 "$W/old"; $F "$W/old/dirduo-$ARCH.flatpak"; [ "$(version)" = 0.9.0 ] || no "old file"
flatpak uninstall --user -y --noninteractive $ID; $F "$W/dirduo.flatpakref"; [ "$(version)" = 1.0.2 ] || no "move an old copy over"; ok "an older copy moves over"

# Someone else's build in the same place has to be refused.
sleep 1; export GNUPGHOME="$W/gpg2"; mkdir -m 700 "$GNUPGHOME"
gpg --batch -q --pinentry-mode loopback --passphrase '' --quick-gen-key 'Mallory' rsa3072 sign never
publish 6.6.6
flatpak update --user -y --noninteractive --no-deps --no-related $ID 2> "$W/err" || true
[ "$(version)" = 1.0.2 ] || no "took a stranger's update"; ok "refuses a stranger's update: $(tail -1 "$W/err" | cut -c1-90)"
gpgconf --kill all || true; export GNUPGHOME="$W/gpg"

if [ $# -gt 0 ]; then
    sleep 1; publish 1.0.3
    export DIRDUO_TEST_FLATPAK_APP="$(readlink -f "$XDG_DATA_HOME/flatpak/app/$ID/current/active")" DIRDUO_TEST_FLATPAK_WANT=1.0.3
    QT_QPA_PLATFORM=offscreen "$1/tst_selfupdate" realFlatpak
    [ "$(version)" = 1.0.3 ] || no "DirDuo's own update"; ok "DirDuo updates itself"
fi
