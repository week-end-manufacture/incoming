#!/bin/sh
# Install the package on this distribution the way a user would, and convert
# real files with the distribution's own ImageMagick, HandBrake and 7-Zip.
# Run as root in a throwaway container: it adds package repositories.
#
# Usage: sh packaging/smoke-test.sh DIST_DIR SAMPLES_DIR
# Prints one Markdown table row starting with "RESULT ".

set -eu
DIST=$1
SAMPLES=$2
. /etc/os-release
case "$(uname -m)" in x86_64) deb=amd64; other=x86_64 ;; *) deb=arm64; other=aarch64 ;; esac

one() { [ -f "$1" ] || { echo "no package: $1" >&2; exit 1; }; echo "$1"; }

# Leave a stalled mirror for the next one instead of waiting for it.
if [ -f /etc/dnf/dnf.conf ]; then printf 'minrate=200k\ntimeout=15\n' >> /etc/dnf/dnf.conf; fi

case "$ID" in
debian | ubuntu)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    # The converters are named because apt 3 (Ubuntu 26.04) silently skips a
    # recommended package that needs an installed one to be upgraded first.
    apt-get install -y -qq "$(one "$DIST"/incoming_*_$deb.deb)" \
        imagemagick handbrake-cli ffmpeg unzip 7zip >/dev/null
    # Older versions have the HEVC decoder in libheif itself.
    apt-get install -y -qq libheif-plugin-libde265 >/dev/null 2>&1 || true
    ;;
fedora)
    dnf -y -q install "https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-$VERSION_ID.noarch.rpm"
    # RPM Fusion's HandBrake needs its full ffmpeg instead of Fedora's ffmpeg-free.
    dnf -y -q install --allowerasing "$(one "$DIST"/incoming-*.$other.rpm)" HandBrake-cli \
        ImageMagick-heic libheif-freeworld
    ;;
rocky | almalinux)
    dnf -y -q install epel-release
    dnf -y -q install "$(one "$DIST"/incoming-*.$other.rpm)"
    ;;
opensuse*)
    # Mirrors are sometimes unreachable for a moment.
    zypper -n -q refresh || { sleep 20; zypper -n -q refresh; }
    zypper -n -q install --allow-unsigned-rpm --recommends "$(one "$DIST"/incoming-*.$other.rpm)"
    ;;
arch)
    pacman -Syu --noconfirm --noprogressbar >/dev/null
    pacman -U --noconfirm --noprogressbar "$(one "$DIST"/incoming-*-$other.pkg.tar.zst)" >/dev/null
    ;;
alpine)
    apk add -q --allow-untrusted "$(one "$DIST"/incoming_*_$other.apk)" handbrake
    ;;
*) echo "unknown distribution: $ID" >&2; exit 1 ;;
esac

# Right after the installation, without any settings.
HOME=$(mktemp -d)
export HOME
cp -Rp "$SAMPLES/files" "$HOME/in"
incoming -i "$HOME/in" -o "$HOME/out" 2>"$HOME/messages" || { cat "$HOME/messages"; exit 1; }
[ -s "$HOME/out/photo.jpg" ]
grep -q "using the default settings" "$HOME/messages"

HOME=$(mktemp -d)
export HOME
mkdir -p "$HOME/.config/incoming"
cp -R /usr/share/incoming/config/* "$HOME/.config/incoming/"
incoming --version

work=$(mktemp -d)
cp -Rp "$SAMPLES/files" "$work/in"
video=no
if command -v HandBrakeCLI >/dev/null 2>&1; then
    video=yes
    cp -Rp "$SAMPLES/video" "$work/in/video"
fi
incoming -i "$work/in" -o "$work/out" || { cat "$HOME/.config/log/incoming.log"; exit 1; }

expect() { [ -s "$work/out/$1" ] || { echo "missing output: $1" >&2; find "$work/out" >&2; exit 1; }; }
expect photo.jpg
expect "사진 1.jpg"
expect scan.jpg
expect pages-1.jpg
expect pages-2.jpg
[ -z "$(find "$work/out" -name '.ic-partial-*')" ]
expect sticker.jpg
expect moves.webp
# Where ImageMagick has no decoder for them, these are copied.
heif=
for name in phone.heic web.avif; do
    if [ -s "$work/out/${name%.*}.jpg" ]; then
        heif="$heif ${name#*.}"
        # The date survives, whichever way ImageMagick writes it.
        grep -aq "2020:01:02 03:04:05" "$work/out/${name%.*}.jpg" || {
            echo "no EXIF data: ${name%.*}.jpg" >&2; exit 1; }
    else
        expect "$name"
    fi
done
echo "converted besides the usual formats: webp$heif"
# The decoders that the README names for these are installed.
case "$ID" in debian | ubuntu | fedora | arch | alpine) expect phone.jpg; expect web.jpg ;; esac
expect zipped_zip/inner.jpg
expect seven_7z/inner.jpg
[ "$(cat "$work/out/docs/note.txt")" = "plain file" ]
[ "$(stat -c '%a %Y' "$work/out/docs/note.txt")" = "$(stat -c '%a %Y' "$work/in/docs/note.txt")" ]
# The details in the report come from the distribution's identify and ffprobe.
# in_report LINE : LINE is a regular expression
in_report() {
    cat "$HOME"/.config/log/report_*.txt | grep -q "^$1" || {
        echo "not in the report: $1" >&2; cat "$HOME"/.config/log/report_*.txt >&2; exit 1; }
}
in_report 'Image: PNG -> JPEG | 1600x1200 | .* -> .* (.*%)$'
in_report 'Image: TIFF -> JPEG | 800x600 | '
in_report 'Image: TIFF -> JPEG | 2 pages | 400x300 | '
if [ $video = yes ]; then in_report 'Video: H.264 -> H.26[45] | 640x360 | .* (.*%)$'; fi
# check_videos DIRECTORY
check_videos() {
    for name in clip old; do
        seconds=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$1/$name.mp4")
        case "$seconds" in 1.9* | 2.*) ;; *) echo "$1/$name.mp4 lasts '$seconds' s, not 2" >&2; exit 1 ;; esac
    done
}
if [ $video = yes ]; then check_videos "$work/out/video"; fi
# The ffmpeg engine must work with every distribution's ffmpeg that has x265.
if ffmpeg -v error -encoders 2>/dev/null | grep -q libx265; then
    ffmpeg -version | head -n 1
    incoming -e ffmpeg -i "$SAMPLES/video" -o "$work/out-ffmpeg" || { cat "$HOME/.config/log/incoming.log"; exit 1; }
    check_videos "$work/out-ffmpeg"
    grep -q "Video command: ffmpeg" "$HOME/.config/log/incoming.log"
fi
# Nothing may be deleted from the source unless its output checks out.
incoming --unlink -i "$work/in" -o "$work/out-unlink"
[ ! -e "$work/in/photo.png" ] && [ -s "$work/out-unlink/photo.jpg" ]

echo "RESULT | $PRETTY_NAME | $(uname -m) | yes | $video |"
