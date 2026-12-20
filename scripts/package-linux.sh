#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 4 ]]; then
  echo "usage: package-linux.sh <build-directory> <output-directory> <x64|arm64> <version>" >&2
  exit 2
fi

build_dir=$1
output_dir=$2
release_arch=$3
version=${4#v}

: "${LINUXDEPLOY:?Set LINUXDEPLOY to the pinned linuxdeploy AppImage}"
: "${APPIMAGETOOL:?Set APPIMAGETOOL to the pinned appimagetool AppImage}"
: "${APPIMAGE_RUNTIME:?Set APPIMAGE_RUNTIME to the pinned type-2 runtime}"

case "$release_arch" in
  x64) appimage_arch=x86_64 ;;
  arm64) appimage_arch=aarch64 ;;
  *) echo "unsupported Linux release architecture: $release_arch" >&2; exit 2 ;;
esac

for executable in cmake file desktop-file-validate timeout; do
  command -v "$executable" >/dev/null 2>&1 || {
    echo "$executable is required" >&2
    exit 1
  }
done
for executable in "$LINUXDEPLOY" "$APPIMAGETOOL"; do
  [[ -x "$executable" ]] || { echo "packaging tool is not executable: $executable" >&2; exit 1; }
done
[[ -f "$APPIMAGE_RUNTIME" ]] || { echo "AppImage runtime is missing: $APPIMAGE_RUNTIME" >&2; exit 1; }

mkdir -p "$build_dir" "$output_dir"
build_dir=$(cd "$build_dir" && pwd)
output_dir=$(cd "$output_dir" && pwd)
app_dir="$build_dir/AppDir"

cmake -E remove_directory "$app_dir"
DESTDIR="$app_dir" cmake --install "$build_dir" --prefix /usr --config Release

desktop_file="$app_dir/usr/share/applications/net.cyberbrand.CyberSnapper.desktop"
icon_file="$app_dir/usr/share/pixmaps/net.cyberbrand.CyberSnapper.png"
desktop-file-validate "$desktop_file"
[[ -s "$icon_file" ]] || { echo "Linux application icon is missing" >&2; exit 1; }

export APPIMAGE_EXTRACT_AND_RUN=1
export NO_STRIP=1

"$LINUXDEPLOY" \
  --appdir "$app_dir" \
  --desktop-file "$desktop_file" \
  --icon-file "$icon_file" \
  --executable "$app_dir/usr/bin/CyberSnapper" \
  --deploy-deps-only "$app_dir/usr/bin/cybersnapper-agent" \
  --deploy-deps-only "$app_dir/usr/bin/cybersnapper-cli"

required_files=(
  "$app_dir/usr/bin/CyberSnapper"
  "$app_dir/usr/bin/cybersnapper-agent"
  "$app_dir/usr/bin/cybersnapper-cli"
  "$app_dir/usr/lib/cybersnapper/runtime/node"
  "$app_dir/usr/share/cybersnapper/worker/main.cjs"
)
for required in "${required_files[@]}"; do
  [[ -s "$required" ]] || { echo "packaged file is missing: $required" >&2; exit 1; }
done

browser=$(find "$app_dir/usr/share/cybersnapper/browsers" -type f \
  \( -name chrome -o -name headless_shell \) -print -quit)
[[ -n "$browser" ]] || { echo "bundled Playwright Chromium is missing" >&2; exit 1; }

case "$release_arch" in
  x64) architecture_pattern='x86-64|x86_64' ;;
  arm64) architecture_pattern='aarch64|ARM aarch64' ;;
esac
for binary in "${required_files[@]:0:4}" "$browser"; do
  file "$binary" | grep -Eq "$architecture_pattern" || {
    echo "wrong architecture in packaged binary: $(file "$binary")" >&2
    exit 1
  }
done

for binary in "$app_dir/usr/bin/CyberSnapper" "$app_dir/usr/bin/cybersnapper-agent" "$app_dir/usr/bin/cybersnapper-cli"; do
  if ldd "$binary" | grep -q 'not found'; then
    ldd "$binary" >&2
    echo "packaged executable has unresolved libraries: $binary" >&2
    exit 1
  fi
done

appimage="$output_dir/CyberSnapper-linux-$release_arch.AppImage"
ARCH="$appimage_arch" VERSION="$version" "$APPIMAGETOOL" \
  --runtime-file "$APPIMAGE_RUNTIME" "$app_dir" "$appimage"
chmod +x "$appimage"

env -u APPIMAGE_EXTRACT_AND_RUN "$appimage" --appimage-offset | grep -Eq '^[0-9]+$'
file "$appimage" | grep -Eq "$architecture_pattern"

# Exercise AppRun and the headless Nuski renderer end-to-end inside the AppImage.
appimage_smoke="$build_dir/appimage-smoke"
cmake -E remove_directory "$appimage_smoke"
mkdir -p "$appimage_smoke/runtime" "$appimage_smoke/config" \
         "$appimage_smoke/data" "$appimage_smoke/cache"
chmod 700 "$appimage_smoke/runtime"
APPIMAGE_EXTRACT_AND_RUN=1 \
  XDG_RUNTIME_DIR="$appimage_smoke/runtime" \
  XDG_CONFIG_HOME="$appimage_smoke/config" \
  XDG_DATA_HOME="$appimage_smoke/data" \
  XDG_CACHE_HOME="$appimage_smoke/cache" \
  CYBERSNAPPER_AGENT_SERVER="$appimage_smoke/agent.sock" \
  CYBERSNAPPER_DEFAULT_PROJECT="$appimage_smoke/project" \
  CYBERSNAPPER_UI_SCREENSHOT="$appimage_smoke/gui.png" \
  timeout 60 "$appimage"
[[ -s "$appimage_smoke/gui.png" ]] || {
  echo "AppImage GUI smoke test did not create a screenshot" >&2
  exit 1
}

archive="$output_dir/CyberSnapper-linux-$release_arch.tar.gz"
tar -C "$app_dir/usr" -czf "$archive" .

echo "Created $appimage"
echo "Created $archive"
