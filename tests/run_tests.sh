#!/bin/sh
# Integration tests for incoming. Converters are replaced by small fake
# programs on PATH, so ImageMagick, HandBrake, 7z and unrar are not needed.
#
# Usage: sh tests/run_tests.sh path/to/incoming

set -u

BIN=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
WORK=$(mktemp -d "${TMPDIR:-/tmp}/incoming-tests.XXXXXX")
CONFIG_DIR=$(cd "$(dirname "$0")/../src/config" && pwd)
PASS=0
FAIL=0
trap 'rm -rf "$WORK"' EXIT INT TERM

fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
pass() { PASS=$((PASS + 1)); }
check() { if eval "$2"; then pass; else fail "$1"; fi; }

# --- fake tools ------------------------------------------------------------
FAKEBIN="$WORK/fakebin"
mkdir -p "$FAKEBIN"

# magick [-limit NAME VALUE]... CODER:SRC -quality Q [-strip] OUT : copy SRC to
# OUT, or fail on demand. The input must carry an explicit decoder prefix.
# Each call appends its name and arguments to $MAGICK_ARGS; with
# FAKE_NO_MAGICK set, magick behaves as if it were not installed. Like the
# other fakes, it only tells its version when asked for it. The output is as
# large as the source, but twice as large for grow* and half for shrink*.
# pagesN* gives N files like a TIFF with N pages, the last one empty for
# pagesNempty* and an error after them for pagesNbroken*.
# identify prints $IDENTIFY_OUT, or fails when that is "fail".
cat > "$FAKEBIN/magick" <<'EOF'
#!/bin/sh
name=${0##*/}
[ "$name" = magick ] && [ -n "${FAKE_NO_MAGICK:-}" ] && exit 127
[ "$1" = -version ] && { echo "Version: ImageMagick 7.1.2-3 Q16-HDRI x86_64 23340 https://imagemagick.org"; exit 0; }
[ "$name" = magick ] && [ "$1" = identify ] && name=identify
if [ "$name" = identify ]; then
    printf '%s\n' "$*" >> "${IDENTIFY_ARGS:-/dev/null}"
    [ "${IDENTIFY_OUT:-}" = fail ] && exit 1
    printf "${IDENTIFY_OUT:-4032 3024\\n4032 3024\\n}"; exit 0
fi
echo "$name $*" >> "${MAGICK_ARGS:-/dev/null}"
# MAGICK_SLEEP keeps each conversion busy; how many run at once is appended
# to $MAGICK_RUNNING.count.
if [ -n "${MAGICK_SLEEP:-}" ]; then
    mkdir -p "$MAGICK_RUNNING"; : > "$MAGICK_RUNNING/$$"
    ls "$MAGICK_RUNNING" | wc -l | tr -d ' ' >> "$MAGICK_RUNNING.count"
    sleep "$MAGICK_SLEEP"; rm -f "$MAGICK_RUNNING/$$"
fi
src=
for arg; do case "$arg" in tiff:ignore-layers=true) ;; *:*) src=$arg; break ;; esac; done
[ -n "$src" ] || { echo "no decoder prefix" >&2; exit 2; }
src=${src#*:}
for out; do :; done
case "${src##*/}" in
broken*) printf partial > "$out"; exit 1 ;;
grow*) cat "$src" "$src" > "$out"; exit ;;
pages*)
    count=${src##*/pages}; count=${count%%[!0-9]*}; page=0
    while [ $page -lt "$count" ]; do
        { echo "page $page"; cat "$src"; } > "${out%.*}-$page.${out##*.}"; page=$((page + 1))
    done
    case "${src##*/}" in
    *empty*) : > "${out%.*}-$((page - 1)).${out##*.}" ;;
    *broken*) exit 1 ;;
    esac
    exit 0 ;;
shrink*) head -c "$(($(wc -c < "$src") / 2))" "$src" > "$out"; exit ;;
esac
cp "$src" "$out"
EOF
cp "$FAKEBIN/magick" "$FAKEBIN/convert"; cp "$FAKEBIN/magick" "$FAKEBIN/identify"

# HandBrakeCLI -i SRC -o OUT --preset-import-file PRESET
# Arguments are recorded in $WORK/handbrake.args for the checks below.
# Each run also records how many fake HandBrake processes were running at
# once in $WORK/handbrake.concurrency. HB_SLEEP keeps a job busy; a source
# named broken* fails after writing a partial output.
cat > "$FAKEBIN/HandBrakeCLI" <<EOF
#!/bin/sh
[ "\$1" = --version ] && { echo "HandBrake 1.11.2"; exit 0; }
echo "\$*" >> "$WORK/handbrake.args"
running="$WORK/hb-running"
mkdir -p "\$running"
: > "\$running/\$\$"
ls "\$running" | wc -l | tr -d ' ' >> "$WORK/handbrake.concurrency"
[ -n "\${HB_SLEEP:-}" ] && sleep "\$HB_SLEEP"
case "\${2##*/}" in
broken*) echo "Encoding: task 1 of 1, 50.00 %"; printf partial > "\$4"; rm -f "\$running/\$\$"; exit 1 ;;
empty*) : > "\$4"; rm -f "\$running/\$\$"; exit 0 ;;
esac
cp "\$2" "\$4"
echo "Encoding: task 1 of 1, 100.00 %"
rm -f "\$running/\$\$"
EOF

# 7z x -y -aoa -bd -oDIR ARCHIVE : the destination must come as -oDIR.
cat > "$FAKEBIN/7z" <<'EOF'
#!/bin/sh
[ $# -eq 0 ] && { printf '\n7-Zip (z) 25.01 (x64) : Copyright (c) 1999-2025 Igor Pavlov\n'; exit 0; }
dir=
for arg; do case "$arg" in -o*) dir=${arg#-o} ;; esac; done
[ -n "$dir" ] || { echo "no -o argument" >&2; exit 2; }
for arg; do last=$arg; done
cd "$dir" && unzip -q -o "$last" || exit 2
# An archive named link* also yields a link pointing out of its folder.
case "${last##*/}" in link*) ln -s / escape ;; esac
EOF
# unzip: the real one, except that the listing of an archive named bomb*
# claims 5 GB of contents.
REAL_UNZIP=${REAL_UNZIP:-$(command -v unzip)}
cat > "$FAKEBIN/unzip" <<EOF
#!/bin/sh
if [ "\$1" = -Zt ]; then
    case "\${2##*/}" in bomb*) echo "1 file, 5000000000 bytes uncompressed, 2 bytes compressed:  100.0%"; exit 0 ;; esac
fi
exec "$REAL_UNZIP" "\$@"
EOF

# ffprobe ... FILE : prints a duration. Empty files have none; outputs named
# trunc* are 3 seconds long, everything else 10.
cat > "$FAKEBIN/ffprobe" <<'EOF'
#!/bin/sh
for f; do :; done
[ -s "$f" ] || exit 1
case "${f##*/}" in trunc*.mp4) echo 3.000000 ;; *) echo 10.000000 ;; esac
EOF
chmod +x "$FAKEBIN"/*

PATH="$FAKEBIN:$PATH"
MAGICK_ARGS="$WORK/magick.args"
export PATH MAGICK_ARGS

new_home() {
    HOME="$WORK/home-$1"
    export HOME
    mkdir -p "$HOME/.config/incoming/preset"
    cat > "$HOME/.config/incoming/settings.json" <<'EOF'
{"src_dir_path":"","dst_dir_path":"","default_preset_path":".config/incoming/preset/preset.json",
"logging":{"create_log_dst_dir_toggle":true,"log_filename":"incoming.log","custom_log_file_path":""}}
EOF
    cat > "$HOME/.config/incoming/preset/preset.json" <<'EOF'
{"process_hidden_files_toggle":true,
"video_process":{"video_process_toggle":true,"HandBrake_presets_path":".config/incoming/handbrake_preset.json","output_video_ext":".mp4"},
"image_process":{"image_process_toggle":true,"output_ext":".jpg","output_quality":85}}
EOF
    echo '{}' > "$HOME/.config/incoming/handbrake_preset.json"
}

# video_settings KEYS : add KEYS to the preset's video_process
video_settings() {
    sed "s|\"video_process_toggle\":true,|&$1|" "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.new"
    cp "$WORK/preset.new" "$HOME/.config/incoming/preset/preset.json"
}

run() { "$BIN" "$@" </dev/null >"$WORK/stdout" 2>"$WORK/stderr"; }

# --- tests ------------------------------------------------------------------
echo "copy keeps structure and content"
new_home copy
T="$WORK/copy"; mkdir -p "$T/in/a/b"
echo hello > "$T/in/a/b/note.txt"
head -c 3000000 /dev/urandom > "$T/in/blob.bin"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "nested file copied" 'cmp -s "$T/in/a/b/note.txt" "$T/out/a/b/note.txt"'
check "large file copied" 'cmp -s "$T/in/blob.bin" "$T/out/blob.bin"'
check "no partial files left" '[ -z "$(find "$T/out" -name ".ic-partial-*")" ]'

echo "images that map to the same name do not overwrite each other"
new_home collide
T="$WORK/collide"; mkdir -p "$T/in"
echo png > "$T/in/photo.png"; echo jpg > "$T/in/photo.jpg"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "both outputs exist" '[ -f "$T/out/photo.jpg" ] && [ -f "$T/out/photo (1).jpg" ]'
check "contents differ" '! cmp -s "$T/out/photo.jpg" "$T/out/photo (1).jpg"'

echo "failed conversion: non-zero exit, no partial output, source kept with --unlink"
new_home broken
T="$WORK/broken"; mkdir -p "$T/in"
echo x > "$T/in/broken.png"; echo ok > "$T/in/fine.png"
run --unlink -i "$T/in" -o "$T/out"; status=$?
check "exit status 1" '[ $status -eq 1 ]'
check "no output for failed file" '[ ! -e "$T/out/broken.jpg" ]'
check "no partial files left" '[ -z "$(find "$T/out" -name ".ic-partial-*")" ]'
check "failed source kept" '[ -f "$T/in/broken.png" ]'
check "converted source unlinked" '[ ! -e "$T/in/fine.png" ]'
check "unlink shown once" '[ "$(cat "$WORK/stdout" "$WORK/stderr" | grep -c "Unlinked.*fine.png")" -eq 1 ]'
check "unlink logged" 'grep -q "Unlinked source file .*fine.png" "$HOME/.config/log/incoming.log"'

echo "zip contents are extracted and processed in the same run, without prompts"
new_home zip
T="$WORK/zip"; mkdir -p "$T/in" "$T/pack"
echo a > "$T/pack/one.png"; echo b > "$T/pack/two.txt"
(cd "$T/pack" && zip -q "$T/in/pack.zip" one.png two.txt)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "image inside zip converted" '[ -f "$T/out/pack_zip/one.jpg" ]'
check "file inside zip copied" '[ -f "$T/out/pack_zip/two.txt" ]'
# Second run: extraction target exists. stdin stays open, so a prompt would hang.
sleep 20 | { "$BIN" -i "$T/in" -o "$T/out2" >/dev/null 2>&1; echo $? > "$T/rc"; } &
waited=0
while [ ! -f "$T/rc" ] && [ $waited -lt 15 ]; do sleep 1; waited=$((waited + 1)); done
check "re-extraction does not hang" '[ -f "$T/rc" ] && [ "$(cat "$T/rc")" = 0 ]'

echo "archive_process_toggle false copies archives as they are"
new_home noarchive
sed 's/"image_process":{/"archive_process":{"archive_process_toggle":false,"compress_after_process":false},"image_process":{/' \
    "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.tmp" &&
    mv "$WORK/preset.tmp" "$HOME/.config/incoming/preset/preset.json"
T="$WORK/noarchive"; mkdir -p "$T/in" "$T/pack"
echo a > "$T/pack/one.png"; echo b > "$T/pack/two.txt"
(cd "$T/pack" && zip -q "$T/in/pack.zip" one.png two.txt && zip -q "$T/in/pack.7z" two.txt)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "zip copied unchanged" 'cmp -s "$T/in/pack.zip" "$T/out/pack.zip"'
check "7z copied unchanged" 'cmp -s "$T/in/pack.7z" "$T/out/pack.7z"'
check "nothing extracted in the source" '[ ! -e "$T/in/pack_zip" ] && [ ! -e "$T/in/pack_7z" ]'
check "no archive directories in the output" '[ ! -e "$T/out/pack_zip" ] && [ ! -e "$T/out/pack_7z" ]'
check "toggle shown at start" 'grep -q "archive process: False" "$WORK/stdout"'
run -i "$T/in/pack.zip" -o "$T/out-single"; status=$?
check "single archive: exit status 0" '[ $status -eq 0 ]'
check "single archive copied unchanged" 'cmp -s "$T/in/pack.zip" "$T/out-single/pack.zip"'
check "single archive not extracted" '[ ! -e "$T/in/pack_zip" ] && [ ! -e "$T/out-single/pack_zip" ]'
run --unlink -i "$T/in" -o "$T/out-unlink"; status=$?
check "--unlink: exit status 0" '[ $status -eq 0 ]'
check "--unlink: copied archive source removed" '[ -f "$T/out-unlink/pack.zip" ] && [ ! -e "$T/in/pack.zip" ]'

echo "archive_process_toggle written as a quoted \"false\" is still honoured"
new_home quotedfalse
sed 's/"image_process":{/"archive_process":{"archive_process_toggle":"false"},"image_process":{/' \
    "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.tmp" &&
    mv "$WORK/preset.tmp" "$HOME/.config/incoming/preset/preset.json"
T="$WORK/quotedfalse"; mkdir -p "$T/in" "$T/pack"
echo b > "$T/pack/two.txt"
(cd "$T/pack" && zip -q "$T/in/pack.zip" two.txt)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "zip copied unchanged" 'cmp -s "$T/in/pack.zip" "$T/out/pack.zip" && [ ! -e "$T/in/pack_zip" ]'
check "warning logged" 'grep -q "archive_process_toggle.*should be JSON false" "$HOME/.config/log/incoming.log"'

echo "archive_process_toggle true still extracts"
new_home yesarchive
sed 's/"image_process":{/"archive_process":{"archive_process_toggle":true},"image_process":{/' \
    "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.tmp" &&
    mv "$WORK/preset.tmp" "$HOME/.config/incoming/preset/preset.json"
T="$WORK/yesarchive"; mkdir -p "$T/in" "$T/pack"
echo b > "$T/pack/two.txt"
(cd "$T/pack" && zip -q "$T/in/pack.zip" two.txt)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "zip contents processed" '[ -f "$T/out/pack_zip/two.txt" ]'
check "toggle shown at start" 'grep -q "archive process: True" "$WORK/stdout"'

echo "7z is called with -o<dir>"
new_home sevenz
T="$WORK/sevenz"; mkdir -p "$T/in" "$T/pack"
echo c > "$T/pack/three.txt"
(cd "$T/pack" && zip -q "$T/in/pack.7z" three.txt)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "7z contents extracted next to archive" '[ -f "$T/in/pack_7z/three.txt" ]'
check "7z contents processed" '[ -f "$T/out/pack_7z/three.txt" ]'

echo "video goes through HandBrake to .mp4"
new_home video
T="$WORK/video"; mkdir -p "$T/in"
echo v > "$T/in/clip.mov"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "mp4 written" '[ -f "$T/out/clip.mp4" ]'

echo "HandBrake hardware decoding follows platform and preset"
new_home hwdec
T="$WORK/hwdec"; mkdir -p "$T/in"
echo v > "$T/in/clip.mov"
rm -f "$WORK/handbrake.args"
run -i "$T/in" -o "$T/out"
if [ "$(uname -s)" = Darwin ]; then
    check "videotoolbox decoding requested on macOS" \
        'grep -q -- "--enable-hw-decoding videotoolbox" "$WORK/handbrake.args"'
else
    check "no videotoolbox decoding off macOS" \
        '! grep -q -- "--enable-hw-decoding" "$WORK/handbrake.args"'
fi
sed 's/"video_process":{/"video_process":{"HandBrake_hw_decoding":false,/' \
    "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.tmp" &&
    mv "$WORK/preset.tmp" "$HOME/.config/incoming/preset/preset.json"
rm -f "$WORK/handbrake.args"
run -i "$T/in" -o "$T/out2"
check "HandBrake_hw_decoding false turns it off" \
    '[ -f "$WORK/handbrake.args" ] && ! grep -q -- "--enable-hw-decoding" "$WORK/handbrake.args"'

# --- concurrent video encoding ---------------------------------------------
max_concurrency() { sort -n "$WORK/handbrake.concurrency" | tail -1; }
reset_handbrake_log() { rm -rf "$WORK/handbrake.args" "$WORK/handbrake.concurrency" "$WORK/hb-running"; }
set_parallel() {
    sed "s/\"video_process\":{/\"video_process\":{\"parallel_encoding\":{$1},/" \
        "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.tmp" &&
        mv "$WORK/preset.tmp" "$HOME/.config/incoming/preset/preset.json"
}
make_videos() {
    mkdir -p "$1"
    for name in $2; do echo "$name" > "$1/$name"; done
}
run_slow() {
    HB_SLEEP=$1; export HB_SLEEP; shift
    run "$@"; slow_status=$?
    unset HB_SLEEP
    return $slow_status
}
log_has() { grep -q -- "$1" "$HOME/.config/log/incoming.log"; }

echo "--video_jobs runs videos concurrently up to the limit"
new_home parallel
T="$WORK/parallel"; make_videos "$T/in" "a.mov b.mov c.mov d.mov e.mov"
reset_handbrake_log
run_slow 0.4 -i "$T/in" -o "$T/out" -j 2; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "all five converted" '[ "$(ls "$T/out" | grep -c "\.mp4$")" -eq 5 ]'
check "content kept" 'cmp -s "$T/in/c.mov" "$T/out/c.mp4"'
check "two jobs ran at once" '[ "$(max_concurrency)" -eq 2 ]'
check "job count logged" 'log_has "Video jobs: 2 (fixed 2)"'
check "only final outputs left" '[ "$(ls -A "$T/out" | wc -l | tr -d " ")" -eq 5 ]'

echo "a failed video in a concurrent run is reported and cleaned up"
new_home parallelfail
T="$WORK/parallelfail"; make_videos "$T/in" "a.mov broken.mov c.mov d.mov"
reset_handbrake_log
run_slow 0.2 -i "$T/in" -o "$T/out" -j 3; status=$?
check "exit status 1" '[ $status -eq 1 ]'
check "good videos converted" '[ -f "$T/out/a.mp4" ] && [ -f "$T/out/c.mp4" ] && [ -f "$T/out/d.mp4" ]'
check "no output for failed video" '[ ! -e "$T/out/broken.mp4" ]'
check "only the three outputs remain" '[ "$(ls -A "$T/out" | wc -l | tr -d " ")" -eq 3 ]'
check "at most three at once" '[ "$(max_concurrency)" -le 3 ]'

echo "--unlink removes sources of concurrently converted videos"
new_home parallelunlink
T="$WORK/parallelunlink"; make_videos "$T/in" "a.mov b.mov c.mov"
reset_handbrake_log
run -i "$T/in" -o "$T/out" -j 2 -u; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "sources removed" '[ ! -e "$T/in/a.mov" ] && [ ! -e "$T/in/c.mov" ]'

echo "preset fixed mode and max_jobs"
new_home parallelpreset
set_parallel '"mode":"fixed","jobs":4,"max_jobs":3'
T="$WORK/parallelpreset"; make_videos "$T/in" "a.mov b.mov c.mov d.mov e.mov f.mov"
reset_handbrake_log
run_slow 0.4 -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "max_jobs caps fixed jobs" 'log_has "Video jobs: 3 (fixed 4)"'
check "never more than three at once" '[ "$(max_concurrency)" -le 3 ]'

echo "off mode and job count limited by number of videos"
new_home paralleloff
set_parallel '"mode":"off","jobs":4'
T="$WORK/paralleloff"; make_videos "$T/in" "a.mov b.mov"
reset_handbrake_log
run_slow 0.2 -i "$T/in" -o "$T/out"
check "off runs one job" 'log_has "Video jobs: 1 (off)"'
check "one at a time" '[ "$(max_concurrency)" -eq 1 ]'
reset_handbrake_log
run -i "$T/in" -o "$T/out2" -j 8
check "jobs limited to video count" 'log_has "Video jobs: 2 (fixed 8)"'

echo "auto runs one job unless the encoder is VideoToolbox"
new_home parallelauto
T="$WORK/parallelauto"; make_videos "$T/in" "a.mov b.mov c.mov"
reset_handbrake_log
run -i "$T/in" -o "$T/out"
check "unknown encoder: one job" \
    'log_has "Video jobs: 1 (auto: encoder .unknown. is not VideoToolbox"'
echo '{"PresetList":[{"VideoEncoder":"vt_h265"}]}' > "$HOME/.config/incoming/handbrake_preset.json"
set_parallel '"mode":"auto","encode_engines":2,"jobs_per_engine":2'
reset_handbrake_log
run -i "$T/in" -o "$T/out2"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
if [ "$(uname -s)" = Darwin ]; then
    check "VideoToolbox encoder: engines x jobs_per_engine" \
        'log_has "2 encode engines x 2 per engine"'
else
    check "VideoToolbox encoder off macOS: one software job" \
        'log_has "Video jobs: 1 (auto: x265 instead of .vt_h265."'
fi

echo "invalid --video_jobs is rejected"
new_home parallelbad
T="$WORK/parallelbad"; make_videos "$T/in" "a.mov"
run -i "$T/in" -o "$T/out" -j 0; status=$?
check "zero rejected" '[ $status -eq 2 ]'
run -i "$T/in" -o "$T/out" -j many; status=$?
check "non-number rejected" '[ $status -eq 2 ]'

echo "relative single-file source"
new_home single
T="$WORK/single"; mkdir -p "$T"
echo s > "$T/solo.txt"
(cd "$T" && "$BIN" -i solo.txt -o out </dev/null >/dev/null 2>&1); status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "file copied" '[ -f "$T/out/solo.txt" ]'

echo "destination inside source is not scanned again"
new_home archnested
T="$WORK/archnested"; mkdir -p "$T/in"
echo n > "$T/in/n.txt"
run -i "$T/in" -o "$T/in/out"
run -i "$T/in" -o "$T/in/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "no out/out" '[ ! -e "$T/in/out/out" ]'

echo "--unlink removes processed sources and empty directories"
new_home unlink
T="$WORK/unlink"; mkdir -p "$T/in/sub"
echo u > "$T/in/sub/u.txt"
run --unlink -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "source removed" '[ ! -e "$T/in/sub/u.txt" ]'
check "empty dir removed" '[ ! -e "$T/in/sub" ]'
check "source root kept" '[ -d "$T/in" ]'

echo "--unlink keeps sources whose output does not check out"
new_home verify
T="$WORK/verify"; mkdir -p "$T/in"
echo v > "$T/in/empty.mov"; echo v > "$T/in/trunc.mov"; echo v > "$T/in/good.mov"
run -u -i "$T/in" -o "$T/out"; status=$?
check "exit status 1" '[ $status -eq 1 ]'
check "source of empty output kept" '[ -f "$T/in/empty.mov" ]'
check "source of short output kept" '[ -f "$T/in/trunc.mov" ]'
check "source of good output removed" '[ ! -e "$T/in/good.mov" ]'
check "reason logged" 'grep -q "lasts 3.0 s but its source lasts 10.0 s" "$WORK/stderr"'
T="$WORK/verify-par"; mkdir -p "$T/in"
echo v > "$T/in/empty.mov"; echo v > "$T/in/good.mov"
run -u -j 2 -i "$T/in" -o "$T/out"; status=$?
check "concurrent: exit status 1" '[ $status -eq 1 ]'
check "concurrent: source of empty output kept" '[ -f "$T/in/empty.mov" ]'
check "concurrent: source of good output removed" '[ ! -e "$T/in/good.mov" ]'

echo "files already in the destination are never replaced"
new_home noclobber
T="$WORK/noclobber"; mkdir -p "$T/in" "$T/out"
echo new > "$T/in/note.txt"; echo newpic > "$T/in/pic.png"; echo v > "$T/in/clip.mov"
echo old > "$T/out/note.txt"; echo oldpic > "$T/out/pic.jpg"; echo oldclip > "$T/out/clip.mp4"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "existing copy kept" '[ "$(cat "$T/out/note.txt")" = old ]'
check "new copy written beside it" '[ "$(cat "$T/out/note (1).txt")" = new ]'
check "existing image kept" '[ "$(cat "$T/out/pic.jpg")" = oldpic ]'
check "new image written beside it" '[ "$(cat "$T/out/pic (1).jpg")" = newpic ]'
check "existing video kept" '[ "$(cat "$T/out/clip.mp4")" = oldclip ]'
check "new video written beside it" '[ -f "$T/out/clip (1).mp4" ]'
run --dummy -i "$T/in" -o "$T/out"; status=$?
check "dummy keeps existing file" '[ "$(cat "$T/out/note.txt")" = old ]'

echo "archives inside archives are extracted, up to three levels"
new_home nested
T="$WORK/nested"; mkdir -p "$T/in" "$T/pack"
(cd "$T/pack" && echo d4 > deep.txt && zip -q l4.zip deep.txt && zip -q l3.zip l4.zip &&
 echo n > note.txt && zip -q l2.zip l3.zip note.txt && zip -q "$T/in/l1.zip" l2.zip)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "second level extracted" '[ -f "$T/out/l1_zip/l2_zip/note.txt" ]'
check "third level extracted" '[ -d "$T/out/l1_zip/l2_zip/l3_zip" ]'
check "fourth level copied as it is" '[ -f "$T/out/l1_zip/l2_zip/l3_zip/l4.zip" ]'
run -i "$T/in" -o "$T/out-again"; status=$?
check "rerun: exit status 0" '[ $status -eq 0 ]'
check "rerun: folder from the first run not processed twice" '[ -z "$(find "$T/out-again" -name "* (1)*")" ]'
run -i "$T/in/l1.zip" -o "$T/out-single"; status=$?
check "single archive: nested archive extracted" '[ -f "$T/out-single/l1_zip/l2_zip/note.txt" ]'

echo "an archive that fails to extract is copied as it is"
new_home badzip
T="$WORK/badzip"; mkdir -p "$T/in"
echo "not a zip" > "$T/in/bad.zip"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 1" '[ $status -eq 1 ]'
check "archive copied" 'cmp -s "$T/in/bad.zip" "$T/out/bad.zip"'

echo "deeply nested folders are walked and cleaned up without recursion"
new_home deep
T="$WORK/deep"; d="$T/in"; i=0
# macOS limits a path to 1024 bytes; Linux allows 4096, enough to have
# overflowed the old recursive walk.
if [ "$(uname)" = Linux ]; then levels=1500; else levels=400; fi
while [ $i -lt $levels ]; do d="$d/a"; i=$((i + 1)); done
mkdir -p "$d" && echo deep > "$d/deep.txt"
run -u -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "deep file copied" '[ -n "$(find "$T/out" -name deep.txt)" ]'
check "deep empty folders removed" '[ ! -e "$T/in/a" ]'

echo "ImageMagick gets an explicit decoder and resource limits"
new_home imdecoder
T="$WORK/imdecoder"; mkdir -p "$T/in"
echo a > "$T/in/a.JPG"; echo b > "$T/in/b.png"; echo c > "$T/in/c.tif"; echo x > "$T/in/broken.png"
: > "$MAGICK_ARGS"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 1 (one broken image)" '[ $status -eq 1 ]'
check "jpg decoded as jpeg" 'grep -q "jpeg:$T/in/a.JPG" "$MAGICK_ARGS"'
check "png decoded as png" 'grep -q "png:$T/in/b.png" "$MAGICK_ARGS"'
check "tif decoded as tiff" 'grep -q "tiff:$T/in/c.tif" "$MAGICK_ARGS"'
check "memory limit passed" 'grep -q -- "-limit memory 2GiB" "$MAGICK_ARGS"'
check "failed image not retried with convert" '[ "$(grep -c broken "$MAGICK_ARGS")" -eq 1 ]'
: > "$MAGICK_ARGS"
(FAKE_NO_MAGICK=1; export FAKE_NO_MAGICK; run -i "$T/in" -o "$T/out-im6"); status=$?
check "without magick: convert is used" 'grep -q "^convert .*png:$T/in/b.png" "$MAGICK_ARGS"'
check "without magick: image converted" '[ -f "$T/out-im6/b.jpg" ]'

echo "links inside an archive are removed and never followed"
new_home ziplink
T="$WORK/ziplink"; mkdir -p "$T/in" "$T/victim" "$T/mk"
# a.zip: a link and a plain file. b.zip: a link, then a file "inside" it.
(cd "$T/mk" && ln -s "$T/victim" evil && echo n > note.txt &&
 zip -qy "$T/in/a.zip" evil note.txt && zip -qy "$T/in/b.zip" evil && rm evil &&
 mkdir evil && echo pwned > evil/planted.txt && zip -q "$T/in/b.zip" evil/planted.txt)
run -i "$T/in" -o "$T/out"
check "nothing written outside" '[ -z "$(ls "$T/victim")" ]'
check "extracted link removed" '[ ! -L "$T/in/a_zip/evil" ] && [ ! -L "$T/in/b_zip/evil" ]'
# Linux unzip extracts note.txt and the link (which incoming then removes);
# macOS unzip refuses a link that points outside and fails the archive, which
# is then copied as it is. Either way nothing is lost.
check "plain file extracted, or the archive copied" '[ -f "$T/out/a_zip/note.txt" ] || cmp -s "$T/in/a.zip" "$T/out/a.zip"'
check "no link in the output" '[ -z "$(find "$T/out" -type l)" ]'
(cd "$T/mk" && zip -q "$T/in/link.7z" note.txt)
run -i "$T/in" -o "$T/out-7z"
check "link from 7z removed" '[ ! -e "$T/in/link_7z/escape" ] && [ ! -L "$T/in/link_7z/escape" ]'
check "removal logged" 'grep -q "link(s) or special file(s) extracted from" "$WORK/stderr"'
check "no extraction folder left behind" '[ -z "$(find "$T/in" -name ".ic-extract-*")" ]'

echo "a link left in an earlier extraction folder is replaced, not followed"
new_home stalelink
T="$WORK/stalelink"; mkdir -p "$T/in/pack_zip" "$T/victim" "$T/mk/sub"
ln -s "$T/victim" "$T/in/pack_zip/sub"
echo x > "$T/mk/sub/x.txt"; (cd "$T/mk" && zip -qr "$T/in/pack.zip" sub)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "nothing written through the link" '[ -z "$(ls "$T/victim")" ]'
check "folder extracted in its place" '[ -f "$T/in/pack_zip/sub/x.txt" ] && [ ! -L "$T/in/pack_zip/sub" ]'
check "extracted file converted" '[ -f "$T/out/pack_zip/sub/x.txt" ]'

echo "a file where the extraction folder goes stops extraction"
new_home notdir
T="$WORK/notdir"; mkdir -p "$T/in" "$T/mk"
echo keep > "$T/in/pack_zip"; echo y > "$T/mk/y.txt"; (cd "$T/mk" && zip -q "$T/in/pack.zip" y.txt)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 1" '[ $status -eq 1 ]'
check "file kept" '[ "$(cat "$T/in/pack_zip")" = keep ]'
check "archive copied instead" 'cmp -s "$T/in/pack.zip" "$T/out/pack.zip"'

echo "zip bombs are refused before extraction"
new_home zipbomb
T="$WORK/zipbomb"; mkdir -p "$T/in" "$T/mk"
echo z > "$T/mk/z.txt"; (cd "$T/mk" && zip -q "$T/in/bomb.zip" z.txt)
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 1" '[ $status -eq 1 ]'
check "refusal logged" 'grep -q "likely a zip bomb" "$WORK/stderr"'
check "nothing extracted" '[ ! -e "$T/in/bomb_zip" ]'
check "archive copied as it is" 'cmp -s "$T/in/bomb.zip" "$T/out/bomb.zip"'

echo "leftover extraction folders are not processed"
new_home leftover
T="$WORK/leftover"; mkdir -p "$T/in/.ic-extract-abc123"
echo l > "$T/in/.ic-extract-abc123/l.txt"; echo k > "$T/in/k.txt"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "leftover skipped" '[ ! -e "$T/out/.ic-extract-abc123" ]'

echo "settings with \\u escapes (Korean paths) are read correctly"
new_home unicode
T="$WORK/unicode"; mkdir -p "$T/사진"
echo k > "$T/사진/k.txt"
cat > "$HOME/.config/incoming/settings.json" <<EOF
{"src_dir_path":"$T/\uc0ac\uc9c4","dst_dir_path":"$T/out \"quoted\"","default_preset_path":".config/incoming/preset/preset.json"}
EOF
run; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "escaped source and destination used" '[ -f "$T/out \"quoted\"/k.txt" ]'

echo "an invalid settings file is reported with its line"
new_home badjson
printf '{\n"src_dir_path":"/tmp",\n"dst_dir_path":"/tmp/x",\n}\n' > "$HOME/.config/incoming/settings.json"
run; status=$?
check "exit status 1" '[ $status -eq 1 ]'
check "line reported" 'grep -q "not valid JSON (line 4" "$WORK/stderr"'

echo "images are turned upright; EXIF removal keeps the colour profile"
new_home orient
T="$WORK/orient"; mkdir -p "$T/in"; echo i > "$T/in/i.png"
: > "$MAGICK_ARGS"
run -i "$T/in" -o "$T/out"
check "auto-orient passed" 'grep -q -- "-auto-orient" "$MAGICK_ARGS"'
check "no profile removal by default" '! grep -q -- "+profile" "$MAGICK_ARGS"'
sed 's/"process_hidden_files_toggle":true/"process_hidden_files_toggle":true,"remove_all_exif_data":true/' \
    "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.tmp" &&
    mv "$WORK/preset.tmp" "$HOME/.config/incoming/preset/preset.json"
: > "$MAGICK_ARGS"
run -i "$T/in" -o "$T/out-noexif"
check "EXIF removed, ICC kept" 'grep -q -- "+profile !icc,\*" "$MAGICK_ARGS"'
check "-strip no longer used" '! grep -q -- " -strip " "$MAGICK_ARGS"'

echo "remove_only_gps_exif_data removes GPS data with exiftool"
new_home gps
sed 's/"process_hidden_files_toggle":true/"process_hidden_files_toggle":true,"remove_only_gps_exif_data":true/' \
    "$HOME/.config/incoming/preset/preset.json" > "$WORK/preset.tmp" &&
    mv "$WORK/preset.tmp" "$HOME/.config/incoming/preset/preset.json"
T="$WORK/gps"; mkdir -p "$T/in" "$T/exiftool-bin"; echo g > "$T/in/g.png"; echo bad > "$T/in/fail-gps.png"
cat > "$T/exiftool-bin/exiftool" <<EOF
#!/bin/sh
for f; do :; done
echo "\$*" >> "$T/exiftool.args"
case "\$f" in *fail-gps*) exit 1 ;; esac
EOF
chmod +x "$T/exiftool-bin/exiftool"
: > "$MAGICK_ARGS"
(PATH="$T/exiftool-bin:$PATH"; export PATH; run -i "$T/in" -o "$T/out"); status=$?
check "exit status 1 (exiftool failed on one image)" '[ $status -eq 1 ]'
check "GPS tags removed" 'grep -q -- "-gps:all= -xmp:gps\*=" "$T/exiftool.args"'
check "image written" '[ -f "$T/out/g.jpg" ]'
check "image whose GPS data stayed is not written" '[ -z "$(find "$T/out" -name "fail-gps*")" ]'
check "other metadata kept" '! grep -q -- "+profile" "$MAGICK_ARGS"'
if ! command -v exiftool >/dev/null 2>&1; then
    : > "$MAGICK_ARGS"
    run -i "$T/in" -o "$T/out-noexiftool"
    check "without exiftool: all EXIF removed instead" 'grep -q -- "+profile !icc,\*" "$MAGICK_ARGS"'
    check "without exiftool: warning" 'grep -q "needs exiftool" "$WORK/stderr"'
fi

echo "images convert in parallel"
new_home imagepool
T="$WORK/imagepool"; mkdir -p "$T/in/sub"
for n in 1 2 3 4 5; do echo "p$n" > "$T/in/p$n.png"; done
echo s > "$T/in/sub/s.png"; echo x > "$T/in/broken.png"
MAGICK_RUNNING="$T/running"; export MAGICK_RUNNING
(MAGICK_SLEEP=1; export MAGICK_SLEEP; run -u -J 3 -i "$T/in" -o "$T/out"); status=$?
check "exit status 1 (one broken image)" '[ $status -eq 1 ]'
check "up to three at once" '[ "$(sort -n "$T/running.count" | tail -1)" -eq 3 ]'
check "every image converted" '[ "$(find "$T/out" -name "*.jpg" | wc -l | tr -d " ")" -eq 6 ]'
check "contents kept apart" '[ "$(cat "$T/out/p4.jpg")" = p4 ] && [ "$(cat "$T/out/sub/s.jpg")" = s ]'
check "converted sources removed" '[ ! -e "$T/in/p1.png" ] && [ ! -e "$T/in/sub/s.png" ]'
check "broken source kept" '[ -f "$T/in/broken.png" ]'
check "no partial files left" '[ -z "$(find "$T/out" -name ".ic-partial-*")" ]'
check "job count logged" 'grep -q "Image jobs: 3 (fixed 3)" "$WORK/stderr"'
rm -f "$T/running.count"
for n in 1 2 3; do echo "q$n" > "$T/in/q$n.png"; done
(MAGICK_SLEEP=1; export MAGICK_SLEEP; run -J 1 -i "$T/in" -o "$T/out-one"); status=$?
check "-J 1 converts one at a time" '[ "$(sort -n "$T/running.count" | tail -1)" -eq 1 ]'
run -J 0 -i "$T/in" -o "$T/out-bad"; status=$?
check "invalid --image_jobs rejected" '[ $status -eq 2 ]'

echo "an interrupted parallel run stops its workers and leaves no partial files"
new_home imageterm
T="$WORK/imageterm"; mkdir -p "$T/in"
for n in 1 2 3 4; do echo "t$n" > "$T/in/t$n.png"; done
MAGICK_RUNNING="$T/running"; export MAGICK_RUNNING
MAGICK_SLEEP=5; export MAGICK_SLEEP
"$BIN" -J 4 -i "$T/in" -o "$T/out" </dev/null >/dev/null 2>"$WORK/stderr" &
pid=$!
waited=0
while [ ! -s "$T/running.count" ] && [ $waited -lt 50 ]; do sleep 0.1; waited=$((waited + 1)); done
sleep 0.5
kill -TERM $pid; wait $pid; status=$?
unset MAGICK_SLEEP
check "exit status 143" '[ $status -eq 143 ]'
check "no partial files left" '[ -z "$(find "$T/out" -name ".ic-partial-*")" ]'
check "nothing half-written under a final name" '[ -z "$(find "$T/out" -name "*.jpg")" ]'
check "sources kept" '[ "$(ls "$T/in" | wc -l | tr -d " ")" -eq 4 ]'

echo "--unlink moves plain files on the same volume instead of copying"
new_home move
T="$WORK/move"; mkdir -p "$T/in/sub" "$T/out"
echo m > "$T/in/sub/m.txt"; echo taken > "$T/out/n.txt"; echo n > "$T/in/n.txt"
inode=$(ls -i "$T/in/sub/m.txt" | awk '{print $1}')
run -u -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "same file moved, not copied" '[ "$(ls -i "$T/out/sub/m.txt" | awk "{print \$1}")" = "$inode" ]'
check "source gone" '[ ! -e "$T/in/sub/m.txt" ]'
check "move reported" 'grep -q "Moved: $T/in/sub/m.txt" "$WORK/stdout"'
check "move shown once" '[ "$(cat "$WORK/stdout" "$WORK/stderr" | grep -c "Moved.*/in/sub/m.txt")" -eq 1 ]'
check "move logged" 'grep -q "Moved source file .*/in/sub/m.txt" "$HOME/.config/log/incoming.log"'
check "existing file not replaced by a move" '[ "$(cat "$T/out/n.txt")" = taken ] && [ "$(cat "$T/out/n (1).txt")" = n ]'
check "no unlink error" '! grep -q "Unable to unlink" "$WORK/stderr"'

echo "--dummy writes placeholders only"
new_home dummy
T="$WORK/dummy"; mkdir -p "$T/in"
echo d > "$T/in/d.png"
run --dummy -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "placeholder written" '[ "$(cat "$T/out/d.png")" = "ic-dummy" ]'

echo "--dry-run shows the plan and changes nothing"
new_home dryrun
T="$WORK/dryrun"; mkdir -p "$T/in/sub" "$T/taken"
echo p > "$T/in/p.png"; echo v > "$T/in/sub/v.mov"; echo n > "$T/in/n.txt"
mkdir -p "$T/zipsrc"; echo z > "$T/zipsrc/z.txt"
(cd "$T/zipsrc" && zip -q "$T/in/pack.zip" z.txt)
before=$(cd "$T/in" && find . | sort)
: > "$MAGICK_ARGS"; rm -f "$WORK/handbrake.args"
run -n -u -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "destination not created" '[ ! -e "$T/out" ]'
check "sources untouched" '[ "$(cd "$T/in" && find . | sort)" = "$before" ]'
check "no converter run" '[ ! -s "$MAGICK_ARGS" ] && [ ! -s "$WORK/handbrake.args" ]'
check "image plan shown" 'grep -q "convert  $T/in/p.png" "$WORK/stdout" && grep -q -- "-> $T/out/p.jpg" "$WORK/stdout"'
check "video plan shown" 'grep -q -- "-> $T/out/sub/v.mp4" "$WORK/stdout"'
check "copy plan shown" 'grep -q "copy     $T/in/n.txt" "$WORK/stdout"'
check "summary shown" 'grep -q "2 to convert, 1 to extract, 1 to copy, 0 skipped" "$WORK/stdout"'
check "unlink note shown" 'grep -q "With --unlink" "$WORK/stdout"'
check "no report written" '[ -z "$(ls "$HOME/.config/log" | grep "^report_")" ]'
check "plan logged" 'grep -q "Dry run: copy" "$HOME/.config/log/incoming.log"'
echo old > "$T/taken/n.txt"
run --dry-run -i "$T/in/n.txt" -o "$T/taken"; status=$?
check "single file: exit status 0" '[ $status -eq 0 ]'
check "planned name avoids an existing file" 'grep -q -- "-> $T/taken/n (1).txt" "$WORK/stdout"'
check "existing file untouched" '[ "$(cat "$T/taken/n.txt")" = old ] && [ ! -e "$T/taken/n (1).txt" ]'

echo "no output given: writes to [IC]<input> next to the input"
new_home nooutput
T="$WORK/nooutput"; mkdir -p "$T/in"; echo q > "$T/in/q.txt"
run -i "$T/in"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "output next to the input" '[ "$(cat "$T/[IC]in/q.txt")" = q ]'
run; status=$?
check "no input: exit status 2" '[ $status -eq 2 ]'
check "no input: says what to do" 'grep -q "No input given" "$WORK/stderr" "$WORK/stdout"'

echo "a VideoToolbox preset still converts where there is no VideoToolbox"
new_home vtfallback
T="$WORK/vtfallback"; mkdir -p "$T/in"; echo v > "$T/in/clip.mov"
if [ "$(uname -s)" != Darwin ]; then
    for pair in vt_h265:x265:24 vt_h265_10bit:x265_10bit:24 vt_h264:x264:22; do
        wanted=${pair#*:}
        echo "{\"PresetList\":[{\"VideoEncoder\":\"${pair%%:*}\"}]}" > "$HOME/.config/incoming/handbrake_preset.json"
        reset_handbrake_log
        run -i "$T/in" -o "$T/out-${pair%%:*}"; status=$?
        check "${pair%%:*}: exit status 0" '[ $status -eq 0 ]'
        check "${pair%%:*} replaced by ${wanted%:*}" \
            'grep -q -- "--encoder ${wanted%:*} --encoder-preset fast --quality ${wanted#*:}\$" "$WORK/handbrake.args"'
    done
    check "replacement is logged" 'log_has "works only on macOS; using x264"'
fi
echo '{"PresetList":[{"VideoEncoder":"nvenc_h265"}]}' > "$HOME/.config/incoming/handbrake_preset.json"
reset_handbrake_log
run -i "$T/in" -o "$T/out-own"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "any other encoder is left alone" '! grep -q -- "--encoder" "$WORK/handbrake.args"'

echo "HandBrake is told which preset to use unless it is marked as default"
new_home hbname
T="$WORK/hbname"; mkdir -p "$T/in"; echo v > "$T/in/clip.mov"
echo '{"PresetList":[{"Folder":true,"PresetName":"Mine","ChildrenArray":[{"PresetName":"My 4K","Default":false,"VideoEncoder":"nvenc_h265"}]}]}' > "$HOME/.config/incoming/handbrake_preset.json"
reset_handbrake_log
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "preset named" 'grep -q -- "--preset My 4K" "$WORK/handbrake.args"'
echo '{"PresetList":[{"PresetName":"Other","VideoEncoder":"x264"},{"PresetName":"Mine","Default":true,"VideoEncoder":"nvenc_h265"}]}' > "$HOME/.config/incoming/handbrake_preset.json"
reset_handbrake_log
run -i "$T/in" -o "$T/out-default"; status=$?
check "default preset: not named" '[ $status -eq 0 ] && ! grep -q -- "--preset " "$WORK/handbrake.args"'
check "default preset: its encoder counts, not the first one's" 'log_has "nvenc_h265"'

# --- ffmpeg engine ----------------------------------------------------------
# ffmpeg [-hwaccel ...] -i file:SRC ... file:OUT : copy SRC to OUT and report
# progress. Arguments go to $FFMPEG_ARGS. By the name of the source:
# broken* fails, hwfail* fails with hardware decoding, short* stops early.
# FFMPEG_OLD: a version from before -fps_mode. FFMPEG_NO: an encoder it lacks.
FFBIN="$WORK/ffbin"; mkdir -p "$FFBIN"
cat > "$FFBIN/ffmpeg" <<'EOF'
#!/bin/sh
case " $* " in
" -version ") echo "ffmpeg version 8.0-custom Copyright (c) 2000-2025 the FFmpeg developers"; exit 0 ;;
*" -encoders "*)
    for name in libx264 libx265 libsvtav1 hevc_videotoolbox h264_videotoolbox aac aac_at ac3 libopus; do
        [ "$name" = "${FFMPEG_NO:-}" ] || echo " V....D $name  description"
    done
    exit 0 ;;
*" -h encoder="*) echo "-prio_speed  prioritize encoding speed"; exit 0 ;;
*" -h long "*) echo "-vsync  set video sync"; [ -n "${FFMPEG_OLD:-}" ] || echo "-fps_mode  set framerate mode"; exit 0 ;;
*cropdetect*)
    printf 'lavfi.cropdetect.x=0\nlavfi.cropdetect.y=%d\nlavfi.cropdetect.w=1920\nlavfi.cropdetect.h=%d\n' \
        "${FFMPEG_BORDER:-0}" $((1080 - 2 * ${FFMPEG_BORDER:-0}))
    exit 0 ;;
esac
echo "$*" >> "$FFMPEG_ARGS"
src=; previous=
for arg; do [ "$previous" = -i ] && src=${arg#file:}; previous=$arg; done
out=${previous#file:}
seconds=9900000
case "${src##*/}" in
broken*) printf partial > "$out"; echo "moov atom is damaged" >&2; echo "Conversion failed!" >&2; exit 1 ;;
hwfail*) case "$*" in *-hwaccel*) echo "hardware refuses" >&2; exit 1 ;; esac ;;
short*) seconds=2000000 ;;
esac
cp "$src" "$out"
printf 'frame=10\nfps=100.0\nout_time_us=%s\nprogress=end\n' "$seconds"
EOF
# ffprobe: the description in $FFPROBE_JSON, after $FFPROBE_SLEEP seconds, or
# the duration of a finished file. $FFPROBE_JSON_OUT describes .mp4 files
# instead, $FFPROBE_JSON_GAP sources named gap*, and with FFPROBE_HANG set a
# .mov file gets no answer.
cat > "$FFBIN/ffprobe" <<'EOF'
#!/bin/sh
[ -n "${FFPROBE_SLEEP:-}" ] && sleep "$FFPROBE_SLEEP"
case "$*" in
*" json "*/gap*) cat "$FFPROBE_JSON_GAP" ;;
*" json "*.mp4) cat "${FFPROBE_JSON_OUT:-$FFPROBE_JSON}" ;;
*" json "*) [ -n "${FFPROBE_HANG:-}" ] && exec sleep 60; cat "$FFPROBE_JSON" ;;
*short*.mp4) echo 2.0 ;;
*) echo 10.0 ;;
esac
EOF
chmod +x "$FFBIN"/*
FFMPEG_ARGS="$WORK/ffmpeg.args"; export FFMPEG_ARGS
run_ffmpeg() {
    : > "$FFMPEG_ARGS"; reset_handbrake_log
    (PATH="$FFBIN:$PATH"; export PATH FFPROBE_JSON; run "$@")
}
has_args() { grep -q -- "$1" "$FFMPEG_ARGS"; }
# video_stream WIDTH HEIGHT RATE [MORE] : a stream as ffprobe describes it
video_stream() {
    printf '{"index":0,"codec_type":"video","codec_name":"h264","width":%s,"height":%s,"pix_fmt":"yuv420p","avg_frame_rate":"%s","color_space":"bt709","color_transfer":"bt709","color_primaries":"bt709"%s}' "$1" "$2" "$3" "${4:-}"
}
probe_json() { echo "{\"format\":{\"duration\":\"10.0\"},\"streams\":[$1]}" > "$2"; }
probe_json "$(video_stream 1920 1080 30/1),{\"index\":1,\"codec_type\":\"audio\",\"codec_name\":\"aac\",\"profile\":\"LC\",\"channels\":2,\"sample_rate\":\"48000\"},{\"index\":2,\"codec_type\":\"audio\",\"codec_name\":\"pcm_s16le\",\"channels\":2,\"sample_rate\":\"48000\"}" "$WORK/plain.json"
FFPROBE_JSON="$WORK/plain.json"
# hb_preset [KEYS] : an x264 preset, or one with other KEYS in front (the first of a kind counts)
hb_preset() {
    cat > "$HOME/.config/incoming/handbrake_preset.json" <<EOF
{"PresetList":[{${1:-}"PresetName":"T","Default":true,"VideoEncoder":"x264","VideoPreset":"fast","VideoQualityType":2,
"VideoQualitySlider":21.5,"VideoFramerate":"auto","VideoFramerateMode":"vfr","VideoProfile":"high","VideoLevel":"4.1",
"FileFormat":"av_mp4","Optimize":true,"ChapterMarkers":true,"MetadataPassthrough":true,"PictureCropMode":2,"PicturePAR":"auto",
"AudioCopyMask":["copy:aac"],"AudioEncoderFallback":"av_aac","AudioTrackSelectionBehavior":"all","AudioLanguageList":["any"],
"AudioList":[{"AudioEncoder":"copy:aac","AudioBitrate":160,"AudioMixdown":"stereo","AudioSamplerate":"auto"}]}]}
EOF
}

echo "ffmpeg engine: follows the HandBrake preset"
new_home ffbasic; hb_preset
T="$WORK/ffbasic"; mkdir -p "$T/in"; echo v > "$T/in/-cl:ip.mov"
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "output written" 'cmp -s "$T/in/-cl:ip.mov" "$T/out/-cl:ip.mp4"'
check "HandBrake not used" '[ ! -s "$WORK/handbrake.args" ]'
check "engine shown" 'grep -qi "ffmpeg" "$WORK/stdout"'
check "encoder, speed and quality" 'has_args "-c:v libx264 .*-preset fast .*-crf 21.5 " && has_args "-profile:v high "'
check "key frames like HandBrake" 'has_args "-g 300 .*-keyint_min 30 "'
check "level limits the bit rate too" 'has_args "vbv-maxrate=62500:vbv-bufsize=78125"'
check "frames keep their times" 'has_args "-enc_time_base:v 1:90000 -fps_mode:v vfr "'
# Like HandBrake, Apple's AAC encoder on macOS and ffmpeg's own elsewhere.
if [ "$(uname -s)" = Darwin ]; then AAC=aac_at; else AAC=aac; fi
check "aac copied, pcm encoded" 'has_args "-map 0:1 -c:a:0 copy " && has_args "-map 0:2 -c:a:1 $AAC "'
check "no filters needed" '! has_args "-filter:v"'
check "metadata, chapters and streaming order" 'has_args "-map_metadata 0 -map_chapters 0 " && has_args "+faststart"'
check "only local files are opened" 'has_args "-protocol_whitelist file "'
(FFMPEG_OLD=1; export FFMPEG_OLD; run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/out-old"); status=$?
check "older ffmpeg: uses the older option" '[ $status -eq 0 ] && has_args "-vsync vfr " && ! has_args "fps_mode"'
run_ffmpeg -i "$T/in" -o "$T/out-hb"; status=$?
check "HandBrake is the default engine" '[ $status -eq 0 ] && [ -s "$WORK/handbrake.args" ] && [ ! -s "$FFMPEG_ARGS" ]'
run_ffmpeg -e vlc -i "$T/in" -o "$T/out-bad"; status=$?
check "unknown engine: exit status 2" '[ $status -eq 2 ] && [ ! -e "$T/out-bad/-cl:ip.mp4" ]'
video_settings '"video_engine":"ffmpeg",'
run_ffmpeg -i "$T/in" -o "$T/out-set"; status=$?
check "video_engine ffmpeg selects ffmpeg" '[ $status -eq 0 ] && [ -s "$FFMPEG_ARGS" ] && [ ! -s "$WORK/handbrake.args" ]'
run_ffmpeg -e handbrake -i "$T/in" -o "$T/out-option"; status=$?
check "the option overrides the setting" '[ $status -eq 0 ] && [ ! -s "$FFMPEG_ARGS" ] && [ -s "$WORK/handbrake.args" ]'

echo "ffmpeg engine: its own settings need nothing from HandBrake"
new_home ffown; rm "$HOME/.config/incoming/handbrake_preset.json"
T="$WORK/ffown"; mkdir -p "$T/in"; echo v > "$T/in/c.mov"
video_settings '"video_engine":"ffmpeg","ffmpeg":{"codec":"h264","bit_depth":10,"software_quality":19,"software_speed":"slow","max_width":1280,"max_height":720,"max_frame_rate":24,"audio_bitrate":128},'
run_ffmpeg -i "$T/in" -o "$T/o1"; status=$?
check "converts without HandBrake" '[ $status -eq 0 ] && [ -f "$T/o1/c.mp4" ] && [ ! -s "$WORK/handbrake.args" ]'
check "codec, quality and speed" 'has_args "-c:v libx264 -pix_fmt yuv420p10le -preset slow -crf 19 "'
check "limits" 'has_args "fps=24.000000,scale=1280:720:"'
check "audio bit rate" 'has_args "-b:a:1 128k"'
check "settings file shown" 'grep -q "with ffmpeg, settings: \[$HOME/.config/incoming/preset/preset.json\]" "$WORK/stdout"'
echo 'not json' > "$HOME/.config/incoming/handbrake_preset.json"
run_ffmpeg -i "$T/in" -o "$T/o2"; status=$?
check "a broken HandBrake preset does not matter" '[ $status -eq 0 ] && [ -f "$T/o2/c.mp4" ] && ! log_has "not valid JSON"'
hb_preset
sed 's/"ffmpeg":{[^}]*},//' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/travel.json"
run_ffmpeg -p travel -i "$T/in" -o "$T/o3"
check "-p with a HandBrake preset replaces the settings" 'has_args "-crf 21.5 "'
rm "$HOME/.config/incoming/handbrake_preset.json"
run_ffmpeg -p travel -i "$T/in" -o "$T/o4"; status=$?
check "no settings at all: H.265 built in" '[ $status -eq 0 ] && [ -f "$T/o4/c.mp4" ] && has_args "-c:v [a-z]*\(265\|hevc\)"'
sed 's/"h264"/"vp9"/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/vp9.json"
run_ffmpeg -p vp9 -i "$T/in" -o "$T/o5"; status=$?
check "unknown codec: fails and says why" '[ $status -eq 1 ] && log_has "codec must be h264, h265 or av1" && [ ! -s "$FFMPEG_ARGS" ]'

echo "ffmpeg engine: picture and encoder settings"
new_home ffpicture
T="$WORK/ffpicture"; mkdir -p "$T/in"; echo v > "$T/in/c.mov"
hb_preset '"PictureWidth":1280,"PictureHeight":720,"VideoFramerate":"30","VideoFramerateMode":"pfr",'
FFPROBE_JSON="$WORK/60.json"; probe_json "$(video_stream 3840 2160 60/1)" "$FFPROBE_JSON"
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o1"
check "limits size and frame rate" 'has_args "-filter:v fps=30.000000,scale=1280:720:flags=lanczos+accurate_rnd " && has_args "-g 300 "'
FFPROBE_JSON="$WORK/portrait.json"; probe_json "$(video_stream 3840 2160 30/1 ',"side_data_list":[{"rotation":-90}]')" "$FFPROBE_JSON"
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o1p"
check "portrait: each side limited on its own, like HandBrake" 'has_args "scale=1280:720:"'
hb_preset '"PictureWidth":1280,"PictureHeight":720,"PicturePAR":"off",'
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o1s"
check "portrait with square pixels: keeps its shape" 'has_args "scale=406:720:"'
hb_preset '"PictureWidth":1280,"PictureHeight":720,"VideoFramerate":"30","VideoFramerateMode":"pfr",'
FFPROBE_JSON="$WORK/24.json"; probe_json "$(video_stream 640 480 24000/1001)" "$FFPROBE_JSON"
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o2"
check "smaller sources are left alone" '! has_args "-filter:v"'
FFPROBE_JSON="$WORK/plain.json"; hb_preset '"PictureCropMode":0,'
(FFMPEG_BORDER=140; export FFMPEG_BORDER; run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o3")
check "black borders cut off" 'has_args "-filter:v crop=1920:800:0:140 "'
FFPROBE_JSON="$WORK/interlaced.json"
echo '{"format":{"duration":"10"},"streams":[{"index":0,"codec_type":"video","width":720,"height":576,"pix_fmt":"yuv420p","field_order":"tt","sample_aspect_ratio":"64:45","avg_frame_rate":"25/1"}]}' > "$FFPROBE_JSON"
hb_preset '"PictureDeinterlaceFilter":"decomb","PictureCombDetectPreset":"default",'
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o4"
check "interlaced source deinterlaced" 'has_args "bwdif=mode=send_frame:deint=interlaced"'
check "missing color description filled in" 'has_args "setparams=color_primaries=bt470bg:color_trc=bt709:colorspace=smpte170m"'
FFPROBE_JSON="$WORK/plain.json"; hb_preset '"VideoEncoder":"x265_10bit","VideoQualitySlider":24,"VideoProfile":"auto","VideoLevel":"auto","VideoOptionExtra":"aq-mode=3",'
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o5"
check "10-bit HEVC with extra options" 'has_args "-c:v libx265 -pix_fmt yuv420p10le " && has_args "x265-params [^ ]*aq-mode=3" && has_args "-tag:v hvc1"'
hb_preset '"VideoEncoder":"svt_av1","VideoPreset":"8","VideoProfile":"auto","VideoLevel":"auto",'
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o6"
check "AV1" 'has_args "-c:v libsvtav1 " && has_args "-preset 8 " && has_args "svtav1-params tune=0"'
hb_preset '"VideoEncoder":"vt_h265","VideoPreset":"speed","VideoQualitySlider":55,"VideoProfile":"auto","VideoLevel":"auto",'
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o7"
if [ "$(uname -s)" = Darwin ]; then
    check "VideoToolbox, frames stay on the media engine" \
        'has_args "-hwaccel videotoolbox -hwaccel_output_format videotoolbox_vld .*-c:v hevc_videotoolbox .*-prio_speed 1 -bf 2 -g 301 "'
    echo v > "$T/in/hwfail.mov"
    run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o8"; status=$?
    check "failed hardware decoding is repeated in software" '[ $status -eq 0 ] && [ -f "$T/o8/hwfail.mp4" ] && log_has "trying again in software"'
else
    check "VideoToolbox replaced by x265" 'has_args "-c:v libx265 .*-preset fast .*-crf 24 "'
fi

echo "ffmpeg engine: never replaced by HandBrake"
new_home ffstrict; hb_preset; FFPROBE_JSON="$WORK/plain.json"
T="$WORK/ffstrict"; mkdir -p "$T/in"; echo v > "$T/in/c.mov"
used_handbrake() { [ -f "$1/c.mp4" ] && [ -s "$WORK/handbrake.args" ] && [ ! -s "$FFMPEG_ARGS" ]; }
used_ffmpeg() { [ -f "$1/c.mp4" ] && [ ! -s "$WORK/handbrake.args" ] && [ -s "$FFMPEG_ARGS" ]; }
(FFMPEG_NO=libx264; export FFMPEG_NO; run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o1"); status=$?
check "encoder missing: fails and says why" '[ $status -eq 1 ] && log_has "has no encoder for" && [ ! -s "$WORK/handbrake.args" ]'
hb_preset '"PictureDenoiseFilter":"nlmeans","PictureDenoisePreset":"light",'; run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o2"
check "filter only HandBrake has: left out and named" 'used_ffmpeg "$T/o2" && log_has "cannot apply PictureDenoiseFilter"'
hb_preset '"VideoEncoder":"nvenc_h265",'; run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/o3"
check "encoder with no equivalent: x265" 'used_ffmpeg "$T/o3" && has_args "-c:v libx265 .*-crf 24 " && log_has "no encoder .nvenc_h265., only libx265"'
hb_preset
mkdir -p "$T/bin"; cp "$FAKEBIN/HandBrakeCLI" "$T/bin/"
(PATH="$T/bin"; export PATH; run -e ffmpeg -i "$T/in" -o "$T/o4"); status=$?
check "ffmpeg not installed" '[ $status -eq 1 ] && [ ! -e "$T/o4/c.mp4" ] && log_has "not both installed"'

echo "HandBrake engine: ffmpeg stands in when HandBrake is not installed"
new_home hbmissing; hb_preset; video_settings '"video_engine":"handbrake","ffmpeg":{"codec":"h265"},'
T="$WORK/hbmissing"; mkdir -p "$T/in" "$T/bin"; echo v > "$T/in/c.mov"
for tool in sh cp cat; do ln -s "$(command -v $tool)" "$T/bin/$tool"; done
(PATH="$T/bin"; export PATH; run -i "$T/in" -o "$T/o1"); status=$?
check "neither installed: fails and says why" '[ $status -eq 1 ] && log_has "HandBrakeCLI is not installed, so"'
cp "$FFBIN/ffmpeg" "$FFBIN/ffprobe" "$T/bin/"
reset_handbrake_log; : > "$FFMPEG_ARGS"
(PATH="$T/bin"; export PATH FFPROBE_JSON; run -i "$T/in" -o "$T/o2"); status=$?
check "ffmpeg used, with the HandBrake preset" '[ $status -eq 0 ] && used_ffmpeg "$T/o2" && has_args "-c:v libx264 .*-crf 21.5 " && log_has "not installed; using ffmpeg"'

echo "HandBrake engine: ffmpeg converts videos whose audio has gaps"
new_home audiogap; hb_preset; FFPROBE_JSON="$WORK/plain.json"
T="$WORK/audiogap"; mkdir -p "$T/in"; echo v > "$T/in/gap.mov"; echo v > "$T/in/c.mov"
FFPROBE_JSON_GAP="$WORK/gap.json"; export FFPROBE_JSON_GAP
# gap_audio PROFILE SECONDS FRAMES : a 48 kHz AAC track that claims SECONDS but holds FRAMES
gap_audio() {
    probe_json "$(video_stream 1920 1080 30/1),{\"index\":1,\"codec_type\":\"audio\",\"codec_name\":\"aac\",\"profile\":\"$1\",\"channels\":2,\"sample_rate\":\"48000\",\"duration\":\"$2\",\"nb_frames\":\"$3\"}" "$FFPROBE_JSON_GAP"
}
gap_audio LC 312.0 14063
run_ffmpeg -i "$T/in" -o "$T/o1"; status=$?
check "exit status 0, both converted" '[ $status -eq 0 ] && [ -f "$T/o1/gap.mp4" ] && [ -f "$T/o1/c.mp4" ]'
check "gaps: converted with ffmpeg, audio copied" 'has_args "/gap.mov .*-c:a:0 copy " && ! grep -q "/gap.mov" "$WORK/handbrake.args"'
check "gaps: HandBrake preset applies" 'has_args "-c:v libx264 .*-crf 21.5 "'
check "gaps: says why" 'log_has "gap.mov. has gaps of 12.0 s in its audio.*ffmpeg"'
check "no gaps: still HandBrake" 'grep -q "/c.mov" "$WORK/handbrake.args" && ! has_args "/c.mov"'
gap_audio LC 300.0 14060
run_ffmpeg -i "$T/in" -o "$T/o2"
check "a few frames less are no gap" '[ ! -s "$FFMPEG_ARGS" ]'
gap_audio HE-AAC 300.0 7032
run_ffmpeg -i "$T/in" -o "$T/o3"
check "HE-AAC frames are twice as long" '[ ! -s "$FFMPEG_ARGS" ]'
gap_audio LC 312.0 14063
(FFMPEG_NO=libx264; export FFMPEG_NO; run_ffmpeg -i "$T/in/gap.mov" -o "$T/o4"); status=$?
check "ffmpeg cannot convert: HandBrake does, with a warning" \
    '[ $status -eq 0 ] && [ -f "$T/o4/gap.mp4" ] && [ -s "$WORK/handbrake.args" ] && log_has "sound .*may not match its picture"'
sed 's/"AudioEncoder":"copy:aac"/"AudioEncoder":"av_aac"/' "$HOME/.config/incoming/handbrake_preset.json" > "$WORK/hb.new"
cp "$WORK/hb.new" "$HOME/.config/incoming/handbrake_preset.json"
run_ffmpeg -i "$T/in/gap.mov" -o "$T/o5"
check "audio not copied: HandBrake keeps the gaps itself" '[ ! -s "$FFMPEG_ARGS" ] && [ -s "$WORK/handbrake.args" ]'

echo "ffmpeg engine: failures keep the source"
new_home fffail; hb_preset
T="$WORK/fffail"; mkdir -p "$T/in"
for name in broken short good; do echo "$name" > "$T/in/$name.mov"; done
run_ffmpeg -e ffmpeg -u -i "$T/in" -o "$T/out"; status=$?
check "non-zero exit" '[ $status -ne 0 ]'
check "failed: source kept, no output" '[ -f "$T/in/broken.mov" ] && [ ! -e "$T/out/broken.mp4" ]'
check "failed: reason logged" 'log_has "ffmpeg process failed: moov atom is damaged"'
check "ended early: source and output kept" '[ -f "$T/in/short.mov" ] && [ -f "$T/out/short.mp4" ] && log_has "lasts 2.0 s but its source lasts 10.0 s"'
check "converted: source removed" '[ ! -e "$T/in/good.mov" ] && [ -f "$T/out/good.mp4" ]'
check "no partial files left" '[ -z "$(find "$T/out" -name ".ic-partial-*")" ]'
FFPROBE_JSON="$WORK/novideo.json"; probe_json '{"index":0,"codec_type":"video","width":500,"height":500,"disposition":{"attached_pic":1}}' "$FFPROBE_JSON"
run_ffmpeg -e ffmpeg -i "$T/in/broken.mov" -o "$T/out2"; status=$?
check "no video in the file: says so" '[ $status -ne 0 ] && log_has "ffprobe finds no readable video" && [ ! -s "$FFMPEG_ARGS" ]'
FFPROBE_JSON="$WORK/plain.json"; export FFPROBE_JSON; : > "$FFMPEG_ARGS"
mkdir -p "$T/stop"; echo v > "$T/stop/c.mov"
(PATH="$FFBIN:$PATH"; FFPROBE_SLEEP=2; export PATH FFPROBE_SLEEP; exec "$BIN" -e ffmpeg -u -i "$T/stop" -o "$T/out3") >/dev/null 2>&1 </dev/null &
pid=$!; sleep 1; kill -TERM $pid; wait $pid; status=$?
check "stopped while reading the source: exit status 143" '[ $status -eq 143 ]'
check "stopped: nothing encoded, source kept" '[ ! -s "$FFMPEG_ARGS" ] && [ -f "$T/stop/c.mov" ]'

echo "video details: the source, the settings and the result"
# sized FILE BYTES : a file of zeros; at 10 seconds, 1250000 bytes are 1.0 Mbps
sized() { head -c "$2" /dev/zero > "$1"; }
shows() { grep -qxF -- "  $1" "$WORK/stdout"; }
T="$WORK/details"; mkdir -p "$T/in" "$T/bin"; sized "$T/in/c.mov" 2500000
# ffprobe that hangs on the source: runs in the background, checked last
(new_home detailslow; hb_preset
 PATH="$FFBIN:$PATH"; FFPROBE_JSON="$WORK/plain.json"; FFPROBE_HANG=1; export PATH FFPROBE_JSON FFPROBE_HANG
 exec "$BIN" -i "$T/in" -o "$T/hang") > "$T/hang.stdout" 2>/dev/null </dev/null &
hang_pid=$!
new_home details; hb_preset
FFPROBE_JSON="$WORK/plain.json"
FFPROBE_JSON_OUT="$WORK/out.json"; export FFPROBE_JSON_OUT
probe_json '{"index":0,"codec_type":"video","codec_name":"hevc","width":1280,"height":720,"pix_fmt":"yuv420p10le","avg_frame_rate":"24/1"}' "$FFPROBE_JSON_OUT"
for engine in handbrake ffmpeg; do
    run_ffmpeg -e $engine -i "$T/in" -o "$T/$engine"; status=$?
    check "$engine: source" '[ $status -eq 0 ] && shows "ASIS  H.264 | 1920x1080 | 30 fps | 2.0 Mbps | 2.38 MB"'
    check "$engine: settings" 'shows "TOBE  H.264 | 1920x1080 | 30 fps | CRF 21.5"'
    check "$engine: result, read from the finished file" \
        'shows "H.264 -> H.265 10-bit | 1920x1080 -> 1280x720 | 30 -> 24 fps | 2.0 -> 2.0 Mbps | 2.38 MB -> 2.38 MB (0%)"'
done
check "all three in the log" 'log_has "Video ASIS .*c.mov.: H.264" && log_has "Video TOBE .*c.mov.: H.264" && log_has "Video result .*c.mp4.: H.264 -> H.265"'
check "result in the report" 'grep -q "^    H.264 -> H.265 10-bit | 1920x1080 -> 1280x720 " "$HOME"/.config/log/report_*.txt'
unset FFPROBE_JSON_OUT
# A converter whose output has a size of its own.
cat > "$T/bin/HandBrakeCLI" <<'EOF'
#!/bin/sh
[ "$1" = --version ] && { echo "HandBrake 1.11.2"; exit 0; }
head -c "$HB_OUT_BYTES" /dev/zero > "$4"
EOF
chmod +x "$T/bin/HandBrakeCLI"
run_sized() { (PATH="$T/bin:$FFBIN:$PATH"; HB_OUT_BYTES=$1; export PATH FFPROBE_JSON HB_OUT_BYTES; run -i "$T/in" -o "$T/sized"); }
run_sized 1000000
check "smaller result" 'shows "H.264 -> H.264 | 1920x1080 | 2.0 Mbps -> 800 kbps | 2.38 MB -> 976.56 KB (-60%)"'
run_sized 2800000
check "larger result" 'shows "H.264 -> H.264 | 1920x1080 | 2.0 -> 2.2 Mbps | 2.38 MB -> 2.67 MB (+12%)"'
run_sized 10
check "nothing but an empty file is -100%" 'grep -q "^  H.264 -> .*(-99%)$" "$WORK/stdout"'

FFPROBE_JSON="$WORK/60.json"
hb_preset '"PictureWidth":1920,"PictureHeight":1080,"VideoFramerate":"30","VideoFramerateMode":"pfr","PictureCropMode":0,"VideoEncoder":"x265_10bit","VideoQualityType":1,"VideoAvgBitrate":6000,'
run_ffmpeg -i "$T/in" -o "$T/limits"
check "HandBrake: limits, not a guessed picture" 'shows "TOBE  H.265 10-bit | max 1920x1080 | black borders cropped | max 30 fps | average 6.0 Mbps"'
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/exact"
check "ffmpeg: the picture it encodes" 'shows "TOBE  H.265 10-bit | 1920x1080 | 30 fps | average 6.0 Mbps"'
hb_preset '"PictureWidth":1280,"VideoFramerate":"30","VideoFramerateMode":"vfr","VideoEncoder":"nvenc_av1","VideoQualitySlider":35,'
run_ffmpeg -i "$T/in" -o "$T/width"
check "HandBrake: one limit, variable frame rate kept" 'shows "TOBE  AV1 | max width 1280 | 60 fps | quality 35"'
hb_preset '"PictureForceWidth":640,'
run_ffmpeg -i "$T/in" -o "$T/forced"
check "HandBrake: a size only it can work out" 'shows "TOBE  H.264 | size set by the preset | 60 fps | CRF 21.5"'
hb_preset '"PictureCropMode":3,"PictureTopCrop":140,"PictureBottomCrop":140,'
run_ffmpeg -i "$T/in" -o "$T/custom"
check "HandBrake: fixed borders" 'shows "TOBE  H.264 | 3840x1880 | 60 fps | CRF 21.5"'
hb_preset '"VideoEncoder":"vt_h265","VideoQualitySlider":50,'
run_ffmpeg -i "$T/in" -o "$T/vt"
if [ "$(uname -s)" != Darwin ]; then quality="CRF 24"
elif [ "$(uname -m)" = arm64 ]; then quality="quality 50"
else quality="average 6.0 Mbps"; fi
check "HandBrake: the encoder really used" 'shows "TOBE  H.265 | 3840x2160 | 60 fps | $quality"'

hb_preset
run -i "$T/in" -o "$T/unreadable"; status=$?
check "source ffprobe cannot read: converted, sizes only" \
    '[ $status -eq 0 ] && shows "ASIS  2.38 MB" && shows "TOBE  H.264 | CRF 21.5" && shows "2.38 MB -> 2.38 MB (0%)"'
FFPROBE_JSON="$WORK/norate.json"; probe_json "$(video_stream 1920 1080 0/0)" "$FFPROBE_JSON"
run_ffmpeg -i "$T/in" -o "$T/norate"
check "unknown frame rate left out" 'shows "ASIS  H.264 | 1920x1080 | 2.0 Mbps | 2.38 MB" && shows "TOBE  H.264 | 1920x1080 | CRF 21.5"'
FFPROBE_JSON="$WORK/plain.json"
echo '{}' > "$HOME/.config/incoming/handbrake_preset.json"
run_ffmpeg -i "$T/in" -o "$T/nopreset"; status=$?
check "preset without an encoder: no settings shown" '[ $status -eq 0 ] && grep -q "^  ASIS  " "$WORK/stdout" && ! grep -q "TOBE" "$WORK/stdout"'
hb_preset
for tool in sh head; do ln -s "$(command -v $tool)" "$T/bin/$tool"; done
(PATH="$T/bin"; HB_OUT_BYTES=2500000; export PATH HB_OUT_BYTES; run -i "$T/in" -o "$T/without"); status=$?
check "ffprobe not installed: converted, sizes only" \
    '[ $status -eq 0 ] && [ -f "$T/without/c.mp4" ] && shows "ASIS  2.38 MB" && shows "2.38 MB -> 2.38 MB (0%)"'
mkdir -p "$T/bad"; echo v > "$T/bad/broken.mov"
run_ffmpeg -i "$T/bad" -o "$T/badout"; status=$?
check "failed video: no result" '[ $status -eq 1 ] && grep -q "FAILED broken.mov" "$WORK/stdout" && ! grep -q -- "^  H.264 -> " "$WORK/stdout"'
mkdir -p "$T/many"; for n in 1 2 3 4; do sized "$T/many/v$n.mov" 2500000; done
run_ffmpeg -j 3 -i "$T/many" -o "$T/manyout"; status=$?
check "several at once: source and settings follow their start" \
    '[ $status -eq 0 ] && [ "$(grep -A1 "Encoding: v" "$WORK/stdout" | grep -c "^  ASIS  H.264 ")" -eq 4 ] && [ "$(grep -A1 "^  ASIS" "$WORK/stdout" | grep -c "^  TOBE  H.264 ")" -eq 4 ]'
check "several at once: result follows its end" '[ "$(grep -A1 "DONE v" "$WORK/stdout" | grep -c "^  H.264 -> ")" -eq 4 ]'
run_ffmpeg --dummy -i "$T/many" -o "$T/dummyout"; status=$?
check "--dummy reads no video" '[ $status -eq 0 ] && ! grep -q "ASIS" "$WORK/stdout"'
wait $hang_pid; status=$?
check "ffprobe hangs: given up, converted all the same" '[ $status -eq 0 ] && [ -f "$T/hang/c.mp4" ] && grep -qx "  ASIS  2.38 MB" "$T/hang.stdout"'

echo "image details: a summary on screen, every image in the log and report"
new_home images
T="$WORK/images"; mkdir -p "$T/in/sub"
sized "$T/in/a.jpg" 1000; sized "$T/in/sub/b.JPEG" 1000; sized "$T/in/shrink.png" 1000; sized "$T/in/c.tif" 1000
for n in 1 2 3 4 5 6 7; do sized "$T/in/grow$n.png" ${n}00; done
for jobs in 1 4; do
    run -J $jobs -i "$T/in" -o "$T/out$jobs"; status=$?
    check "$jobs at once: settings shown first" \
        '[ $status -eq 0 ] && [ "$(grep -A1 -x "Image Process (total: 11, jobs: $jobs)" "$WORK/stdout" | tail -1)" = "  TOBE  JPEG | quality 85" ]'
    check "$jobs at once: a line for each format" \
        'shows "JPEG -> JPEG |  2 files | 1.95 KB -> 1.95 KB (0%)" && shows "PNG -> JPEG  |  8 files | 3.71 KB -> 5.96 KB (+61%)" && shows "TIFF -> JPEG |  1 file  | 1000.00 B -> 1000.00 B (0%)"'
    check "$jobs at once: total" 'shows "Total        | 11 files | 6.64 KB -> 8.89 KB (+34%)"'
    check "$jobs at once: the five that grew most, and how many more" \
        '[ "$(grep -A6 -x "  Larger than the source: 7 files" "$WORK/stdout" | sed "s/ |.*//; s/^ *//" | tr "\n" " ")" = "Larger than the source: 7 files grow7.png grow6.png grow5.png grow4.png grow3.png and 2 more, see the report " ]'
    check "$jobs at once: sizes of one that grew" 'shows "  grow7.png | 700.00 B -> 1.37 KB (+100%)"'
done
check "every image in the report" '[ "$(grep -h "^    [A-Z]* -> JPEG | " "$HOME"/.config/log/report_*.txt | wc -l | tr -d " ")" -eq 22 ] && grep -qE "^    PNG -> JPEG \| 4032x3024 \| 1000.00 B -> 500.00 B \(-50%\) \| <?[0-9.]+s$" "$HOME"/.config/log/report_*.txt'
check "every image in the log" 'log_has "Image result .*/shrink.jpg.: PNG -> JPEG | 4032x3024 | "'
mkdir -p "$T/two"; sized "$T/two/x.jpg" 1000; sized "$T/two/y.jpg" 1000
run -i "$T/two" -o "$T/twoout"
check "one format: no total, nothing larger" 'shows "JPEG -> JPEG | 2 files | 1.95 KB -> 1.95 KB (0%)" && ! grep -q "^  Total\|Larger than" "$WORK/stdout"'
IDENTIFY_ARGS="$WORK/identify.args"; export IDENTIFY_ARGS; : > "$IDENTIFY_ARGS"
run -i "$T/in/shrink.png" -o "$T/single"; status=$?
check "a single image is shown itself" '[ $status -eq 0 ] && shows "PNG -> JPEG | 4032x3024 | 1000.00 B -> 500.00 B (-50%)" && ! grep -q "files |" "$WORK/stdout"'
check "sizes read with limits and named decoders" 'grep -q -e "-limit memory 2GiB .*-ping .* png:$T/in/shrink.png jpeg:$T/single/.ic-partial-" "$IDENTIFY_ARGS"'
(IDENTIFY_OUT='4032 3024\n3024 4032\n'; export IDENTIFY_OUT; run -i "$T/in/a.jpg" -o "$T/turned")
check "turned upright" 'shows "JPEG -> JPEG | 4032x3024 -> 3024x4032 | 1000.00 B -> 1000.00 B (0%)"'
(IDENTIFY_OUT='10 20\n30 40\n50 60\n'; export IDENTIFY_OUT; run -i "$T/in/c.tif" -o "$T/pages")
check "several pages: first of the source, last of the result" 'shows "TIFF -> JPEG | 10x20 -> 50x60 | 1000.00 B -> 1000.00 B (0%)"'
for answer in fail '10 20\n' 'what\never\n' '0 0\n0 0\n'; do
    (IDENTIFY_OUT=$answer; export IDENTIFY_OUT; run -J 4 -i "$T/two" -o "$T/unknown"); status=$?
    check "sizes unknown ($answer): converted all the same" \
        '[ $status -eq 0 ] && grep -q "^    JPEG -> JPEG | 1000.00 B -> 1000.00 B (0%) | [<0-9.]*s$" "$(ls -t "$HOME"/.config/log/report_*.txt | head -1)"'
    rm "$HOME"/.config/log/report_*.txt
done
mkdir -p "$T/im6"
for tool in sh cp cat wc head; do ln -s "$(command -v $tool)" "$T/im6/$tool"; done
cp "$FAKEBIN/convert" "$FAKEBIN/identify" "$T/im6/"
(PATH="$T/im6"; export PATH; run -i "$T/in/shrink.png" -o "$T/im6out"); status=$?
check "ImageMagick 6: identify" '[ $status -eq 0 ] && shows "PNG -> JPEG | 4032x3024 | 1000.00 B -> 500.00 B (-50%)"'
mkdir -p "$T/some"; sized "$T/some/a.jpg" 1000; sized "$T/some/broken.jpg" 1000; sized "$T/some/shrink.jpg" 1000
run -i "$T/some" -o "$T/someout"; status=$?
check "failed images are not counted" '[ $status -eq 1 ] && shows "JPEG -> JPEG | 2 files | 1.95 KB -> 1.46 KB (-25%)"'
run -i "$T/some/broken.jpg" -o "$T/failout"; status=$?
check "nothing converted: no summary" '[ $status -eq 1 ] && ! grep -q -- "^  JPEG -> " "$WORK/stdout"'
run --dummy -i "$T/in" -o "$T/dummyout"
check "--dummy: no details" '! grep -q "TOBE\|JPEG ->" "$WORK/stdout"'
sed 's/"output_ext":".jpg"/"output_ext":".png"/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/png.json"
run -p png -i "$T/two" -o "$T/pngout"
check "a format without loss has no quality" 'shows "TOBE  PNG" && shows "JPEG -> PNG | 2 files | 1.95 KB -> 1.95 KB (0%)"'
sed 's/"image_process_toggle":true/"image_process_toggle":false/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/off.json"
run -p off -i "$T/two" -o "$T/offout"
check "image processing off: no details" '! grep -q "Image Process (\|TOBE" "$WORK/stdout"'

echo "the original is used when its conversion is larger"
new_home keep
T="$WORK/keep"; mkdir -p "$T/in/sub"
for name in grow1.jpg grow2.JPEG sub/shrink.jpg grow3.png same.jpg; do sized "$T/in/$name" 1000; done
printf x >> "$T/in/grow1.jpg"; chmod 640 "$T/in/grow1.jpg"; touch -t 202001020304 "$T/in/grow1.jpg"
no_partials() { [ -z "$(find "$1" -name ".ic-partial-*")" ]; }
for jobs in 1 4; do
    run -J $jobs -i "$T/in" -o "$T/out$jobs"; status=$?
    check "$jobs at once: original, with its date" \
        '[ $status -eq 0 ] && cmp -s "$T/in/grow1.jpg" "$T/out$jobs/grow1.jpg" && [ -z "$(find "$T/out$jobs/grow1.jpg" -newer "$T/in/grow1.jpg")" ] && no_partials "$T/out$jobs"'
    check "$jobs at once: named like a conversion" '[ -f "$T/out$jobs/grow2.jpg" ] && [ ! -f "$T/out$jobs/grow2.JPEG" ]'
    check "$jobs at once: smaller, or another format: converted" \
        '[ "$(wc -c < "$T/out$jobs/sub/shrink.jpg")" -eq 500 ] && [ "$(wc -c < "$T/out$jobs/grow3.jpg")" -eq 2000 ]'
    check "$jobs at once: said in the summary" 'shows "Original kept, as converting made it larger: 2 files" && shows "Larger than the source: 1 file"'
done
check "report" 'grep -q "^    JPEG | 4032x3024 | 1000.00 B | original kept, converted it would be 1.95 KB | " "$HOME"/.config/log/report_*.txt'
cp -R "$T/in" "$T/moved"; run -u -i "$T/moved" -o "$T/outu"; status=$?
check "--unlink: source gone, original in the output" '[ $status -eq 0 ] && [ ! -e "$T/moved/grow1.jpg" ] && cmp -s "$T/in/grow1.jpg" "$T/outu/grow1.jpg"'
PRESET="$HOME/.config/incoming/preset/preset.json"; cp "$PRESET" "$T/preset"
sed 's/"output_quality":85/&,"remove_all_exif_data":true/' "$T/preset" > "$PRESET"
run -i "$T/in" -o "$T/outexif"
check "metadata to be removed: always converted" '[ "$(wc -c < "$T/outexif/grow2.jpg")" -eq 2000 ]'
sed 's/^{/{"keep_original_if_larger":false,/' "$T/preset" > "$PRESET"
run -i "$T/in" -o "$T/outoff"
check "turned off" '[ "$(wc -c < "$T/outoff/grow2.jpg")" -eq 2000 ]'

echo "a video keeps its original when the conversion is larger"
new_home keepvideo; hb_preset
T="$WORK/keepvideo"; mkdir -p "$T/in" "$T/mov"; sized "$T/in/c.mp4" 2500000; sized "$T/mov/c.mov" 2500000
grown() { (PATH="$WORK/details/bin:$FFBIN:$PATH"; HB_OUT_BYTES=2800000; export PATH HB_OUT_BYTES FFPROBE_JSON FFPROBE_JSON_OUT; run "$@"); }
FFPROBE_JSON="$WORK/plain.json"; FFPROBE_JSON_OUT="$WORK/plain.json"
grown -i "$T/in" -o "$T/out"; status=$?
check "original used" '[ $status -eq 0 ] && cmp -s "$T/in/c.mp4" "$T/out/c.mp4" && no_partials "$T/out"'
check "and said" 'shows "H.264 | 1920x1080 | 30 fps | 2.0 Mbps | 2.38 MB | original kept, converted it would be 2.67 MB"'
grown -i "$T/mov" -o "$T/outmov"
check "another container: converted" '[ "$(wc -c < "$T/outmov/c.mp4")" -eq 2800000 ]'
cp -R "$T/in" "$T/moved"; grown -u -i "$T/moved" -o "$T/outu"; status=$?
check "--unlink: source gone, original in the output" '[ $status -eq 0 ] && [ ! -e "$T/moved/c.mp4" ] && cmp -s "$T/in/c.mp4" "$T/outu/c.mp4"'
mkdir -p "$T/gap"; cp "$T/in/c.mp4" "$T/gap/gap.mp4" # for the ffprobe above, which tells a source from its output by name
FFPROBE_JSON_GAP="$T/vp9.json"; export FFPROBE_JSON_GAP; sed 's/h264/vp9/' "$WORK/plain.json" > "$FFPROBE_JSON_GAP"
grown -i "$T/gap" -o "$T/outvp9"
check "another format than H.264: converted" '[ "$(wc -c < "$T/outvp9/gap.mp4")" -eq 2800000 ]'
probe_json "$(video_stream 3840 2160 30/1)" "$FFPROBE_JSON_GAP"
grown -i "$T/gap" -o "$T/outsmall"
check "a picture made smaller: converted" '[ "$(wc -c < "$T/outsmall/gap.mp4")" -eq 2800000 ]'
unset FFPROBE_JSON_GAP
unset FFPROBE_JSON_OUT

echo "HEIC, AVIF and WebP are converted, or copied when ImageMagick cannot read them"
new_home formats
T="$WORK/formats"; mkdir -p "$T/in" "$T/bad"
for name in a.heic b.HEIF c.avif d.webp; do echo "$name" > "$T/in/$name"; done
# riff FLAGS : the start of a WebP file; the flag 2 is an animation
riff() { printf 'RIFF\100\000\000\000WEBPVP8X\012\000\000\000\'"$1"'\000\000\000rest of the file'; }
riff 002 > "$T/in/moves.webp"; riff 020 > "$T/in/still.webp"
printf '\000\000\000\034ftypavis\000\000\000\000avismif1miaf' > "$T/in/moves.avif"
: > "$MAGICK_ARGS"
run -i "$T/in" -o "$T/out"; status=$?
check "converted" '[ $status -eq 0 ] && [ "$(ls "$T/out" | tr "\n" " ")" = "a.jpg b.jpg c.jpg d.jpg moves.avif moves.webp still.jpg " ]'
check "decoder named; HEIF is read as HEIC" 'grep -q "heic:$T/in/a.heic" "$MAGICK_ARGS" && grep -q "heic:$T/in/b.HEIF" "$MAGICK_ARGS"'
check "animations copied as they are" 'cmp -s "$T/in/moves.webp" "$T/out/moves.webp" && cmp -s "$T/in/moves.avif" "$T/out/moves.avif"'
for name in broken.heic broken2.avif shrink.jpg; do echo "$name" > "$T/bad/$name"; done
for jobs in 1 4; do
    run -J $jobs -i "$T/bad" -o "$T/badout$jobs"; status=$?
    check "$jobs at once: unreadable: copied, no failure" \
        '[ $status -eq 0 ] && cmp -s "$T/bad/broken.heic" "$T/badout$jobs/broken.heic" && [ -f "$T/badout$jobs/shrink.jpg" ] && no_partials "$T/badout$jobs"'
    check "$jobs at once: and said" 'grep -q "cannot convert .*broken.heic" "$WORK/stderr" && shows "Copied as they are, ImageMagick cannot read them: 2 files"'
done
run -i "$T/bad/broken.heic" -o "$T/one"; check "a single one" 'shows "HEIC | 4032x3024 | 12.00 B | copied as it is, not converted" || shows "HEIC | 12.00 B | copied as it is, not converted"'
run -u -i "$T/bad" -o "$T/badoutu"; status=$?
check "--unlink: only the source goes" '[ $status -eq 0 ] && [ ! -e "$T/bad/broken.heic" ] && [ "$(cat "$T/badoutu/broken.heic")" = broken.heic ]'
for key in remove_all_exif_data remove_only_gps_exif_data; do
    echo broken > "$T/bad/broken.heic"
    sed 's/"output_quality"/"'$key'":true,&/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/private.json"
    run -u -p private -i "$T/bad" -o "$T/$key"; status=$?
    check "$key: an unreadable photo is not copied with its metadata" '[ $status -eq 1 ] && [ ! -e "$T/$key/broken.heic" ] && [ -f "$T/bad/broken.heic" ]'
done
# exif PREFIX TURNED : a JPEG with EXIF data that says "turned by 90 degrees" (6)
exif() { printf '\377\330\377\341\000'"$1"'MM\000\052\000\000\000\010\000\001\001\022\000\003\000\000\000\001\000'"$2"'\000\000\000\000\000\000\377\332picture'; }
exif '\034' '\006' > "$T/in/exif.heic"; exif '\042Exif\000\000' '\001' > "$T/repaired"
run -i "$T/in/exif.heic" -o "$T/exif"
check "EXIF data written without its name is repaired" 'cmp -s "$T/repaired" "$T/exif/exif.jpg"'
cp "$T/repaired" "$T/in/whole.heic"; run -i "$T/in/whole.heic" -o "$T/exif"
check "complete EXIF data is left alone" 'cmp -s "$T/repaired" "$T/exif/whole.jpg"'
sed 's/"output_quality"/"input_ext":"JPG, .png",&/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/few.json"
run -p few -i "$T/in" -o "$T/few"
check "input_ext chooses what is converted" '[ -f "$T/few/a.heic" ] && [ ! -f "$T/few/a.jpg" ]'
sed 's/"output_quality"/"input_ext":"jpg,pdf",&/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/few.json"
run -p few -i "$T/in" -o "$T/unknown"
check "a format that is not allowed: warning, defaults" 'grep -q "input_ext is not a list" "$WORK/stderr" && [ -f "$T/unknown/a.jpg" ]'

echo "an image with several pages gives a file for each"
new_home pages
T="$WORK/pages"; mkdir -p "$T/in" "$T/out"
for name in pages3.tif pages3-0.png pages12many.tif plain.jpg; do echo "$name" > "$T/in/$name"; done
echo old > "$T/out/pages3-2.jpg"
for jobs in 1 4; do
    run -J $jobs -i "$T/in" -o "$T/out$jobs"; status=$?
    check "$jobs at once: every page written, in order" \
        '[ $status -eq 0 ] && [ "$(head -1 "$T/out$jobs/pages3-1.jpg")" = "page 0" ] && [ "$(head -1 "$T/out$jobs/pages3-2.jpg")" = "page 1" ] && [ "$(head -1 "$T/out$jobs/pages3-3.jpg")" = "page 2" ]'
    check "$jobs at once: numbers sort in order" '[ "$(head -1 "$T/out$jobs/pages12many-01.jpg")" = "page 0" ] && [ "$(head -1 "$T/out$jobs/pages12many-12.jpg")" = "page 11" ]'
    check "$jobs at once: nothing mixed up or left behind" 'no_partials "$T/out$jobs" && [ "$(cat "$T/out$jobs/plain.jpg")" = plain.jpg ] && [ "$(find "$T/out$jobs" -type f | wc -l | tr -d " ")" -eq 19 ]'
done
run -i "$T/in/pages3.tif" -o "$T/out"; status=$?
check "existing file kept" '[ $status -eq 0 ] && [ "$(cat "$T/out/pages3-2.jpg")" = old ] && [ "$(head -1 "$T/out/pages3-2 (1).jpg")" = "page 1" ] && [ -f "$T/out/pages3-3.jpg" ]'
check "pages and their total size shown" 'grep -q "^  TIFF -> JPEG | 3 pages | 4032x3024 | 11.00 B -> 54.00 B (+391%)$" "$WORK/stdout"'
check "every page in the log" 'log_has "Page 3 of .*/pages3.tif.: .*/pages3-3.jpg."'
mkdir -p "$T/bad"; for name in pages3broken.tif pages3empty.tif pages2good.tif; do echo v > "$T/bad/$name"; done
run -u -i "$T/bad" -o "$T/badout"; status=$?
check "a failed page: no page of that image, source kept" \
    '[ $status -eq 1 ] && no_partials "$T/badout" && [ "$(ls "$T/badout" | tr "\n" " ")" = "pages2good-1.jpg pages2good-2.jpg " ] && [ -f "$T/bad/pages3broken.tif" ] && [ -f "$T/bad/pages3empty.tif" ]'
check "all pages written: source deleted" '[ ! -e "$T/bad/pages2good.tif" ]'

echo "the shipped example configuration works as installed"
HOME="$WORK/home-shipped"; export HOME
mkdir -p "$HOME/.config/incoming"
cp -R "$CONFIG_DIR"/* "$HOME/.config/incoming/"
T="$WORK/shipped"; mkdir -p "$T/in/sub"
echo v > "$T/in/clip.mov"; echo p > "$T/in/photo.png"; echo n > "$T/in/sub/note.txt"
run_ffmpeg -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "video, image and other file written" \
    '[ -f "$T/out/clip.mp4" ] && [ -f "$T/out/photo.jpg" ] && [ -f "$T/out/sub/note.txt" ]'
check "with HandBrake" '[ ! -s "$FFMPEG_ARGS" ] && [ -s "$WORK/handbrake.args" ]'
rm "$HOME/.config/incoming/handbrake_preset.json"
run_ffmpeg -e ffmpeg -i "$T/in" -o "$T/out-ffmpeg"; status=$?
check "ffmpeg needs neither HandBrake nor its preset" '[ $status -eq 0 ] && [ -f "$T/out-ffmpeg/clip.mp4" ] && [ ! -s "$WORK/handbrake.args" ]'

echo "without settings.json the default settings are used, and that is said"
# installed DIR : incoming in DIR as a package installs it, linked like Homebrew does
installed() {
    mkdir -p "$1/keg/bin" "$1/keg/share/incoming" "$1/bin"
    cp "$BIN" "$1/keg/bin/incoming"; cp -R "$CONFIG_DIR" "$1/keg/share/incoming/config"
    ln -s ../keg/bin/incoming "$1/bin/incoming"
}
# without_settings PROGRAM ... : run another copy of incoming, with the fake ffmpeg
without_settings() { (BIN=$1; shift; run_ffmpeg "$@"); }
said() { grep -q "No settings.json in ~/.config/incoming; using the default settings" "$1"; }
HOME="$WORK/home-defaults"; export HOME; mkdir -p "$HOME"
T="$WORK/defaults"; mkdir -p "$T/in/sub"; installed "$T/app"
DEFAULTS=$(cd "$T/app/keg/share/incoming/config" && pwd -P)
echo v > "$T/in/clip.mov"; echo p > "$T/in/photo.png"; echo n > "$T/in/sub/note.txt"
without_settings "$T/app/bin/incoming" -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "video, image and other file written" \
    '[ -f "$T/out/clip.mp4" ] && [ -f "$T/out/photo.jpg" ] && [ -f "$T/out/sub/note.txt" ]'
check "said on screen and in the log" 'said "$WORK/stderr" && said "$HOME/.config/log/incoming.log"'
check "says how to change them" 'grep -qF "cp -Rn \"$DEFAULTS\"/* ~/.config/incoming/" "$WORK/stderr"'
check "HandBrake gets the default preset" 'grep -qF -- "$DEFAULTS/handbrake_preset.json" "$WORK/handbrake.args"'
check "the preset really used is shown" 'grep -qF "[$DEFAULTS/preset/preset.json]" "$WORK/stdout"'
check "nothing is written to the settings folder" '[ ! -e "$HOME/.config/incoming" ]'
without_settings "$T/app/bin/incoming"; status=$?
check "no input: status 2, no advice that cannot work yet" \
    '[ $status -eq 2 ] && grep -q "pass -i PATH" "$WORK/stderr" && ! grep -q "config set" "$WORK/stderr"'
without_settings "$T/app/bin/incoming" -s; status=$?
check "-s without a settings folder: status 0 and how to get one" '[ $status -eq 0 ] && said "$WORK/stderr"'
mkdir -p "$HOME/.config/incoming/preset"
echo '{"image_process":{"output_ext":".png"}}' > "$HOME/.config/incoming/preset/travel.json"
without_settings "$T/app/bin/incoming" -p travel -i "$T/in/photo.png" -o "$T/travel"; status=$?
check "-p uses the preset at home" '[ $status -eq 0 ] && [ -f "$T/travel/photo.png" ]'
echo '{"image_process":{"output_ext":".webp"}}' > "$HOME/.config/incoming/preset/preset.json"
without_settings "$T/app/bin/incoming" -i "$T/in/photo.png" -o "$T/own"; status=$?
check "a default preset at home comes first" '[ $status -eq 0 ] && [ -f "$T/own/photo.webp" ]'
mkdir "$T/beside"; cp "$BIN" "$T/beside/incoming"; cp -R "$CONFIG_DIR" "$T/beside/config"
HOME="$WORK/home-beside"; export HOME; mkdir -p "$HOME"
without_settings "$T/beside/incoming" -i "$T/in/photo.png" -o "$T/out-beside"; status=$?
check "the folder next to the program works too (tar.gz, src/)" '[ $status -eq 0 ] && [ -f "$T/out-beside/photo.jpg" ]'

if [ "$BIN" = "$(cd "$CONFIG_DIR/.." && pwd)/incoming" ]; then
    # The makefile installs the program the tests run, so only then.
    for _ in 1 2; do make -s -C "$CONFIG_DIR/.." install DESTDIR="$T/dest" PREFIX=/usr >/dev/null 2>&1; done
    check "make install brings the default settings, also over older ones" \
        'diff -r "$CONFIG_DIR" "$T/dest/usr/share/incoming/config" >/dev/null'
    HOME="$WORK/home-make"; export HOME; mkdir -p "$HOME"
    without_settings "$T/dest/usr/bin/incoming" -i "$T/in/photo.png" -o "$T/out-make"; status=$?
    check "and they are used" '[ $status -eq 0 ] && [ -f "$T/out-make/photo.jpg" ]'
fi
HOME="$WORK/home-beside"; export HOME

echo "a settings.json that cannot be used is an error, not a reason for the defaults"
mkdir -p "$HOME/.config/incoming"; echo '{' > "$HOME/.config/incoming/settings.json"
without_settings "$T/app/bin/incoming" -i "$T/in" -o "$T/out-damaged"; status=$?
check "damaged: status 1" '[ $status -eq 1 ] && ! said "$WORK/stderr" && [ ! -e "$T/out-damaged" ]'
rm "$HOME/.config/incoming/settings.json"; ln -s "$T/nowhere.json" "$HOME/.config/incoming/settings.json"
without_settings "$T/app/bin/incoming" -i "$T/in" -o "$T/out-link"; status=$?
check "broken link: status 1" '[ $status -eq 1 ] && ! said "$WORK/stderr" && [ ! -e "$T/out-link" ]'
rm "$HOME/.config/incoming/settings.json"
cp "$CONFIG_DIR/settings.json" "$HOME/.config/incoming/"
without_settings "$T/app/bin/incoming" -i "$T/in" -o "$T/out-nopreset"; status=$?
check "settings.json without its preset: status 1" '[ $status -eq 1 ] && ! said "$WORK/stderr"'
cp -R "$CONFIG_DIR"/* "$HOME/.config/incoming/"
without_settings "$T/app/bin/incoming" -i "$T/in" -o "$T/out-set"; status=$?
check "complete settings: nothing said" '[ $status -eq 0 ] && ! said "$WORK/stderr"'
if [ ! -e /opt/homebrew/share/incoming ] && [ ! -e /usr/local/share/incoming ] &&
    [ ! -e /home/linuxbrew/.linuxbrew/share/incoming ] && [ ! -e /usr/share/incoming ]; then
    mkdir "$T/alone"; cp "$BIN" "$T/alone/incoming"; HOME="$WORK/home-alone"; export HOME; mkdir -p "$HOME"
    without_settings "$T/alone/incoming" -i "$T/in" -o "$T/out-alone"; status=$?
    check "no default settings installed either: status 1" '[ $status -eq 1 ] && grep -q "settings.json" "$WORK/stderr"'
fi

echo "module versions are shown, and what changed since the last run"
new_home modules
T="$WORK/modules"; mkdir -p "$T/in" "$T/bin"; echo n > "$T/in/note.txt"
STATE="$HOME/.config/log/module_versions.txt"
# module NAME TEXT : a program that writes TEXT, whatever it is asked
module() { printf '#!/bin/sh\nprintf "%%b" "%s"\n' "$2" > "$T/bin/$1"; chmod +x "$T/bin/$1"; }
run_modules() { (PATH="$T/bin"; export PATH; run -i "$T/in" -o "$T/out" "$@"); }
shows() { grep -q -- "^- $1  *$2\$" "$WORK/stdout"; }
changes_shown() { grep -q "Changed since the last run" "$WORK/stdout"; }
ln -s "$(command -v sh)" "$T/bin/sh"
module HandBrakeCLI 'HandBrake 1.11.1\n'
module ffmpeg 'ffmpeg version 6.1.1-3ubuntu5 Copyright (c) 2000-2023\nbuilt with gcc 13\n'
module convert 'Version: ImageMagick 6.9.12-98 Q16 x86_64 18038\n'
module 7za '\n7-Zip (a) [64] 16.02 : Copyright (c) 1999-2016 Igor Pavlov\n'
module unzip 'UnZip 6.00 of 20 April 2009, by Debian.\n'
run_modules; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "versions shown" 'shows HandBrake 1.11.1 && shows ffmpeg 6.1.1-3ubuntu5 && shows ImageMagick 6.9.12-98 && shows 7-Zip 16.02 && shows UnZip 6.00'
check "shown before the process starts" '[ "$(grep -n "^Modules" "$WORK/stdout" | cut -d: -f1)" -lt "$(grep -n "^Process start" "$WORK/stdout" | cut -d: -f1)" ]'
check "optional programs that are missing are left out" '! grep -q "UnRAR\|ExifTool" "$WORK/stdout"'
check "versions logged" 'log_has "Module: HandBrake 1.11.1"'
check "first run: nothing to compare with" '! changes_shown && [ -f "$STATE" ]'
run_modules; check "same versions: nothing reported" '! changes_shown'
module HandBrakeCLI 'HandBrake 1.11.2\n'; rm "$T/bin/unzip"; module unrar '\nUNRAR 7.12 freeware      Copyright (c) 1993-2025\n'
cp "$STATE" "$WORK/state.before"
run_modules --dry-run
check "dry run: reported, but not remembered" 'shows HandBrake "1.11.1 -> 1.11.2" && cmp -s "$STATE" "$WORK/state.before"'
run_modules
check "changed, removed and added programs reported" 'shows HandBrake "1.11.1 -> 1.11.2" && shows UnZip "6.00 -> not installed" && shows UnRAR "not installed -> 7.12"'
check "only those" '! grep -q "^- ffmpeg .*->" "$WORK/stdout"'
check "changes logged" 'log_has "Module changed since the last run: HandBrake 1.11.1 -> 1.11.2"'
run_modules; check "reported once" '! changes_shown && shows UnZip "not installed"'
module HandBrakeCLI 'HandBrake 1.12.0\n'
run_modules -e ffmpeg; check "ffmpeg engine: HandBrake is not asked" '! grep -q "HandBrake " "$WORK/stdout" && ! changes_shown'
run_modules; check "reported once HandBrake is used again" 'shows HandBrake "1.11.2 -> 1.12.0"'
module HandBrakeCLI 'something else\n'
run_modules; check "unreadable version: no change" 'shows HandBrake "unknown version" && ! changes_shown'
module HandBrakeCLI 'HandBrake 1.12.0\033[31mred\n'
run_modules; check "only version characters are shown" 'shows HandBrake 1.12.0 && ! changes_shown'
printf 'garbage\n\nhandbrake\nffmpeg 5.0\n%0300d\n' 0 > "$STATE"
run_modules; status=$?; check "damaged versions file: still runs" '[ $status -eq 0 ] && shows ffmpeg "5.0 -> 6.1.1-3ubuntu5"'
sed 's/^incoming .*/incoming 0.9/' "$STATE" > "$WORK/state.new"; cp "$WORK/state.new" "$STATE"
run_modules; check "a new incoming is reported too" 'shows incoming "0.9 -> .*"'
printf '#!/bin/sh\necho "HandBrake 1.12.0"\nexec %s 60\n' "$(command -v sleep)" > "$T/bin/HandBrakeCLI"
SECONDS_BEFORE=$(date +%s); run_modules; status=$?
check "a program that hangs is given up" '[ $status -eq 0 ] && [ $(($(date +%s) - SECONDS_BEFORE)) -lt 20 ] && shows HandBrake 1.12.0'
(PATH="$T/bin"; export PATH; exec "$BIN" -i "$T/in" -o "$T/out-stop") >/dev/null 2>&1 </dev/null &
pid=$!; sleep 1; kill -TERM $pid; wait $pid; status=$?
check "stopped while asking: exit status 143" '[ $status -eq 143 ]'
check "no temporary files left" '[ -z "$(find "$HOME/.config/log" -name "module_versions.txt.*")" ]'

echo "copies keep permissions and dates"
new_home metadata
T="$WORK/metadata"; mkdir -p "$T/in"
echo '#!/bin/sh' > "$T/in/tool.sh"; chmod 750 "$T/in/tool.sh"
echo secret > "$T/in/key.txt"; chmod 600 "$T/in/key.txt"
touch -t 202001020304 "$T/in/tool.sh" "$T/in/key.txt"
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "executable bit kept" 'ls -l "$T/out/tool.sh" | grep -q "^-rwxr-x---"'
check "private file stays private" 'ls -l "$T/out/key.txt" | grep -q "^-rw-------"'
check "date kept" '[ ! "$T/out/key.txt" -nt "$T/in/key.txt" ] && [ ! "$T/in/key.txt" -nt "$T/out/key.txt" ]'

echo "other names for the same tools: convert, 7zz, and 7-Zip for RAR"
# A PATH with nothing but basic tools and the ones named here.
OTHERBIN="$WORK/otherbin"; mkdir -p "$OTHERBIN"
for tool in sh cp cat ls wc tr sleep rm mkdir ln unzip; do
    ln -s "$(command -v $tool)" "$OTHERBIN/$tool"
done
cp "$FAKEBIN/convert" "$OTHERBIN/convert"
cp "$FAKEBIN/7z" "$OTHERBIN/7zz"
new_home othernames
T="$WORK/othernames"; mkdir -p "$T/in" "$T/pack"
echo p > "$T/in/photo.png"; echo c > "$T/pack/three.txt"
(cd "$T/pack" && zip -q "$T/in/seven.7z" three.txt && zip -q "$T/in/roshal.rar" three.txt)
(PATH="$OTHERBIN"; export PATH; run -i "$T/in" -o "$T/out"); status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "image converted with convert" '[ -f "$T/out/photo.jpg" ]'
check "magick not tried when it is missing" '! grep -q "magick: " "$WORK/stderr"'
check "7z extracted with 7zz" '[ -f "$T/out/seven_7z/three.txt" ]'
check "RAR extracted with 7-Zip when there is no unrar" '[ -f "$T/out/roshal_rar/three.txt" ]'

if [ "$(uname -s)" = Linux ] && command -v taskset >/dev/null 2>&1; then
    echo "automatic job counts respect the CPUs the process may use"
    new_home affinity
    T="$WORK/affinity"; mkdir -p "$T/in"
    for i in 1 2 3; do echo p > "$T/in/$i.png"; done
    # The process may itself be pinned, so take the first CPU it is allowed.
    cpu=$(sed -n 's/^Cpus_allowed_list:[^0-9]*\([0-9]*\).*/\1/p' /proc/self/status)
    taskset -c "$cpu" "$BIN" -i "$T/in" -o "$T/out" </dev/null >/dev/null 2>&1; status=$?
    check "exit status 0" '[ $status -eq 0 ]'
    check "one CPU: one image job" 'log_has "Image jobs: 1 (auto: 1 performance cores"'
fi

if [ "$(uname -s)" != Darwin ]; then
    echo "--settings names the folder where there is no desktop"
    new_home settings
    (unset DISPLAY WAYLAND_DISPLAY; run --settings); status=$?
    check "exit status 0" '[ $status -eq 0 ]'
    check "folder shown" 'grep -q "Settings: $HOME/.config/incoming" "$WORK/stdout"'
fi

echo "the summary at the end"
new_home summary
T="$WORK/summary"; mkdir -p "$T/in/sub"
line() { grep -qxE "  $1" "$WORK/stdout"; } # LINE, a regular expression, is a whole line of the summary
day='[0-9]{4}-[0-9]{2}-[0-9]{2}'; clock='[0-9]{2}:[0-9]{2}:[0-9]{2}'
sized "$T/in/shrink1.png" 4096; sized "$T/in/sub/shrink2.jpg" 2048; sized "$T/in/grow.jpg" 1024; sized "$T/in/v.mp4" 1024
sized "$T/in/note.txt" 1024
run -i "$T/in" -o "$T/out"; status=$?
check "files counted at the start, without \"list\"" 'grep -qx "incoming: 5 files, 9.00 KB" "$WORK/stderr" && ! grep -qi "list (" "$WORK/stdout" "$WORK/stderr"'
check "sizes and files line up" \
    '[ $status -eq 0 ] && line "incoming   9\.00 KB   5 files" && line "outgoing   6\.00 KB   5 files  \(3 converted · 1 kept · 1 copied\)"'
check "saved" 'line "saved      3\.00 KB   -33%"'
check "time" 'line "time       $day $clock → ($day )?$clock  \([0-9]+s\)"'
check "report, from the home directory" \
    'line "report     ~/\.config/log/report_[0-9_]+\.txt" && [ -f "$HOME/$(sed -n "s|^  report     ~/||p" "$WORK/stdout")" ]'
check "nothing after it, and nothing twice" \
    '[ "$(tail -1 "$WORK/stdout" | cut -c1-8)" = "  report" ] && ! grep -q "END OF PROGRAM\|=RESULT" "$WORK/stdout" && ! grep -q "Report written\|Result incoming" "$WORK/stderr"'
check "no lines without a reason" '! line "(failed|skipped|sources|log|unfinished) .*"'
check "same in the log" 'log_has "Result incoming=9216 outgoing=6144 converted=3 kept=1 copied=1 skipped=0 failed=0 unfinished=0" && log_has "Report written: $HOME"'
mkdir -p "$T/grown"; sized "$T/grown/grow.png" 1024
run -i "$T/grown" -o "$T/grownout"
check "one file, larger than before" 'line "outgoing   2\.00 KB   1 file  \(1 converted\)" && line "added      1\.00 KB   \+100%"'
mkdir -p "$T/plain"; sized "$T/plain/a.txt" 1024
run -i "$T/plain" -o "$T/plainout"
check "only copies: nothing to compare" 'line "outgoing   1\.00 KB   1 file  \(1 copied\)" && ! line "(saved|added) .*"'
mkdir -p "$T/bad"; for n in 1 2 3 4 5 6 7; do sized "$T/bad/broken$n.jpg" 1024; done; sized "$T/bad/shrink.jpg" 2048
run -i "$T/bad" -o "$T/badout"; status=$?
check "failed files are no saving" '[ $status -eq 1 ] && line "saved      1\.00 KB   -50%" && line "failed     7\.00 KB   7 files"'
check "five named, the others counted" \
    '[ "$(grep -c "^             broken[1-7]\.jpg$" "$WORK/stdout")" -eq 5 ] && line "           and 2 more, see the report"'
check "where the log is" 'line "log        ~/\.config/log/incoming\.log"'
cp -R "$T/in" "$T/moved"; sized "$T/moved/broken.jpg" 1024
run -u -i "$T/moved" -o "$T/movedout"
check "--unlink: sources removed" 'line "sources    5 removed" && line "failed      1\.00 KB   1 file"'
run --dummy -i "$T/in" -o "$T/dummyout"; status=$?
check "--dummy" '[ $status -eq 0 ] && line "outgoing   5 dummy files" && ! line "(saved|added|failed) .*"'
sed 's/"image_process_toggle":true/"image_process_toggle":false/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/off.json"
run -p off -i "$T/in" -o "$T/offout"; status=$?
check "processing off: skipped, not failed" '[ $status -eq 0 ] && line "skipped    7\.00 KB   3 files  \(image processing is off\)" && ! line "failed .*"'
mkdir -p "$T/zip"; (cd "$T/in" && zip -q "$T/zip/a.zip" note.txt shrink1.png)
run -i "$T/zip" -o "$T/zipout"
check "an extracted archive is not counted next to its files" 'line "incoming   5\.00 KB   2 files  \(1 archive extracted\)" && line "outgoing   3\.00 KB   2 files  .*"'
mkdir -p "$T/stop"; sized "$T/stop/a.mp4" 1024; sized "$T/stop/b.jpg" 1024
HB_SLEEP=3 "$BIN" -i "$T/stop" -o "$T/stopout" </dev/null >"$WORK/stdout" 2>"$WORK/stderr" &
pid=$!; sleep 1; kill -TERM $pid; wait $pid; status=$?
check "interrupted" '[ $status -eq 143 ] && grep -qx "Summary (interrupted)" "$WORK/stdout" && line "unfinished 1\.00 KB   1 file" && line "           a.mp4"'
if [ "$(id -u)" -ne 0 ]; then
    chmod 500 "$HOME/.config/log"
    run -i "$T/plain" -o "$T/noreport"; status=$?
    chmod 700 "$HOME/.config/log"
    check "no report: summary without it, status 1" '[ $status -eq 1 ] && line "incoming .*" && ! line "report .*"'
fi

echo "the report: the run first, then problems, then every file"
new_home report
T="$WORK/report"; mkdir -p "$T/in/b" "$T/pack"
report() { cat "$(ls -t "$HOME"/.config/log/report_*.txt | head -1)"; }
reports() { report | grep -qxE -- "$1"; } # LINE, a regular expression, is a whole line of the newest report
sized "$T/in/b/shrink.png" 2048; sized "$T/in/a.jpg" 1024; sized "$T/in/v.mov" 1024; sized "$T/in/note.txt" 1024
sized "$T/in/broken.png" 1024; echo x > "$T/in/bad.zip"
sized "$T/pack/in.txt" 1024; (cd "$T/pack" && zip -q "$T/in/ok.zip" in.txt)
for jobs in 1 4; do
    run -J $jobs -i "$T/in/" -o "$T/out$jobs"; status=$?
    check "$jobs at once: the run" \
        '[ $status -eq 1 ] && [ "$(report | head -1)" = "incoming report" ] && reports "Status       completed, 1 file failed" && reports "Started      $day $clock [+-][0-9]{4}" && reports "Source       $T/in" && reports "Destination  $T/out$jobs" && reports "Images       JPEG \| quality 85" && reports "Log          $HOME/.config/log/incoming.log"'
    check "$jobs at once: totals like on the screen" \
        '[ "$(report | sed -n "/^  incoming /,/^  saved /p")" = "$(sed -n "/^  incoming /,/^  saved /p" "$WORK/stdout")" ] && reports "  failed .* 1 file"'
    check "$jobs at once: problems with their reasons" \
        'reports "Problems \| 2 files" && reports "    failed: Image conversion failed for .*/broken.png." && reports "    copied, not extracted: .*/bad.zip.*"'
    check "$jobs at once: files by kind, with paths below the folders" \
        'reports "Videos \| 1 file \| .* of processing" && reports "  v.mov -> v.mp4" && reports "Images \| 2 files \| 3.00 KB -> 2.00 KB \(-33%\) \| .*" && reports "  b/shrink.png -> b/shrink.jpg" && reports "  a.jpg" && reports "Copied as they are \| 3 files \| .*" && reports "  note.txt \| 1.00 KB" && reports "  ok_zip/in.txt \| 1.00 KB" && reports "Extracted archives \| 1 file \| .*"'
    rm -r "$T/in/ok_zip"
done
check "in order" '[ "$(report | grep -E "^  (a.jpg|b/shrink.png|bad.zip \||note.txt|ok_zip)" | cut -c3-5 | tr "\n" " ")" = "a.j b/s bad not ok_ " ]'
run -i "$T/in/a.jpg" -o "$T/single"
check "a single file" 'reports "Status       completed" && reports "  a.jpg" && ! reports "Problems.*"'
mkdir -p "$T/names"; sized "$T/names/$(printf 'x\nProblems\033[31m').txt" 10
run -i "$T/names" -o "$T/namesout"
check "a line break in a name stays in its line" 'reports "  x\?Problems\?\[31m.txt \| 10.00 B"'
run --dummy -i "$T/in" -o "$T/dummyout"
check "--dummy" 'reports "Dummy files \| 7 files \| .*"'
sed 's/"image_process_toggle":true/"image_process_toggle":false/' "$HOME/.config/incoming/preset/preset.json" > "$HOME/.config/incoming/preset/off.json"
run -p off -i "$T/in" -o "$T/offout"
check "skipped files and why" 'reports "Skipped \| 3 files \| .* \| image processing is off" && reports "  a.jpg \| 1.00 KB" && ! reports "Images .*"'
mkdir -p "$T/stop"; sized "$T/stop/a.mp4" 1024; sized "$T/stop/broken.jpg" 1024
HB_SLEEP=3 "$BIN" -i "$T/stop" -o "$T/stopout" </dev/null >"$WORK/stdout" 2>"$WORK/stderr" &
pid=$!; sleep 1; kill -TERM $pid; wait $pid
check "interrupted: failed before and unfinished are told apart" \
    'reports "Status       interrupted, 1 file failed" && reports "Unfinished \| 1 file \| 1.00 KB" && reports "Problems \| 1 file" && line "failed     1\.00 KB   1 file" && line "unfinished 1\.00 KB   1 file"'
cp -R "$T/in" "$T/kept"; rm "$T/kept/broken.png" "$T/kept/bad.zip"
cat > "$T/ffprobe" <<'EOS'
#!/bin/sh
for last; do :; done
case "$*" in *format=duration*) case "$last" in *.mov) echo 100 ;; *) echo 50 ;; esac; exit ;; esac
exit 1
EOS
chmod +x "$T/ffprobe"; mkdir "$T/probe"; mv "$T/ffprobe" "$T/probe/"
(PATH="$T/probe:$PATH"; export PATH; run -u -i "$T/kept" -o "$T/keptout")
check "--unlink: why a source was kept" \
    'reports "Options      --unlink .*" && reports "Status       completed, with problems" && reports "    output written, source kept: Output .* lasts 50.0 s but its source lasts 100.0 s" && reports "  sources    4 removed · 1 kept"'

echo "the log rotates and old reports are pruned"
new_home logs
T="$WORK/logs"; mkdir -p "$T/in" "$HOME/.config/log"
echo l > "$T/in/l.txt"
dd if=/dev/zero of="$HOME/.config/log/incoming.log" bs=1048576 count=11 2>/dev/null
echo "older" > "$HOME/.config/log/incoming.log.1"
i=0
while [ $i -lt 105 ]; do
    : > "$HOME/.config/log/report_20200101_000$(printf %03d $i).txt"; i=$((i + 1))
done
run -i "$T/in" -o "$T/out"; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "big log moved aside" '[ "$(wc -c < "$HOME/.config/log/incoming.log.1" | tr -d " ")" -ge 11534336 ]'
check "older rotated log kept" '[ "$(cat "$HOME/.config/log/incoming.log.2")" = older ]'
check "new log started small" '[ "$(wc -c < "$HOME/.config/log/incoming.log" | tr -d " ")" -lt 1048576 ]'
check "100 reports kept" '[ "$(ls "$HOME/.config/log" | grep -c "^report_")" -eq 100 ]'
check "oldest reports removed" '[ ! -e "$HOME/.config/log/report_20200101_000000.txt" ] && [ ! -e "$HOME/.config/log/report_20200101_000005.txt" ]'
check "newest old report kept" '[ -e "$HOME/.config/log/report_20200101_000104.txt" ]'
check "log location shown" 'grep -q "log:       \[$HOME/.config/log/incoming.log\]" "$WORK/stdout"'
new_home logmode
T="$WORK/logmode"; mkdir -p "$T/in"; echo m > "$T/in/m.txt"
run -i "$T/in" -o "$T/out"; run -i "$T/in" -o "$T/out2"; status=$?
check "new log readable by owner only" 'ls -l "$HOME/.config/log/incoming.log" | grep -q "^-rw-------"'
check "reports readable by owner only" '[ -z "$(ls -l "$HOME/.config/log" | grep "report_" | grep -v "^-rw-------")" ]'
check "two runs in one second keep both reports" '[ "$(ls "$HOME/.config/log" | grep -c "^report_")" -eq 2 ]'

# --- incoming config --------------------------------------------------------
# config_home NAME : a home with the settings incoming ships with
config_home() {
    HOME="$WORK/home-config-$1"
    export HOME
    mkdir -p "$HOME/.config/incoming"
    cp -R "$CONFIG_DIR"/* "$HOME/.config/incoming/"
    SETTINGS="$HOME/.config/incoming/settings.json"
    PRESET="$HOME/.config/incoming/preset/preset.json"
}
config() { "$BIN" config "$@" </dev/null >"$WORK/stdout" 2>"$WORK/stderr"; }
value_is() { [ "$("$BIN" config get "$1" 2>/dev/null)" = "$2" ]; }
# How many lines differ from the shipped file
changed_lines() { diff "$1" "$2" | grep -c '^>'; }

echo "config list and get show the shipped settings"
config_home list
config list; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "both files named" 'grep -q "^$SETTINGS" "$WORK/stdout" && grep -q "^$PRESET" "$WORK/stdout"'
check "value and limits shown" 'grep -q "output_quality  *85 .*(0-100)" "$WORK/stdout"'
check "every shipped value is valid" '[ ! -s "$WORK/stderr" ]'
check "only parallel_jobs is a default" '[ "$(grep -c "(default)" "$WORK/stdout")" -eq 1 ]'
cp "$WORK/stdout" "$WORK/list"; config
check "list is what config alone does" 'cmp -s "$WORK/list" "$WORK/stdout"'
check "get by key" 'value_is output_quality 85'
check "get by full name" 'value_is video_process.parallel_encoding.max_jobs 8'
check "get in any case" 'value_is handbrake_presets_path .config/incoming/handbrake_preset.json'
check "files untouched by reading" 'cmp -s "$CONFIG_DIR/preset/preset.json" "$PRESET" && [ ! -e "$PRESET.bak" ]'
# Setting each value to itself changes nothing, so each name and value is understood.
same=0; total=0
for key in $(awk '$1 ~ /^[A-Za-z]/ && !/^The / {print $1}' "$WORK/list"); do
    total=$((total + 1))
    value=$("$BIN" config get "$key")
    [ -n "$value" ] || { same=$((same + 1)); continue; }
    config set "$key" "$value" && value_is "$key" "$value" && same=$((same + 1))
done
check "all settings accept their own value ($same of $total)" '[ $total -gt 30 ] && [ $same -eq $total ]'

echo "config set changes one value and nothing else"
config_home set
chmod 640 "$PRESET"
config set output_quality 90; status=$?
check "exit status 0" '[ $status -eq 0 ]'
check "old and new value shown" 'grep -q "output_quality: 85 -> 90" "$WORK/stdout"'
sed 's/"output_quality":85/"output_quality":90/' "$CONFIG_DIR/preset/preset.json" > "$WORK/expected"
check "rest of the file is byte for byte the same" 'cmp -s "$WORK/expected" "$PRESET"'
check "previous version kept" 'cmp -s "$CONFIG_DIR/preset/preset.json" "$PRESET.bak"'
check "permissions kept" 'ls -l "$PRESET" | grep -q "^-rw-r-----"'
check "no temporary file left" '[ "$(ls -A "$HOME/.config/incoming/preset" | wc -l | tr -d " ")" -eq 2 ]'
config set output_quality 90
check "same value again: says so" 'grep -q "already 90" "$WORK/stdout"'
check "same value again: backup kept" 'cmp -s "$CONFIG_DIR/preset/preset.json" "$PRESET.bak"'
T="$WORK/config-run"; mkdir -p "$T/in"; echo p > "$T/in/p.png"; : > "$MAGICK_ARGS"
config set output_ext webp; config set dst_dir_path "$T/out"
run -i "$T/in"; status=$?
check "a run uses the new values" '[ $status -eq 0 ] && grep -q -e "-quality 90 " "$MAGICK_ARGS" && [ -f "$T/out/p.webp" ]'
config set video_process_toggle off; check "off is false" 'grep -q "\"video_process_toggle\":false," "$PRESET"'
config set VIDEO_ENGINE FFmpeg; check "names in any case" 'grep -q "\"video_engine\":\"ffmpeg\"," "$PRESET"'
config set parallel_jobs auto; check "auto is 0" 'grep -q "\"parallel_jobs\":0" "$PRESET"'

config set input_ext ".JPG png, .heic jpg"; check "a list, however it is typed" 'value_is input_ext jpg,png,heic && grep -q "\"input_ext\":\"jpg,png,heic\"," "$PRESET"'
config set input_ext pdf; status=$?
check "a list with something else is refused" '[ $status -eq 2 ] && value_is input_ext jpg,png,heic && grep -q "any of jpg, jpeg" "$WORK/stderr"'
config unset input_ext; check "back to all formats" 'value_is input_ext jpg,jpeg,png,bmp,tiff,tif,heic,heif,avif,webp'

echo "config set refuses what a run could not use"
config_home refuse
cp "$PRESET" "$WORK/before"; cp "$SETTINGS" "$WORK/before-settings"
refused=0
for try in "output_quality 101" "output_quality -1" "output_quality 8.5" "output_quality 0x10" "output_quality 90%" \
    "output_quality auto" "output_quality" "video_engine vlc" "video_engine handbrake,ffmpeg" "output_ext exe" \
    "bit_depth 9" "video_process_toggle maybe" "software_quality nan" "max_frame_rate 1e2" "jobs 0" "jobs 17" \
    "log_filename a/b" "log_filename .." "default_preset_path missing.json" "custom_log_file_path $PRESET" \
    "output_quality 80 90" "no_such_setting 1"; do
    config set $try; [ $? -eq 2 ] && refused=$((refused + 1)) || echo "  accepted: $try"
done
check "each refused with exit status 2" '[ $refused -eq 22 ]'
config set log_filename ""; check "empty name refused" '[ $? -eq 2 ]'
config set src_dir_path "$(printf 'a\377b')"; check "broken UTF-8 refused" '[ $? -eq 2 ]'
check "files unchanged, no backups" 'cmp -s "$PRESET" "$WORK/before" && cmp -s "$SETTINGS" "$WORK/before-settings" && [ ! -e "$PRESET.bak" ] && [ ! -e "$SETTINGS.bak" ]'
config set output_quality 101
check "says what is allowed" 'grep -q "use 0-100" "$WORK/stderr"'
config set quality 90
check "suggests close names" 'grep -q "Did you mean: output_quality" "$WORK/stderr"'
config set outptu_qualty 90
check "suggests despite typing errors" 'grep -q "Did you mean: output_quality" "$WORK/stderr"'
config set src_dir_path /a b
check "unquoted spaces explained" 'grep -q "in quotes" "$WORK/stderr"'
config frobnicate; check "unknown command: status 2" '[ $? -eq 2 ]'
config set -p preset src_dir_path /a; check "settings.json value with -p refused" '[ $? -eq 2 ]'
config set output_quality 90 -p ../../x; check "preset name with / refused" '[ $? -eq 2 ]'

echo "config set stores any path"
config_home paths
T="$WORK/config paths"; mkdir -p "$T/사진 \"새\" \\폴더" "$HOME/in home"
config set src_dir_path "$T/사진 \"새\" \\폴더"; status=$?
check "quotes, backslash and Korean" '[ $status -eq 0 ] && value_is src_dir_path "$T/사진 \"새\" \\폴더"'
echo x > "$T/사진 \"새\" \\폴더/x.txt"; run -o "$WORK/config-paths-out"
check "a run finds it" '[ -f "$WORK/config-paths-out/x.txt" ]'
config set src_dir_path "~/in home"; check "quoted ~ expanded" 'value_is src_dir_path "$HOME/in home"'
here=$(cd "$T" && pwd -P)
(cd "$T" && config set src_dir_path ./sub/x)
check "relative path made absolute" 'value_is src_dir_path "$here/sub/x"'
check "missing folder noted" 'grep -q "does not exist" "$WORK/stdout"'
config set src_dir_path ""; check "emptied" 'value_is src_dir_path "" && cmp -s "$SETTINGS" "$CONFIG_DIR/settings.json"'
echo '{"image_process":{"output_ext":".png"}}' > "$T/own.json"
(cd "$T" && config set default_preset_path own.json)
check "preset from the current folder" 'value_is default_preset_path "$here/own.json" && value_is output_ext .png'
config unset default_preset_path
check "unset puts the default back" 'value_is default_preset_path .config/incoming/preset/preset.json'
echo '{"a":' > "$T/broken.json"
config set HandBrake_presets_path "$T/broken.json"; check "broken preset refused" '[ $? -eq 2 ]'

echo "config set adds missing settings and keeps the layout"
config_home layout
config set parallel_jobs 4
check "new line in the style of its neighbours" 'grep -q "^    \"parallel_jobs\":4$" "$PRESET" && [ "$(changed_lines "$CONFIG_DIR/preset/preset.json" "$PRESET")" -eq 2 ]'
config unset parallel_jobs
check "unset removes it without a trace" 'cmp -s "$CONFIG_DIR/preset/preset.json" "$PRESET"'
config unset codec; config unset audio_bitrate; config unset process_hidden_files_toggle
check "first, last and top-level members removed" '! grep -Eq "\"codec\"|audio_bitrate|hidden_files" "$PRESET" && value_is audio_bitrate 320'
config unset codec
check "unset twice: nothing to do" '[ $? -eq 0 ] && grep -q "is not set" "$WORK/stdout"'
printf '{\r\n\t"image_process": {\r\n\t\t"output_ext": ".jpg"\r\n\t}\r\n}\r\n' > "$PRESET"
config set output_quality 70
printf '{\r\n\t"image_process": {\r\n\t\t"output_ext": ".jpg",\r\n\t\t"output_quality": 70\r\n\t}\r\n}\r\n' > "$WORK/expected"
check "tabs, CRLF and spacing followed" 'cmp -s "$WORK/expected" "$PRESET"'
printf '{}' > "$PRESET"
config set parallel_encoding.jobs 5; config set parallel_encoding.mode fixed; config set codec h264; config set video_engine ffmpeg
printf '{"video_process":{"parallel_encoding":{"jobs":5,"mode":"fixed"},"ffmpeg":{"codec":"h264"},"video_engine":"ffmpeg"}}' > "$WORK/expected"
check "missing objects created" 'cmp -s "$WORK/expected" "$PRESET"'
printf '\357\273\277{"mine":{"jobs":1},"parallel_encoding":{"jobs":2},"jobs":3}' > "$PRESET"
config set jobs 7
check "the value a run reads is the one changed" 'grep -q "{\"mine\":{\"jobs\":1},\"parallel_encoding\":{\"jobs\":7},\"jobs\":3}" "$PRESET"'
echo '{"output_quality":10,"image_process":{"output_quality":20,"output_quality":30}}' > "$PRESET"
config unset output_quality
check "unset removes duplicates" '[ "$(cat "$PRESET")" = "{\"output_quality\":10,\"image_process\":{}}" ]'
echo '{"HandBrake_hw_decoding":false}' > "$PRESET"
check "older name read" 'value_is hardware_decoding false'
config unset hardware_decoding
check "older name unset too" 'value_is hardware_decoding true && [ "$(cat "$PRESET")" = "{}" ]'

echo "config with a preset of its own (-p)"
config_home own
echo '{"image_process":{"output_ext":".png"}}' > "$HOME/.config/incoming/preset/travel.json"
config set output_quality 60 -p travel; status=$?
check "written to that preset only" '[ $status -eq 0 ] && cmp -s "$PRESET" "$CONFIG_DIR/preset/preset.json" && grep -q "\"output_quality\":60" "$HOME/.config/incoming/preset/travel.json"'
check "its value is used with -p" '[ "$("$BIN" config get output_quality -p travel)" = 60 ] && value_is output_quality 85'
check "others come from the default preset" '[ "$("$BIN" config get codec -p travel)" = h265 ]'
config get output_quality -p nowhere; check "missing preset: status 1" '[ $? -eq 1 ]'

echo "config leaves damaged and protected files alone"
config_home damaged
printf '{\n"image_process":{"output_quality":85,}\n}' > "$PRESET"; cp "$PRESET" "$WORK/before"
config set output_quality 90; status=$?
check "invalid JSON: status 1 and its line" '[ $status -eq 1 ] && grep -q "line 2" "$WORK/stderr"'
check "invalid JSON: unchanged" 'cmp -s "$PRESET" "$WORK/before" && [ ! -e "$PRESET.bak" ]'
config list; status=$?
check "list still shows settings.json" '[ $status -eq 1 ] && grep -q "src_dir_path" "$WORK/stdout"'
printf '{"image_process":{"output_quality":85}}\0tail' > "$PRESET"; cp "$PRESET" "$WORK/before"
config set output_quality 90; status=$?
check "text after a NUL byte is not lost" '[ $status -eq 1 ] && cmp -s "$PRESET" "$WORK/before"'
echo '{"image_process":[1]}' > "$PRESET"
config set output_quality 90; check "wrong kind of section: status 1" '[ $? -eq 1 ] && [ "$(cat "$PRESET")" = "{\"image_process\":[1]}" ]'
echo '{"image_process":{"output_quality":500,"output_ext":".jpg"}}' > "$PRESET"
config get output_quality; check "invalid value: default used and said" 'grep -qx 85 "$WORK/stdout" && grep -q "Warning: output_quality" "$WORK/stderr"'
config set output_quality 80; check "invalid value can be repaired" 'value_is output_quality 80'
cp "$PRESET" "$WORK/before"; cp "$PRESET.bak" "$WORK/before-backup"
(trap '' XFSZ; ulimit -f 0; "$BIN" config set output_quality 10 >/dev/null 2>&1); status=$?
check "failed write: status 1, nothing changed or left" '[ $status -eq 1 ] && cmp -s "$PRESET" "$WORK/before" && cmp -s "$PRESET.bak" "$WORK/before-backup" && [ "$(ls -A "$HOME/.config/incoming/preset" | wc -l | tr -d " ")" -eq 2 ]'
if [ "$(id -u)" -ne 0 ]; then
    chmod 400 "$PRESET"
    config set output_quality 10; check "read-only file: refused" '[ $? -eq 1 ] && cmp -s "$PRESET" "$WORK/before"'
fi
rm "$SETTINGS"; config set output_quality 10; check "no settings.json: status 1" '[ $? -eq 1 ]'

echo "config follows links and allows several changes at once"
config_home linked
mkdir "$WORK/dotfiles"; mv "$PRESET" "$WORK/dotfiles/p.json"; ln -s "$WORK/dotfiles/p.json" "$PRESET"
config set output_quality 91
check "link kept, its target changed" '[ -L "$PRESET" ] && grep -q "\"output_quality\":91" "$WORK/dotfiles/p.json"'
for pair in "output_quality 11" "parallel_jobs 5" "jobs 6" "max_jobs 7" "encode_engines 1" "codec h264" \
    "max_width 1920" "max_height 1080" "audio_bitrate 256" "output_ext png" "subtitles on" "deinterlace on"; do
    "$BIN" config set $pair >/dev/null 2>&1 &
done
wait
check "none of twelve parallel changes lost" 'value_is output_quality 11 && value_is parallel_jobs 5 && value_is jobs 6 && value_is max_jobs 7 && value_is encode_engines 1 && value_is codec h264 && value_is max_width 1920 && value_is max_height 1080 && value_is audio_bitrate 256 && value_is output_ext .png && value_is subtitles true && value_is deinterlace true'

echo "config says when a change has no effect yet"
config_home notes
config set jobs 4; check "jobs needs fixed mode" 'grep -q "Note: used when parallel_encoding.mode is fixed" "$WORK/stdout"'
config set codec av1; check "av1 needs another speed" 'grep -q "Note: av1 needs a number" "$WORK/stdout"'
config set max_width 1280; check "ffmpeg settings need the engine" 'grep -q "Note: used when video_engine is ffmpeg" "$WORK/stdout"'
config --help; check "help" '[ $? -eq 0 ] && grep -q "config set output_quality 90" "$WORK/stdout"'

echo
echo "passed: $PASS, failed: $FAIL"
[ "$FAIL" -eq 0 ]
