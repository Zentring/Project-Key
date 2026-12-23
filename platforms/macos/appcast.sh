#!/bin/sh
# Run from the directory containing the final stapled package.
set -eu
root=$(dirname "$0")
version=$(plutil -extract CFBundleShortVersionString raw "$root/Resources/Info.plist")
pkg="ProjectKey-$version-macos.pkg"
sign="$root/build/sparkle/bin/sign_update"
: "${SPARKLE_PRIVATE_KEY:?missing Sparkle signing key}"
sign_file() {
  printf '%s\n' "$SPARKLE_PRIVATE_KEY" | "$sign" --ed-key-file - "$@"
}
attributes=$(sign_file "$pkg")
digest=$(shasum -a 256 "$pkg" | awk '{print $1}')
cat > appcast.xml <<XML
<?xml version="1.0" encoding="utf-8"?>
<rss version="2.0" xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle">
  <channel>
    <title>Project Key</title>
    <sparkle:bundleIdentifier>org.projectkey.Updater</sparkle:bundleIdentifier>
    <item>
      <title>Project Key $version</title>
      <sparkle:version>$version</sparkle:version>
      <sparkle:shortVersionString>$version</sparkle:shortVersionString>
      <sparkle:minimumSystemVersion>13.0</sparkle:minimumSystemVersion>
      <enclosure url="https://github.com/KoukeNeko/Project-Key/releases/download/v$version/$pkg"
        type="application/octet-stream" sparkle:installationType="package" sha256="$digest" $attributes/>
    </item>
  </channel>
</rss>
XML
sign_file appcast.xml
sign_file --verify appcast.xml
