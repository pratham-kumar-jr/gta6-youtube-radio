#!/bin/sh
# Builds "YT Radio.app" (window + Dock icon + menu bar icon) next to this script: app/YT Radio.app
# Needs Xcode Command Line Tools (swiftc). Run from anywhere: sh app/build_app.sh
set -e
cd "$(dirname "$0")"
ROOT=..
APP="YT Radio.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"

swiftc -O -swift-version 5 YTRadio.swift -o "$APP/Contents/MacOS/YT Radio"
swiftc -O -swift-version 5 "$ROOT/ytm-capture.swift" -o "$APP/Contents/Resources/ytm-capture"
cp "$ROOT/ytm_radio.py" "$APP/Contents/Resources/"

cat > "$APP/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>YT Radio</string>
  <key>CFBundleDisplayName</key><string>YT Radio</string>
  <key>CFBundleIdentifier</key><string>io.github.gta6-youtube-radio</string>
  <key>CFBundleExecutable</key><string>YT Radio</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>0.2.0</string>
  <key>CFBundleVersion</key><string>2</string>
  <key>LSMinimumSystemVersion</key><string>13.0</string>
  <key>NSAppTransportSecurity</key><dict><key>NSAllowsLocalNetworking</key><true/></dict>
  <key>NSAudioCaptureUsageDescription</key>
  <string>YT Radio records only the YouTube Music app's sound to send it to your PS5, and keeps it silent on this Mac.</string>
  <key>NSLocalNetworkUsageDescription</key>
  <string>YT Radio streams YouTube Music to GTA6-FM on your PS5 and serves the phone remote on your home network.</string>
</dict>
</plist>
EOF

codesign --force --sign - "$APP/Contents/Resources/ytm-capture"
codesign --force --sign - "$APP"
codesign --verify --deep "$APP"
echo "built: $(pwd)/$APP"
