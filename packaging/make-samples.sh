#!/bin/sh
# Make small real media files for packaging/smoke-test.sh.
#
# Usage: sh packaging/make-samples.sh DIR
# Needs: ffmpeg, ImageMagick (convert), 7z, zip, exiftool, and heif-enc with
# its x265 and aom plugins.

set -eu
mkdir -p "$1/files" "$1/video"
cd "$1"

convert -size 1600x1200 plasma:red-blue files/photo.png
convert -size 1600x1200 plasma:green-yellow "files/사진 1.jpg"
convert -size 800x600 plasma: files/scan.tiff
convert -size 400x300 plasma: plasma: files/pages.tiff
convert -size 800x600 plasma: photo.jpg
exiftool -q -overwrite_original -Orientation#=6 "-DateTimeOriginal=2020:01:02 03:04:05" photo.jpg
heif-enc -q 60 photo.jpg -o files/phone.heic >/dev/null
heif-enc -A -q 60 photo.jpg -o files/web.avif >/dev/null
convert photo.jpg files/sticker.webp
convert -size 100x100 xc:red xc:blue files/moves.webp
rm photo.jpg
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
