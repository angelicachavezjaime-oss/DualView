#!/bin/bash
# Builds DualView.ipa on a Mac with Xcode 15 or newer. Needs: brew install xcodegen
set -euo pipefail
cd "$(dirname "$0")"
xcodegen generate
xcodebuild -project DualView.xcodeproj -scheme DualView -configuration Release -sdk iphoneos \
  -destination 'generic/platform=iOS' -derivedDataPath build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO build
app=build/Build/Products/Release-iphoneos/DualView.app
# Sideloading tools re-sign the app, but read which entitlements it wants from
# this ad-hoc signature. Without it the App Group would be lost.
codesign --force --sign - --entitlements Broadcast/DualViewBroadcast.entitlements "$app/PlugIns/DualViewBroadcast.appex"
codesign --force --sign - --entitlements App/DualViewApp.entitlements "$app"
codesign -d --entitlements - "$app/PlugIns/DualViewBroadcast.appex" 2>/dev/null | grep -aq group.com.dualview.shared
rm -rf Payload ../DualView.ipa
mkdir Payload
cp -R "$app" Payload/
zip -qry ../DualView.ipa Payload
rm -rf Payload
echo "Built $(cd .. && pwd)/DualView.ipa"
