<p align="center">
  <img src="images/incoming-icon-256.png" alt="incoming app icon" width="128" height="128">
</p>

<h1 align="center">incoming</h1>

<p align="center">
  Convert images and videos, extract archives, and organize files from the command line.
</p>

<p align="center">
  <a href="https://github.com/week-end-manufacture/incoming/actions/workflows/build-test.yml"><img src="https://github.com/week-end-manufacture/incoming/actions/workflows/build-test.yml/badge.svg?branch=master" alt="Build and test"></a>
  <a href="https://github.com/week-end-manufacture/incoming/releases"><img src="https://img.shields.io/github/v/release/week-end-manufacture/incoming?sort=semver" alt="Latest release"></a>
  <a href="./LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
</p>

`incoming` is a POSIX C program that recursively scans an input directory (or
a single file), converts images and videos, extracts archives, and copies other
files to an output directory.

- Version: **1.3.0**
- Implementation: C11
- License: [MIT](./LICENSE)
- Repository: <https://github.com/week-end-manufacture/incoming>

## Supported Platforms

"Tested" means that GitHub Actions installs the package there on every change
and converts real images, archives and videos with that system's own tools.

| Platform | CPU | Install with | Images, archives, copies | Videos |
| --- | --- | --- | --- | --- |
| macOS | Apple silicon | Homebrew | Yes | Yes, with hardware encoding |
| Ubuntu 22.04, 24.04, 26.04 | x86_64, arm64 | deb | Tested | Tested |
| Debian 12, 13 | x86_64, arm64 | deb | Tested | Tested |
| Fedora 44, 45 | x86_64, arm64 | rpm | Tested | Tested, with HandBrake from RPM Fusion |
| Arch Linux | x86_64 | pkg.tar.zst | Tested | Tested |
| Alpine 3.25 | x86_64, arm64 | apk | Tested | Tested |
| Rocky Linux 9, 10 | x86_64, arm64 | rpm, with EPEL | Tested | No HandBrake package |
| openSUSE Tumbleweed | x86_64, arm64 | rpm | Tested | Not tested; HandBrake is in Packman |
| Linux with Homebrew | x86_64, arm64 | Homebrew | Installs; only copying tested | Not tested |
| Other Linux distributions | x86_64, arm64 | tar.gz | Not tested | Not tested |

Intel Macs, WSL and 32-bit systems are not tested. Windows itself is not
supported.

Notes on speed and hardware:

- Images convert in parallel on every platform, one per CPU core by default.
  In a container or a systemd service, only the CPUs and memory that it is
  allowed to use count.
- Hardware video encoding (VideoToolbox) is macOS only. On Linux the example
  preset is encoded in software with x265, which is slower. For an NVIDIA,
  Intel or AMD encoder, export a preset with that encoder from HandBrake and
  set `HandBrake_presets_path` to it.

## Features

- Recursively process input directories and their subdirectories
- Convert images with ImageMagick `magick` (or `convert` from ImageMagick 6).
  The decoder is chosen from the file extension, never from the file's
  content, so a `.jpg` that is really SVG, PostScript or PDF is rejected, and
  memory, size and time limits stop oversized or crafted images
- Convert videos with HandBrakeCLI and a HandBrake preset, or with ffmpeg alone
- Extract ZIP, RAR, and 7z archives
- Show and change settings with `incoming config`, checked before they are saved
- Copy files with unknown extensions without conversion
- Configure input and output extensions and image quality
- Keep the original when converting would only make it larger
- Preview the output structure with `--dummy`
- Delete successfully converted or copied source files with `--unlink`
- Write processing logs and display per-file progress
- Show each video's format, size and bit rate before and after conversion, and
  a summary of what the images became
- Show the versions of HandBrake, ffmpeg and the other programs a run uses,
  and which of them changed since the last run

> **Note:** The C implementation classifies files by extension. It does not
> inspect MIME types, so file extensions must be correct.

## Supported File Types

### Images

The default image extensions are:

`.jpg`, `.jpeg`, `.png`, `.bmp`, `.tiff`, `.tif`, `.heic`, `.heif`, `.avif`,
`.webp`

Images are converted to `.jpg` by default while keeping the original base name.
For example, `photo.png` becomes `photo.jpg` in the output directory.

Photos keep their EXIF data, such as the date and the location, also when they
come from HEIC, AVIF or WebP.

- To leave a format alone, list only the others:
  `incoming config set input_ext jpg,jpeg,png,bmp,tiff,tif` copies HEIC, AVIF
  and WebP files as they are.
- Animated WebP, AVIF and HEIC files are copied as they are.
- HEIC, AVIF and WebP files that ImageMagick cannot read are copied as they
  are, with a warning, and do not count as failed. When metadata is to be
  removed they do fail, and nothing is written for them. Not every ImageMagick
  has the decoders; Homebrew's has them all. Where HEIC files are only copied,
  install the decoder:

  | Distribution | Command |
  | --- | --- |
  | Debian, Ubuntu | `sudo apt install libheif-plugin-libde265` |
  | Fedora | `sudo dnf install ImageMagick-heic libheif-freeworld`, with [RPM Fusion](https://rpmfusion.org/Configuration) |
  | Arch Linux | `sudo pacman -S libheif` |

### Videos

The default video extensions are:

`.asf`, `.avi`, `.flv`, `.mkv`, `.mov`, `.mp4`, `.mpeg`, `.ts`, `.webm`,
`.wmv`, `.m4v`, `.mpg`, `.mts`, `.m2ts`, `.vob`, `.evo`

`input_video_ext` changes the list.

Videos are converted to `.mp4` by default and encoded according to the
configured HandBrake preset. HandBrakeCLI does this by default; see
[Video Engine](#video-engine) for ffmpeg, which works without HandBrake.

### Archives

- `.zip`: `unzip`
- `.rar`: `unrar`, or 7-Zip when `unrar` is not installed
- `.7z`: `7z`, `7zz` or `7za` (7-Zip)

Archives are extracted in the directory containing the source archive, not in
the output directory. The program creates a directory named
`<filename>_zip`, `<filename>_rar`, or `<filename>_7z`.

Archives are extracted before the input is scanned, so their contents are
converted or copied in the same run (to `<output>/<filename>_zip/...`).
Extraction never asks for input. Each archive is first extracted into a new,
hidden `.ic-extract-*` folder; symbolic links, devices and other special files
are removed there, so nothing extracted can point outside its folder, and only
then are the files moved into `<filename>_<type>`. Files left there by an
earlier extraction are replaced, and a link standing where an extracted folder
goes is replaced by the folder, never followed.

Before a ZIP archive is extracted, its listing is checked: an archive whose
contents would not fit on the disk, or that expands more than 200 times past
1 GiB (a "zip bomb"), is not extracted and is copied as it is. Keep `unrar`
and `7z` up to date: older versions have path traversal bugs (for 7z, install
the `sevenzip` formula, 7-Zip 25.00 or later).

Archives found inside an extracted archive are extracted too, up to three
levels deep. An archive nested deeper, or one that fails to extract, is copied
to the output as it is, so nothing in the input is left out.

Set `archive_process.archive_process_toggle` to `false` in the preset to turn
extraction off. Archives are then copied to the output unchanged, like any
other file, and no `<filename>_<type>` directory is created. Directories left
in the input by earlier extractions are ordinary directories and are still
copied; delete them if they are no longer needed.

### Other Files

Files with unsupported extensions are copied without conversion while
preserving their relative directory structure, permissions and dates.

## Requirements

### Discord Pull Request Notifications

Pull requests targeting `master` are announced in Discord when opened, updated,
reopened, or marked ready for review. The message uses the PR title and body as
release notes, so include a user-facing summary of the changes in the PR
description.

Add a repository Actions secret named `DISCORD_WEBHOOK_URL` containing the
Discord channel's webhook URL. GitHub does not provide repository secrets to
workflows triggered by pull requests from forks, so those PRs cannot be
announced by this workflow.

### Operating System

macOS or Linux; see [Supported Platforms](#supported-platforms).

### Build Tools

- A C11-compatible compiler (`cc`, `clang`, or `gcc`)
- `make`

### Runtime Commands

The required commands depend on the file types being processed.

| Feature | Command |
| --- | --- |
| Image conversion | `magick` or `convert` (ImageMagick) |
| Video conversion | `HandBrakeCLI`, or `ffmpeg` and `ffprobe` 4.4 or later |
| ZIP extraction | `unzip` |
| RAR extraction | `unrar`, or `7z`/`7zz` with RAR support |
| 7z extraction | `7z`, `7zz` or `7za` |

On macOS with Homebrew:

```sh
brew install imagemagick handbrake sevenzip ffmpeg
```

On Debian or Ubuntu:

```sh
sudo apt install imagemagick handbrake-cli ffmpeg unzip 7zip
```

`unzip` is included with macOS. For RAR, 7-Zip is used when there is no
`unrar`; Debian and Ubuntu package its RAR support separately as `7zip-rar`.

`ffprobe` (part of `ffmpeg`) reads the [video details](#video-details) and is
used by `--unlink` to check a converted video's duration before its source is
deleted.

## Installation

### Linux Packages

Every release since 1.2.0 has packages for x86_64 (`amd64`) and arm64 on the
[Releases](https://github.com/week-end-manufacture/incoming/releases) page.
Download the one for your distribution and CPU, then run the matching command
in the download folder:

| Distribution | Command |
| --- | --- |
| Debian, Ubuntu | `sudo apt install ./incoming_*.deb` |
| Fedora, Rocky Linux | `sudo dnf install ./incoming-*.rpm` |
| openSUSE | `sudo zypper install --allow-unsigned-rpm ./incoming-*.rpm` |
| Arch Linux | `sudo pacman -U ./incoming-*.pkg.tar.zst` |
| Alpine | `sudo apk add --allow-untrusted ./incoming_*.apk` |
| Any other | unpack `incoming-*-linux-*.tar.gz` and copy `incoming` to `/usr/local/bin` |

The program is one statically linked file, so it does not depend on the
distribution's C library. The packages bring in the converters the
distribution has. Some do not have all of them:

- Debian, Ubuntu: name the converters as well, because apt can leave out
  recommended packages without saying so:
  `sudo apt install ./incoming_*.deb imagemagick handbrake-cli ffmpeg unzip 7zip`
- Fedora: HandBrake comes from [RPM Fusion](https://rpmfusion.org/Configuration)
  (free). Enable it, then run
  `sudo dnf install --allowerasing ./incoming-*.rpm HandBrake-cli`, which also
  replaces Fedora's reduced `ffmpeg-free` with the full `ffmpeg`.
- Rocky Linux: run `sudo dnf install epel-release` first, for ImageMagick.
  There is no HandBrake package. Videos need an `ffmpeg` with x265, which EPEL
  does not have.
- openSUSE: HandBrake comes from the Packman repository.
- Alpine: enable the community repository and add `handbrake`.

incoming then runs with its default settings. To change them, copy them to
your home folder:

```sh
mkdir -p ~/.config/incoming
cp -Rn /usr/share/incoming/config/* ~/.config/incoming/
```

The packages are not signed. `SHA256SUMS` on the release page lists their
checksums. To update, install the package of the newer release.

### Build from Source

```sh
git clone https://github.com/week-end-manufacture/incoming.git
cd incoming/src
make
```

The executable is created at `src/incoming`.

To install it to a system directory:

```sh
cd src
make
sudo make install PREFIX=/usr/local
```

Because the Makefile installs to `$(PREFIX)/bin`, explicitly setting
`PREFIX` is recommended when choosing a system-wide installation path. The
default settings go to `$(PREFIX)/share/incoming/config`.

### Homebrew Formula

The Formula lives in the
[week-end-manufacture/homebrew-incoming](https://github.com/week-end-manufacture/homebrew-incoming)
tap. It builds the C program and declares ImageMagick, HandBrake, sevenzip and
ffmpeg as dependencies.

```sh
brew tap week-end-manufacture/incoming
brew trust --formula week-end-manufacture/incoming/incoming
brew install incoming
```

The same commands work on macOS and on
[Linux](https://docs.brew.sh/Homebrew-on-Linux).

Homebrew refuses formulae from third-party taps until they are trusted, which
is what `brew trust` does. Older Homebrew versions have no `brew trust`
command and need only the other two lines.

When installed through the Formula, the default settings are placed under
Homebrew's `share/incoming` directory. To change them, copy them to your home
folder:

```sh
mkdir -p ~/.config/incoming
cp -Rn "$(brew --prefix)/share/incoming/config/"* ~/.config/incoming/
```

## Configuration

At startup, the program reads:

```text
~/.config/incoming/settings.json
```

Without this file, incoming uses the default settings it was installed with,
says so at the start of the run, and shows the commands that copy them to your
home folder for changing. Give the input with `-i`; without `-o`, the output
goes to `[IC]<input>` next to it. The default settings are looked for next to
the program (`config`), in `../share/incoming/config` from there, and in the
`share` directories of Homebrew and the Linux packages. A preset that is
already in `~/.config/incoming` is used instead of the default one.

A file that is there must be valid JSON and contain these required keys, or
the run fails:

- `src_dir_path`
- `dst_dir_path`
- `default_preset_path`

Minimal example:

```json
{
  "src_dir_path": "/Users/you/Incoming",
  "dst_dir_path": "/Users/you/Outgoing",
  "default_preset_path": ".config/incoming/preset/preset.json"
}
```

If `default_preset_path` starts with `/`, it is treated as an absolute path.
Otherwise, `$HOME` is prepended.

### Change Settings from the Command Line

`incoming config` shows and changes the settings below without opening the
JSON files:

```sh
incoming config list                       # every setting, its value and what it accepts
incoming config get output_quality         # the value a run would use
incoming config set output_quality 90
incoming config set video_engine ffmpeg
incoming config set src_dir_path "/Users/you/My Photos"
incoming config unset output_quality       # back to the default
incoming config set output_quality 60 -p travel   # in preset/travel.json
```

- incoming finds the right file itself: `settings.json`, the preset in
  `default_preset_path`, or with `-p NAME` that preset.
- A setting can be named by its key alone (`jobs`) or with the objects around
  it (`parallel_encoding.jobs`). An unknown name gets suggestions.
- A value that a run could not use is refused, and the message says what is
  allowed. Switches take `true`/`false`, `on`/`off` or `yes`/`no`.
- Only the named setting changes. Order, spacing and keys incoming does not
  know stay as they are.
- The new file replaces the old one in one step, so a crash or a full disk
  never leaves half a file. The version before the change is kept next to it,
  as `settings.json.bak` or `<preset>.json.bak`; copy it back to undo the last
  change.
- A file that is not valid JSON is not touched; the message names the line to
  repair.
- A relative `src_dir_path` or `dst_dir_path` is stored as an absolute path, so
  it means the same folder wherever incoming is started.

The exit status is 0 on success, 2 for a wrong name or value, and 1 when a
file cannot be read or written, so it can be used in scripts.

### Logging

The optional `logging` settings control the log file and report destination:

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `log_filename` | string | `ic_log.log` (example settings: `incoming.log`) | Log filename used when no custom path is set |
| `custom_log_file_path` | string | empty | Log directory; relative paths are resolved from `$HOME`, and `log_filename` is appended |
| `create_log_dst_dir_toggle` | boolean | `true` | Create the log directory when it does not exist |

When `custom_log_file_path` is empty, the log is written under
`~/.config/log/`. The report is written in the same directory as the
log file. The log path is shown at the start of every run.

Once the log passes 10 MB it is renamed to `incoming.log.1`, and older copies
move up to `incoming.log.5`; the oldest is deleted. Each run writes one
`report_<date>_<time>.txt`, and only the 100 newest reports are kept. New log
and report files are readable by their owner only, since they list file
paths.

### Image and Video Presets

The default preset is the JSON file referenced by `default_preset_path`.
The `-p` option overrides it with a preset from:

```text
~/.config/incoming/preset/<name>.json
```

The C implementation reads these preset keys:

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `image_process_toggle` | boolean | `true` | Enable image conversion |
| `video_process_toggle` | boolean | `true` | Enable video conversion |
| `archive_process.archive_process_toggle` | boolean | `true` | Extract ZIP, RAR and 7z archives; `false` copies them unchanged |
| `process_hidden_files_toggle` | boolean | `true` | Include files and directories whose names start with `.` |
| `keep_original_if_larger` | boolean | `true` | Use the source when its conversion is larger; see [Larger Results](#larger-results) |
| `image_process.input_ext` | string | see [Images](#images) | Images to convert, such as `jpg,png`; others are copied. Also possible: `gif`, `jp2`, `jxl` |
| `image_process.output_ext` | string | `.jpg` | Image output extension |
| `image_process.output_quality` | integer | `85` | ImageMagick output quality from `0` to `100` |
| `image_process.parallel_jobs` | integer | `0` | Images converted at once (1-16); `0` means one per performance core, at most one per GB of memory |
| `video_process.input_video_ext` | string | see [Videos](#videos) | Videos to convert; others are copied. Also possible: `3gp`, `mxf`, `ogv` |
| `video_process.output_video_ext` | string | `.mp4` | Video output extension |
| `remove_all_exif_data` | boolean | `false` | Remove EXIF, XMP, IPTC and comments; the colour (ICC) profile is kept |
| `remove_only_gps_exif_data` | boolean | `false` | Remove only location (GPS) data with `exiftool`; without `exiftool`, all EXIF is removed instead |
| `video_process.video_engine` | string | `handbrake` | `handbrake` or `ffmpeg`; see Video Engine |
| `video_process.hardware_decoding` | boolean | `true` | On macOS, decode on the media engine (VideoToolbox); `HandBrake_hw_decoding` is its older name |
| `video_process.ffmpeg` | object | none | Video settings of the `ffmpeg` engine; see Video Engine |
| `HandBrake_presets_path` | string | none | HandBrake preset JSON path, for the `handbrake` engine |
| `video_process.parallel_encoding.mode` | string | `auto` | `auto`, `fixed` or `off`; see Concurrent Video Encoding |
| `video_process.parallel_encoding.jobs` | integer | `2` | Videos converted at once in `fixed` mode (1-16) |
| `video_process.parallel_encoding.encode_engines` | integer | `0` | Hardware encode engines; `0` detects them |
| `video_process.parallel_encoding.jobs_per_engine` | integer | `3` | Jobs per encode engine in `auto` mode |
| `video_process.parallel_encoding.max_jobs` | integer | `8` | Upper limit in every mode |

### Video Engine

HandBrakeCLI converts videos by default, with the HandBrake preset in
`HandBrake_presets_path`. To convert with ffmpeg instead, set `video_engine` to
`ffmpeg`, or add `-e ffmpeg` for one run (`-e handbrake` for the opposite).

#### ffmpeg

The `ffmpeg` engine does not depend on HandBrake. HandBrake need not be
installed, it is never started, and an update of it changes nothing: the
settings are in the preset, in `video_process.ffmpeg`.

```json
"video_engine":"ffmpeg",
"ffmpeg":{
    "codec":"h265",
    "bit_depth":8,
    "hardware_encoder":true,
    "hardware_quality":50,
    "software_quality":24,
    "software_speed":"fast"
}
```

| Key | Default | Description |
| --- | --- | --- |
| `codec` | required | `h264`, `h265` or `av1` |
| `bit_depth` | `8` | `8` or `10` |
| `hardware_encoder` | `true` | On macOS, encode with VideoToolbox (not AV1 or 10-bit H.264); elsewhere the software encoder is always used |
| `hardware_quality` | `50` | VideoToolbox quality, 1-100; higher is better |
| `software_quality` | h264 `22`, h265 `24`, av1 `30` | x264, x265 or SVT-AV1 quality (CRF); lower is better |
| `software_speed` | `fast`, av1 `8` | Speed preset of the software encoder |
| `max_width`, `max_height` | `0` | Shrink larger videos, keeping their shape; `0` means no limit |
| `max_frame_rate` | `0` | Lower higher frame rates; `0` means no limit |
| `crop_black_borders` | `false` | Detect and cut off black borders |
| `deinterlace` | `false` | Deinterlace interlaced videos |
| `subtitles` | `false` | Keep subtitle tracks the output format can hold |
| `audio_bitrate` | `320` | Kbit/s for audio that is not AAC; AAC is copied. Lowered to what the encoder allows |

A `.mkv` in `output_video_ext` writes Matroska files. Every audio track,
chapters, dates and colors are kept.

The other settings are tuned to give what HandBrake gives, so the example
settings and the example HandBrake preset make the same video. incoming asks
the installed ffmpeg which options and encoders it has instead of relying on
one version. The ffmpeg command of every video is written to the log. A video
that the media engine fails to decode is converted again with software
decoding.

A preset without `ffmpeg.codec`, such as one from an older version of incoming,
takes its video settings from the file in `HandBrake_presets_path`. ffmpeg reads
that file itself: its encoder, quality, speed, size, crop, frame rate, audio,
subtitles and chapters apply. What only HandBrake can do is left out, and the
log names it: noise reduction, sharpening, deblocking, detelecine, rotation,
padding, burned-in subtitles, grayscale, upscaling, WebM and two-pass encoding.
An encoder ffmpeg does not have is replaced by the software encoder for the same
format. Without that file either, H.265 with the defaults above is used.

When ffmpeg is missing or cannot encode the format, the videos fail and the log
says why.

#### HandBrake

When HandBrakeCLI is not installed, ffmpeg stands in for it with the same
HandBrake preset, and the log says so.

ffmpeg also converts single videos whose AAC audio has gaps, that is, stretches
the file holds no sound for. When HandBrake copies such a track it closes the
gaps, so everything after them is heard too early. ffmpeg keeps them, and the
same HandBrake preset applies. The log names these videos. Only MP4 and MOV
files tell enough to find the gaps, from half a second in total. Without
ffmpeg, HandBrake converts them and the log warns about the sound.

If the HandBrake preset path is relative, `$HOME` is prepended. An example
preset is included at:

```text
src/config/handbrake_preset.json
```

A preset exported from HandBrake works as it is. When the file holds several
presets, the one marked as default is used, or else the first. Give a preset
of your own a name that none of HandBrake's built-in presets has, because
HandBrakeCLI looks presets up by name.

HandBrakeCLI ignores the preset's `VideoHWDecode` value and decodes in software
unless `--enable-hw-decoding` is given, so incoming passes it on macOS (13 or
later). Decoding, cropping and scaling then run on the media engine together
with the VideoToolbox encoder; sources VideoToolbox cannot decode fall back to
software decoding automatically.

VideoToolbox encoders exist only on macOS. Elsewhere, a preset that names one
(`vt_h264`, `vt_h265`, `vt_h265_10bit`), like the example preset, is encoded
with `x264`, `x265` or `x265_10bit` instead: encoder preset `fast`, quality 22
(x264) or 24 (x265). The log says so. The rest of the preset applies as it is,
and a preset with any other encoder is left alone.

The example HandBrake preset uses the VideoToolbox `speed` encoder preset,
passes AAC audio through unchanged (other audio is encoded with Apple AAC), and
turns automatic cropping off.

### Concurrent Video Encoding

Several video jobs can run at once. A single HandBrake job does not keep a
hardware encoder busy all the time (demuxing, audio, filters and file I/O run
on the CPU between frames), so more jobs fill those gaps. Measured on an
Apple M4 Pro (one encode engine) with nine 1080p/4K clips: 2 jobs were 1.3x
faster than 1, 3 jobs 1.5-1.6x, and 4 jobs no faster than 3. That is why
`auto` uses 3 jobs per encode engine.

```json
"video_process":{
    "parallel_encoding":{
        "mode":"auto",
        "jobs":2,
        "encode_engines":0,
        "jobs_per_engine":3,
        "max_jobs":8
    }
}
```

- `off`: one video at a time, exactly as before.
- `fixed`: `jobs` videos at a time.
- `auto`: only when the videos are encoded with VideoToolbox. The number of hardware video encode
  engines is detected from the chip (Apple M-series base and Pro: 1, Max: 2,
  Ultra: 4; Intel Macs: 1) or taken from `encode_engines`, then multiplied by
  `jobs_per_engine`. The result is kept to half the performance cores and one
  job per 2 GB of memory. A software encoder (x264, x265, SVT-AV1) already
  uses every CPU core, so `auto` runs one job for it.

Every mode is limited by `max_jobs` and by the number of videos. The chosen
number and the reason are printed (`Video Process (total: N, jobs: J)`) and
written to the log (`Video jobs: ...`). `-j N` or `--video_jobs N|auto` on the
command line overrides the preset for one run.

### Open the Configuration Directory

```sh
incoming --settings
```

This prints the path of `~/.config/incoming` and opens it with `open` (macOS) or
`xdg-open` (Linux desktops). Because the program loads the configuration before
handling this option, copy the example configuration first when setting up a
new installation.

## Usage

```text
incoming [options]
incoming config list | get KEY | set KEY VALUE | unset KEY [-p NAME]
```

`incoming config` is described in
[Change Settings from the Command Line](#change-settings-from-the-command-line).

| Option | Description |
| --- | --- |
| `-i PATH`, `--src_dir_path PATH` | Input directory or single input file |
| `-o PATH`, `--dst_dir_path PATH` | Output directory |
| `-p NAME`, `--user_preset NAME` | Use `~/.config/incoming/preset/NAME.json` |
| `-s`, `--settings` | Open the configuration directory |
| `-d`, `--dummy` | Create dummy files instead of converting or copying |
| `-u`, `--unlink` | Delete successfully processed source files |
| `-n`, `--dry-run` | Show what each file would become, changing nothing |
| `-j N`, `--video_jobs N` | Convert up to `N` videos at once (`auto` uses the preset rules) |
| `-J N`, `--image_jobs N` | Convert up to `N` images at once (`auto`: one per performance core) |
| `-e NAME`, `--video_engine NAME` | Convert videos with `handbrake` or `ffmpeg` |
| `-v`, `--version` | Print the version |
| `-h`, `--help` | Print help |

Command-line values for `-i`, `-o`, and `-p` take precedence over the
configuration file.

When a run starts in a terminal at least 80 columns wide, incoming shows its
icon and name as a banner. The icon uses 24-bit color when `COLORTERM` is
`truecolor` or `24bit`, and 256 colors otherwise. Set `NO_COLOR=1` for a
monochrome outline. Piped or redirected output gets the plain version line.

### Module Versions

Next come the versions of the programs the run uses. When one was updated,
installed or removed since the last run, that is listed too:

```text
Modules
- HandBrake    1.11.2
- ffmpeg       9.1
- ImageMagick  7.1.2-3
- UnZip        6.00
- 7-Zip        25.01

Changed since the last run
- HandBrake    1.11.1 -> 1.11.2
```

Only programs the settings call for are listed: no HandBrake with
`--video_engine ffmpeg`, and no ImageMagick with image processing off. A
change is shown once, by the next run that uses the program, and both lists
also go to the log. The versions are kept in `module_versions.txt` in the log
directory (`~/.config/log` by default); without that file the next run has
nothing to compare with. `--dry-run` shows changes but does not save them. A
program that does not answer within 5 seconds is shown without a version, and
the run goes on.

### Video Details

For each video, incoming shows the source (`ASIS`) and what the settings make
of it (`TOBE`) when the conversion starts, and what really changed when it is
done:

```text
[1/12] Encoding: trip.mov ==> .mp4
  ASIS  H.264 | 3840x2160 | 59.94 fps | 60.1 Mbps | 3.15 GB
  TOBE  H.265 | 3840x2160 | 59.94 fps | quality 50
[1/12] DONE trip.mov [2026-12-27 10:12:45] (processing time: 00:02:31)
  H.264 -> H.265 | 3840x2160 | 60.1 -> 22.4 Mbps | 3.15 GB -> 1.18 GB (-63%)
```

- `TOBE` holds only what is known before encoding. The size and bit rate depend
  on the picture, so they come with the result, read from the finished file.
- `quality` is the scale of hardware encoders such as VideoToolbox, where higher
  is better. `CRF` is the scale of x264, x265 and SVT-AV1, where lower is better.
- With HandBrake, a preset that limits or crops the picture shows its limits
  (`max 1920x1080`, `black borders cropped`), because HandBrake works out the
  final picture itself. The ffmpeg engine shows the exact one.
- The bit rate is that of the whole file, sound included. More than 8 bits per
  color are named (`H.265 10-bit`), and the result shows the frame rate only
  when it changed.
- Several videos at once start and finish in any order, so the result repeats
  the old values next to the new ones.

The details are read with `ffprobe`. Without it, or when it cannot read a file
or takes longer than 10 seconds, HandBrake converts all the same and only the
file sizes and settings are shown. The log gets the same lines, and the
[report](#report) the result of each video.

### Image Details

Images are often many and quick, so the screen shows a summary: the settings
(`TOBE`) first, then what each source format became, and the images that grew.

```text
Image Process (total: 240, jobs: 8)
  TOBE  JPEG | quality 85
Image Process: [██████████████████████████████████████████████████] 100.0%
  JPEG -> JPEG | 212 files | 1.21 GB -> 540.0 MB (-56%)
  PNG -> JPEG  |  28 files | 665.6 MB -> 72.0 MB (-89%)
  Total        | 240 files | 1.86 GB -> 612.0 MB (-68%)
  Larger than the source: 1 file
    IMG_0012.heic | 1.66 MB -> 2.01 MB (+21%)
```

- An image can grow when it changes its format, for example from HEIC to JPEG.
  The five that grew most are listed, with the number of the others.
- Images whose original was kept because converting made it larger are counted
  in a line of their own; see [Larger Results](#larger-results).
- A run with a single image shows that image instead of the summary.
- The log and the [report](#report) have a line for every image, with its width
  and height: `PNG -> JPEG | 4032x3024 | 23.57 MB -> 2.03 MB (-91%)`.
- An image with several pages counts as one file, with the size of all its pages.
- Images that could not be converted are not counted.

### Larger Results

A file that is already compressed well can become larger when it is converted
again. incoming then puts the original in the output instead, under the name
the conversion would have had, and says so:

```text
  JPEG | 800x600 | 14.48 KB | original kept, converted it would be 24.29 KB
```

This is done only when the original is as good as the conversion:

- An image must already have the output format. A HEIC photo that grows as a
  JPEG stays a JPEG.
- A video must have the output extension, the same picture size, and the
  output's video format or 8-bit H.264. `ffprobe` is needed to tell.
- With `remove_all_exif_data` or `remove_only_gps_exif_data`, images are always
  converted, because the original still has that data.

An original keeps its EXIF orientation instead of being turned upright. To
always convert, run `incoming config set keep_original_if_larger off`.

### Summary

Every run ends with what it came to:

```text
Summary
  incoming   34.78 GB   25 files
  outgoing   16.58 GB   25 files  (23 converted · 2 kept)
  saved      18.20 GB   -52%
  time       2026-12-27 13:15:02 → 14:26:21  (1h 11m 19s)
  report     ~/.config/log/report_20261227_142621.txt
```

- `kept` are originals used because converting made them larger (see
  [Larger Results](#larger-results)), and `copied` are files copied as they are.
- `saved` compares the output with the sources that have one, so a failed file
  never looks like space that was saved. It reads `added` when the output is
  larger, and is left out when nothing was converted.
- An extracted archive is not counted itself, only the files from it.
- More lines appear only when there is something to say: `failed` with the names
  of up to five files, `skipped` for images or videos whose processing is off,
  `sources` with `--unlink`, and `log` when it has details about a problem.
- A run stopped with Ctrl-C shows `Summary (interrupted)`, and the files it did
  not get to as `unfinished`.

### Report

The report has the whole run in one file: when it ran and with which settings,
the summary, what went wrong and why, and then every file, sorted by its path.

```text
incoming report
===============
Status       completed, 1 file failed
Started      2026-12-27 13:15:02 +0900
Finished     2026-12-27 14:26:21 +0900
Duration     1h 11m 19s

Source       /Users/you/Incoming
Destination  /Users/you/Outgoing
Preset       /Users/you/.config/incoming/preset/preset.json
Images       JPEG | quality 85
Videos       H.265 | quality 50 | HandBrake | /Users/you/.config/incoming/handbrake_preset.json
Log          /Users/you/.config/log/incoming.log
Version      1.3.0

Summary
-------
  incoming   3.17 GB   3 files
  outgoing   1.18 GB   2 files  (2 converted)
  saved      1.99 GB   -63%
  failed     1.20 MB   1 file

Problems | 1 file
-----------------
  clips/broken.mov
    failed: ffprobe finds no readable video in '/Users/you/Incoming/clips/broken.mov'

Videos | 1 file | 3.15 GB -> 1.18 GB (-63%) | 1h 10m 2s of processing
---------------------------------------------------------------------
  trip.mov -> trip.mp4
    H.264 -> H.265 | 3840x2160 | 60.1 -> 22.4 Mbps | 3.15 GB -> 1.18 GB (-63%) | 1h 10m 2s

Images | 1 file | 23.57 MB -> 2.03 MB (-91%) | 0.4s of processing
-----------------------------------------------------------------
  2026/scan.png -> 2026/scan.jpg
    PNG -> JPEG | 4032x3024 | 23.57 MB -> 2.03 MB (-91%) | 0.4s
```

- Paths are given below the source and destination folders.
- `Problems` also lists files that have an output: an archive that could not be
  extracted and was copied, or a source that `--unlink` kept, with the reason.
- Files converted at the same time each count in full, so the processing time of
  a part can be longer than the run.
- Copied, skipped and unfinished files and extracted archives have parts of
  their own. Parts without files are left out.

### Basic Processing

```sh
incoming -i "/Users/you/Incoming" -o "/Users/you/Outgoing"
```

If the input and output paths are omitted, the values from the configuration
file are used:

```sh
incoming
```

With no output path in either place, the output goes to `[IC]<input>` next
to the input, as when the output is the same as the input. With no input path
in either place, the program stops with exit status 2.

### Select a Preset

```sh
incoming -p travel
```

This uses `~/.config/incoming/preset/travel.json`.

### See What a Run Would Do

```sh
incoming --dry-run -i "/Users/you/Incoming" -o "/Users/you/Outgoing"
```

`--dry-run` lists every file with what would happen to it (convert, extract,
copy or skip) and the path it would get, including the ` (N)` suffix used
next to existing files, then a summary. Nothing is converted, copied,
extracted, moved or deleted, and the output directory is not created; only
the log gets the plan. Files inside archives are not listed, because the
archives are not extracted.

### Preview the Output Structure

```sh
incoming --dummy -i "/Users/you/Incoming" -o "/Users/you/Outgoing"
```

`--dummy` creates a file containing `ic-dummy` instead of producing the real
conversion or copy result. Source files are not modified.

### Delete Sources after Processing

```sh
incoming --unlink -i "/Users/you/Incoming" -o "/Users/you/Outgoing"
```

A file that is only copied (not converted) is moved instead when the output
is on the same volume, which is instant and needs no extra space.

Source files are deleted only after successful image conversion, video
conversion, or ordinary file copying, and only once the output checks out:

- the output exists and is not empty,
- a copied file has the same size as its source,
- a converted video lasts as long as its source (within 3% or 2 seconds),
  measured with `ffprobe` from FFmpeg. Without `ffprobe` this check is skipped
  with a warning.

A source whose output fails the check is kept, and the run ends with a
non-zero exit status. Successfully extracted archives and dummy files are not
considered eligible for deletion. Back up important files before using this
option.

Subdirectories of the input that are empty afterwards are removed too. The
input directory itself is kept.

### Process a Single File

```sh
incoming -i "/Users/you/Incoming/photo.png" -o "/Users/you/Outgoing"
```

Only the specified file is processed.

## Processing Flow and Output Layout

1. Load the configuration and selected preset.
2. Validate the input path and create the output directory.
3. Extract archives found in the input.
4. Recursively scan the input directory, if the input is a directory. If the
   output directory is inside the input directory, it is skipped.
5. Process images first, followed by other files and then videos.
6. Write the report and print a [summary](#summary).

If the input and output directories are the same, the program uses a directory
with `[IC]` prepended to the original directory name. For example, an input
directory of `/Users/you/Incoming` produces `/Users/you/[IC]Incoming`.

Ordinary files and conversion results retain their relative paths under the
input directory. Output extensions are changed according to the selected
preset.

Each output is written to a hidden `.ic-partial-*` file first and renamed into
place only when it is complete, so a failed or interrupted conversion never
leaves a truncated file under the final name. If two inputs in one run would
produce the same output (for example `photo.png` and `photo.jpg` both become
`photo.jpg`), the later one is written as `photo (1).jpg` instead of
overwriting the first.

An image with several pages, such as a scanned TIFF, becomes one file for each
page when the output format holds a single one: `scan.tif` gives `scan-1.jpg`,
`scan-2.jpg` and so on (`scan-01.jpg` from ten pages up). If one page fails, none
is kept, and `--unlink` deletes the source only when every page was written.

Files already in the output directory are never replaced either. If
`photo.jpg` is already there (for example from an earlier run), the new
output is written as `photo (1).jpg`, then `photo (2).jpg`, and so on.

## Logs and Errors

The log file is appended at the configured path. By default, the example
settings use:

```text
~/.config/log/incoming.log
```

Progress and error messages are also written to standard error. The program
exits unsuccessfully when the input path is invalid or the output directory
cannot be created.

If an external command is missing or a file conversion fails, the program
records an error and continues with other files when possible.

Exit status:

- `0`: every file was processed.
- `1`: at least one file failed, or the input or output path was invalid.
- `2`: unknown command-line option, an invalid job count or video engine, or no
  input path.
- `128 + signal`: stopped by `SIGINT` or `SIGTERM`.

## Development

```sh
cd src
make
./incoming --help
make test
make clean
```

The program is a small command line, `src/main.c`, on top of a static library
built from `src/libincoming/`. Each module has a header that says what it
offers:

| Module | Does |
| --- | --- |
| `config`, `json` | Read the settings and presets |
| `items`, `archive` | Find the input files and extract archives |
| `image` | Convert images with ImageMagick |
| `video` | Choose the engine, run the video jobs, show progress |
| `handbrake`, `ffmpeg` | Build each engine's command line |
| `describe` | Describe the source, settings and result of videos and images in one line each |
| `encode`, `hbpreset` | Read the video settings, or a HandBrake preset, into `EncodeSettings` |
| `process`, `system` | Start programs, handle signals, detect hardware |
| `exif` | Repair the EXIF data that older ImageMagick versions write |
| `files`, `paths` | Copy, move and name files safely |
| `summary` | Count what a run came to and show it at the end |
| `log`, `report`, `banner` | Output |

A new `.c` file in `src/libincoming/` is compiled without changes to the
makefile. To add a video encoder to the ffmpeg engine, start with
`ffmpeg_video_encoder()` in `ffmpeg.c`.

`make test` runs `tests/run_tests.sh`, which replaces ImageMagick, HandBrake,
ffmpeg and 7z with small fake programs, so only `unzip` and `zip` are needed. GitHub
Actions builds with `-Werror` and runs the tests on Linux and macOS, and runs
them again on Linux under AddressSanitizer (with leak checks) and
UndefinedBehaviorSanitizer; any sanitizer report fails the build. Actions are
pinned to commit SHAs, and Dependabot proposes updates to `develop` monthly.

`packaging/build.sh` builds the Linux packages into `dist/` with `musl-gcc` and
[nFPM](https://nfpm.goreleaser.com/). The `Linux packages` workflow does this
for x86_64 and arm64, installs the result on each distribution under
[Supported Platforms](#supported-platforms), converts sample files there, and
attaches the packages to a GitHub release when it is published. The release
tag must equal `INCOMING_VERSION` in
`src/libincoming/version.h`.

To run the sanitizer builds locally (GCC on Linux):

```sh
make clean
make CC=gcc CFLAGS="-std=c11 -O1 -g -fsanitize=address -fno-sanitize-recover=all"
make test
```

The default compiler options are:

```text
cc -std=c11 -O2 -Wall -Wextra -Wpedantic
```

Override the compiler or flags through Make variables:

```sh
make CC=clang CFLAGS="-std=c11 -O0 -g -Wall -Wextra -Wpedantic"
```

## Known Limitations

- Settings and presets must be valid JSON (escapes such as `\uc0ac` are
  decoded). An invalid file stops the run with the line and column of the
  problem. A key is looked up anywhere in its file, so keep key names unique.
- Paths are limited to 4096 bytes.
- Some legacy settings, including `open_dst_dir_when_done`, are not applied by
  the C implementation. The lists in `filterd_all_ext_dict` of older presets
  never were; use `input_ext` and `input_video_ext`.
- Converted images are always turned upright from their EXIF orientation
  (`-auto-orient`), so removing EXIF never leaves a photo sideways.
- Hidden files in directories are included by default. Set
  `process_hidden_files_toggle` to `false` in the selected preset to skip
  hidden files and directories.

## Contributing

Report bugs and request features through
[Issues](https://github.com/week-end-manufacture/incoming/issues). Keep
changes focused, verify the build and relevant behavior, and submit a pull
request.

## Acknowledgments

- [ImageMagick](https://imagemagick.org/)
- [HandBrake](https://handbrake.fr/)
- [FFmpeg](https://ffmpeg.org/)
- [Homebrew](https://brew.sh/)

---

<p align="center">
  <a href="https://github.com/week-end-manufacture">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="images/wem-logo-dark.png">
      <img src="images/wem-logo-light.png" alt="Week End Manufacture" width="160">
    </picture>
  </a>
  <br>
  <sub>Made by <a href="https://github.com/week-end-manufacture">Week End Manufacture</a></sub>
</p>
