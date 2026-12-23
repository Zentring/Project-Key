# Sourced by build.sh. Only the XPC service links Sparkle.
SPARKLE="$BUILD/sparkle"
mkdir -p "$SPARKLE"
archive="$SPARKLE/s.tar.xz"
if [ ! -f "$archive" ]; then
  curl -fLsS --retry 3 https://github.com/sparkle-project/Sparkle/releases/download/2.11.0/Sparkle-2.11.0.tar.xz -o "$archive.tmp"
  mv "$archive.tmp" "$archive"
fi
echo "34940e60a4f8a0b1c3bcbb8a6ecc15a0708b55d0b667e9a3bfc732df354bb89e  $archive" | shasum -a 256 -c -
tar -xf "$archive" -C "$SPARKLE" Sparkle.framework bin LICENSE
service="$BUILD/ProjectKeyUpdater.xpc"
rm -rf "$service"
mkdir -p "$service/Contents/MacOS" "$service/Contents/Frameworks" "$service/Contents/Resources"
cp "$SPARKLE/LICENSE" "$service/Contents/Resources/Sparkle-LICENSE"
info="$service/Contents/Info.plist"
cp Sources/Updater/Info.plist "$info"
version=$(plutil -extract CFBundleShortVersionString raw Resources/Info.plist)
for key in CFBundleVersion CFBundleShortVersionString; do
  plutil -insert "$key" -string "$version" "$info"
done
if [ -n "${SPARKLE_PUBLIC_KEY:-}" ]; then
  plutil -insert SUPublicEDKey -string "$SPARKLE_PUBLIC_KEY" "$info"
else
  echo "Sparkle checks disabled: no SPARKLE_PUBLIC_KEY" >&2
fi
clang -fobjc-arc -mmacosx-version-min=13.0 -F"$SPARKLE" -framework Sparkle -framework Cocoa \
  -Wl,-rpath,@loader_path/../Frameworks Sources/Updater/main.m -o "$service/Contents/MacOS/ProjectKeyUpdater"
framework="$service/Contents/Frameworks/Sparkle.framework"
cp -R "$SPARKLE/Sparkle.framework" "$framework"
# Information-only checks never invoke Sparkle's external installer or downloader.
rm -rf "$framework/Versions/B/XPCServices" "$framework/Versions/B/Updater.app" "$framework/Versions/B/Autoupdate"
rm -f "$framework/XPCServices" "$framework/Updater.app" "$framework/Autoupdate"
codesign --force $SIGN "$framework"
codesign --force $SIGN --entitlements Sources/Updater/Updater.entitlements "$service"
for host in "$SETTINGS" "$APP"; do
  mkdir -p "$host/Contents/XPCServices"
  cp -R "$service" "$host/Contents/XPCServices/"
done
