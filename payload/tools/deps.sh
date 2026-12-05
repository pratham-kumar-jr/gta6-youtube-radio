#!/bin/sh
# Fetches the third-party sources the payload is built from (pinned versions, checked by SHA-256) into third_party/.
# Run from anywhere: sh payload/tools/deps.sh
set -eu
cd "$(dirname "$0")/../third_party"
mkdir -p dl

fetch() {   # name url sha256 dir
    if [ -d "$4" ]; then return; fi
    if [ ! -f "dl/$1" ]; then
        echo "downloading $1"
        curl -fL --retry 3 -o "dl/$1.part" "$2"
        mv "dl/$1.part" "dl/$1"
    fi
    got=$(shasum -a 256 "dl/$1" | cut -d' ' -f1)
    if [ "$got" != "$3" ]; then
        echo "checksum mismatch for $1: $got" >&2
        exit 1
    fi
    tar xzf "dl/$1"
    echo "unpacked $4"
}

# TLS (MIT)
fetch bearssl-0.6.tar.gz https://bearssl.org/bearssl-0.6.tar.gz \
    6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14 bearssl-0.6
# Opus decoder (BSD-3-Clause)
fetch opus-1.5.2.tar.gz https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz \
    65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1 opus-1.5.2
# JSON (MIT)
fetch yyjson-0.10.0.tar.gz https://github.com/ibireme/yyjson/archive/refs/tags/0.10.0.tar.gz \
    0d901cb2c45c5586e3f3a4245e58c2252d6b24bf4b402723f6179523d389b165 yyjson-0.10.0
# MP3 encoder (LGPL-2.0)
fetch shine-3.1.1.tar.gz https://github.com/savonet/shine/releases/download/3.1.1/shine-3.1.1.tar.gz \
    58e61e70128cf73f88635db495bfc17f0dde3ce9c9ac070d505a0cd75b93d384 shine-3.1.1
# QR codes for the home-screen tile (MIT)
fetch qrcodegen-1.8.0.tar.gz https://github.com/nayuki/QR-Code-generator/archive/refs/tags/v1.8.0.tar.gz \
    2ec0a4d33d6f521c942eeaf473d42d5fe139abcfa57d2beffe10c5cf7d34ae60 QR-Code-generator-1.8.0
# JPEG decoding for the song covers (public domain); a single header
if [ ! -f stb/stb_image.h ]; then
    [ -f dl/stb_image-2.30.h ] || curl -fL --retry 3 -o dl/stb_image-2.30.h \
        https://raw.githubusercontent.com/nothings/stb/f58f558c120e9b32c217290b80bad1a0729fbb2c/stb_image.h
    got=$(shasum -a 256 dl/stb_image-2.30.h | cut -d' ' -f1)
    [ "$got" = 594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3 ] || { echo "checksum mismatch for stb_image.h" >&2; exit 1; }
    mkdir -p stb && cp dl/stb_image-2.30.h stb/stb_image.h
    echo "unpacked stb"
fi
echo "third_party is ready"
