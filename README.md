# ABR for FFmpeg

This repository contains a modified version of **FFmpeg 7.1.3** developed as part of a Final Degree Project.

The main contribution of this work is the integration of **Adaptive Bitrate (ABR)** logic into FFmpeg, with support integrated into the HLS and DASH demuxing workflow.

## Base project

This work is based on the official FFmpeg source code, version:

```text
FFmpeg 7.1.3
```

The original FFmpeg README has been preserved in:

```text
README_FFMPEG.md
```

## Integration branch

The branch with the integration is:

```text
tfg-abr-ffmpeg-7.1.3
```

This branch contains the FFmpeg 7.1.3 source code plus the ABR modifications developed for the TFG.

## Reference branch

A clean reference branch based on the original FFmpeg 7.1.3 source code is available as:

```text
ffmpeg-7.1.3-base
```

This branch can be used to compare the original FFmpeg code with the ABR implementation.

## Main modified files

The main ABR-related changes are located in:

```text
libavformat/Makefile
libavformat/abr.c
libavformat/abr.h
libavformat/hls.c
libavformat/dashdec.c
```

## ABR test program

A standalone C test program used to validate the ABR logic is included in:

```text
tfg/abr_test/
```

This program is not part of the original FFmpeg project. It is provided as auxiliary material for testing and validating the implementation developed during the project.

## Build and test instructions

This section explains how to build the modified FFmpeg libraries and compile the standalone ABR test program included in this repository.

### 1. Install build dependencies

On Ubuntu/Debian-based systems:

```bash
sudo apt update
sudo apt install -y build-essential pkg-config git nasm yasm libssl-dev libxml2-dev zlib1g-dev
```

### 2. Configure FFmpeg

From the root directory of the repository:

```bash
./configure \
  --disable-everything \
  --enable-demuxer=hls \
  --enable-demuxer=dash \
  --enable-libxml2 \
  --enable-protocol=http \
  --enable-protocol=https \
  --enable-protocol=file \
  --enable-protocol=tcp \
  --enable-protocol=tls \
  --enable-openssl \
  --enable-decoder=h264 \
  --enable-decoder=aac \
  --enable-decoder=mp3 \
  --enable-parser=h264 \
  --enable-parser=aac \
  --enable-parser=mpegaudio \
  --enable-bsf=h264_mp4toannexb \
  --disable-doc \
  --disable-programs
```

This configuration builds a reduced FFmpeg version focused on the components required to test HLS/DASH demuxing and the ABR implementation.

The option `--disable-programs` disables the standard FFmpeg command-line tools, such as `ffmpeg`, `ffprobe` and `ffplay`. In this project, the ABR logic is tested through the standalone `abr_test` program.

### 3. Build FFmpeg libraries

```bash
make -j$(nproc)
```

### 4. Build the ABR test program

Once FFmpeg has been compiled, build the standalone ABR test program:

```bash
cd tfg/abr_test/
make
```

### 5. Run the ABR test

Example using a public DASH test stream:

```bash
./abr_test https://dash.akamaized.net/envivio/EnvivioDash3/manifest.mpd
```

The test program uses the modified FFmpeg libraries to open the provided DASH/HLS stream and exercise the ABR logic implemented in this project.



## Project status

This implementation is intended for academic evaluation as part of a Final Degree Project.

It has not yet been submitted to the official FFmpeg project for upstream review.

## License

This repository is a modified version of FFmpeg 7.1.3 and preserves the original FFmpeg licensing terms.

The ABR modifications developed for this TFG are distributed under the same applicable license as the modified FFmpeg components.
