#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
sdk_name="${OPENWRT_SDK_NAME:-openwrt-sdk-23.05.6-ramips-mt7621_gcc-12.3.0_musl.Linux-x86_64}"
sdk_url="${OPENWRT_SDK_URL:-https://archive.openwrt.org/releases/23.05.6/targets/ramips/mt7621}"
sdk_sha256="${OPENWRT_SDK_SHA256:-5600a58516ac0d0281800fabf558c6cf93d580e7e2d6044aa45ae102e713b7b7}"

work_root="$repo_root/build/openwrt-sdk"
cache_root="$work_root/cache"
sdk_archive="$cache_root/$sdk_name.tar.xz"
mkdir -p "$cache_root"
work_dir="$(mktemp -d "$work_root/build.XXXXXX")"
sdk_dir="$work_dir/sdk"

trap 'rm -rf "$work_dir"' EXIT

if [[ ! -f "$sdk_archive" ]] ||
	! printf '%s  %s\n' "$sdk_sha256" "$sdk_archive" |
		sha256sum --check --status; then
	echo "Downloading OpenWrt SDK: $sdk_name"
	curl --retry 5 --retry-all-errors --retry-delay 2 --retry-max-time 120 \
		-fL "$sdk_url/$sdk_name.tar.xz" -o "$work_dir/sdk.tar.xz"
	printf '%s  %s\n' "$sdk_sha256" "$work_dir/sdk.tar.xz" |
		sha256sum --check
	mv "$work_dir/sdk.tar.xz" "$sdk_archive"
fi

mkdir "$sdk_dir"
tar -xJf "$sdk_archive" --strip-components=1 -C "$sdk_dir"

cd "$sdk_dir"
./scripts/feeds update packages
./scripts/feeds install -p packages mosquitto
ln -s "$repo_root/package/arp-tracker" package/arp-tracker
printf '%s\n' \
	'CONFIG_PACKAGE_libmosquitto-nossl=y' \
	'# CONFIG_PACKAGE_libmosquitto-ssl is not set' \
	'# CONFIG_PACKAGE_mosquitto-ssl is not set' \
	'# CONFIG_PACKAGE_mosquitto-client-ssl is not set' >> .config
make defconfig
make package/feeds/packages/mosquitto/compile BUILD_VARIANT=nossl V=s
make package/arp-tracker/compile V=s

package_ipk="$(find "$sdk_dir/bin/packages" -type f \
	-name 'arp-tracker_*.ipk' -print -quit)"
if [[ -z "$package_ipk" ]]; then
	echo "Build completed but no arp-tracker IPK was found" >&2
	exit 1
fi

output_dir="$repo_root/dist"
mkdir -p "$output_dir"
install -m 0644 "$package_ipk" "$output_dir/"
printf 'Built IPK: %s/%s\n' "$output_dir" "$(basename "$package_ipk")"
