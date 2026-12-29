#!/bin/sh
# Turns the Flatpak bundles of one release into DirDuo's update channel: a
# signed Flatpak repository, as a folder of files for GitHub Pages. Also makes
# the bundles for the release page, which know that channel, so a copy
# installed from a downloaded file gets updates too.
#
#   make-update-channel.sh <folder with *.flatpak> <site folder> <url of the site> <folder for the bundles>
#
# The signing key has to be the only secret key gpg knows (GNUPGHOME).
# Needs: flatpak, ostree, gpg.
set -eu
IN=$1 SITE=$2 URL=${3%/} OUT=$4
ID=com.monroeworld.DirDuo
HERE=$(cd "$(dirname "$0")/.." && pwd)
FLATHUB=https://dl.flathub.org/repo/flathub.flatpakrepo

KEY=$(gpg --batch --list-secret-keys --with-colons | awk -F: '$1 == "fpr" { print $10; exit }')
[ -n "$KEY" ] || { echo "No signing key" >&2; exit 1; }
HOMEDIR=$(gpgconf --list-dirs homedir)

rm -rf "$SITE"; mkdir -p "$SITE" "$OUT"
gpg --batch --export "$KEY" > "$OUT/key.gpg"
ostree init --mode=archive-z2 --repo="$SITE/repo"
for b in "$IN"/*.flatpak; do
    flatpak build-import-bundle --no-update-summary --gpg-sign="$KEY" --gpg-homedir="$HOMEDIR" "$SITE/repo" "$b"
done
flatpak build-update-repo --generate-static-deltas --gpg-sign="$KEY" --gpg-homedir="$HOMEDIR" \
    --title="DirDuo" --default-branch=master "$SITE/repo"
rm -f "$SITE/repo/.lock"

PUBLIC=$(base64 -w0 < "$OUT/key.gpg")
cat > "$SITE/dirduo.flatpakref" <<EOF
[Flatpak Ref]
Name=$ID
Branch=master
Title=DirDuo
IsRuntime=false
Url=$URL/repo/
SuggestRemoteName=dirduo
Homepage=https://github.com/darkuni/dirduo
RuntimeRepo=$FLATHUB
GPGKey=$PUBLIC
EOF
sed "s|@URL@|$URL|g; s|@KEY@|$KEY|g" "$HERE/channel/index.html" > "$SITE/index.html"
cp "$HERE/data/$ID.svg" "$SITE/icon.svg"

for arch in $(ostree refs --repo="$SITE/repo" | sed -n "s|^app/$ID/\([^/]*\)/master\$|\1|p"); do
    flatpak build-bundle --arch="$arch" --repo-url="$URL/repo/" --runtime-repo=$FLATHUB --gpg-keys="$OUT/key.gpg" \
        "$SITE/repo" "$OUT/dirduo-$arch.flatpak" $ID master
done
rm "$OUT/key.gpg"
du -sh "$SITE" | cut -f1
