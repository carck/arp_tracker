#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
PACKAGE_NAME="arp-tracker"
VERSION="1.0.0-2"
ARCH="mipsel_24kc"
OUTPUT="$ROOT_DIR/dist/${PACKAGE_NAME}_${VERSION}_${ARCH}.ipk"
WORK_DIR="$ROOT_DIR/build/arp-tracker-ipk"

rm -rf "$WORK_DIR/control" "$WORK_DIR/data"
mkdir -p "$WORK_DIR/control" "$WORK_DIR/data/usr/bin" "$WORK_DIR/data/etc/init.d" "$ROOT_DIR/dist"
chmod 0755 "$WORK_DIR/control" "$WORK_DIR/data" "$WORK_DIR/data/usr" \
	"$WORK_DIR/data/usr/bin" \
	"$WORK_DIR/data/etc" "$WORK_DIR/data/etc/init.d"

(
	cd "$ROOT_DIR"
	GOOS=linux GOARCH=mipsle GOMIPS=softfloat \
		go build -ldflags "-s -w" -trimpath -o "$WORK_DIR/data/usr/bin/arp_tracker" .
)
upx --best --lzma "$WORK_DIR/data/usr/bin/arp_tracker"
cp "$ROOT_DIR/scripts/arp_tracker" "$WORK_DIR/data/etc/init.d/arp_tracker"
chmod 0755 "$WORK_DIR/data/usr/bin/arp_tracker" "$WORK_DIR/data/etc/init.d/arp_tracker"

printf '2.0\n' > "$WORK_DIR/debian-binary"
printf 'Package: %s\nVersion: %s\nArchitecture: %s\nDescription: ARP-based Home Assistant device tracker\n' \
	"$PACKAGE_NAME" "$VERSION" "$ARCH" > "$WORK_DIR/control/control"
chmod 0644 "$WORK_DIR/debian-binary" "$WORK_DIR/control/control"

tar -czf "$WORK_DIR/control.tar.gz" -C "$WORK_DIR/control" control
tar -czf "$WORK_DIR/data.tar.gz" -C "$WORK_DIR/data" etc usr
# OpenWrt opkg expects the IPK itself to be a gzip-compressed tar archive.
tar -czf "$OUTPUT" -C "$WORK_DIR" debian-binary control.tar.gz data.tar.gz
chmod 0644 "$OUTPUT"
printf 'Built %s\n' "$OUTPUT"
