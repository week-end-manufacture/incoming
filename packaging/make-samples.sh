#!/bin/sh
# Make small real media files for packaging/smoke-test.sh.
#
# Usage: sh packaging/make-samples.sh DIR
# Needs: ffmpeg, ImageMagick (convert), 7z and zip.

set -eu
mkdir -p "$1/files" "$1/video"
cd "$1"

convert -size 1600x1200 plasma:red-blue files/photo.png
convert -size 1600x1200 plasma:green-yellow "files/사진 1.jpg"
convert -size 800x600 plasma: files/scan.tiff
convert -size 400x300 plasma: plasma: files/pages.tiff
mkdir -p files/docs
echo "plain file" > files/docs/note.txt
chmod 640 files/docs/note.txt
touch -d "2020-01-02 03:04:05" files/docs/note.txt
convert -size 400x300 plasma: inner.png
zip -q files/zipped.zip inner.png
7z a -bd files/seven.7z inner.png >/dev/null
rm inner.png

ffmpeg -v error -y -f lavfi -i testsrc2=size=640x360:duration=2 \
    -f lavfi -i sine=duration=2 -c:v libx264 -c:a aac video/clip.mov
ffmpeg -v error -y -f lavfi -i testsrc2=size=640x360:duration=2 \
    -f lavfi -i sine=duration=2 -c:v mpeg4 -c:a libmp3lame video/old.avi
