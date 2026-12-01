# arp-tracker

ARP-based Home Assistant device tracker for OpenWrt, implemented in C.

## Build with the OpenWrt SDK

Use the SDK matching the router's OpenWrt release and target. Copy
`package/arp-tracker` into the SDK's `package/arp-tracker` directory, then run:

```sh
make package/arp-tracker/compile
```

## Build an IPK manually

On Ubuntu, install the OpenWrt SDK host dependencies:

```sh
sudo apt-get update
sudo apt-get install -y build-essential curl file g++ gawk gettext git \
  libncurses-dev libssl-dev python3 rsync unzip xz-utils zlib1g-dev xsltproc
```

Then run:

```sh
./scripts/build-openwrt-ipk.sh
```

The script downloads and verifies the OpenWrt 23.05.6 `ramips/mt7621` SDK
(`mipsel_24kc`), builds the Mosquitto dependency and `arp-tracker`, and writes
the IPK to `dist/`. The SDK archive's `Linux-x86_64` suffix identifies its host
platform; `ramips/mt7621` is the target. To use another 23.05.6 target SDK, set
`OPENWRT_SDK_NAME`, `OPENWRT_SDK_URL`, and `OPENWRT_SDK_SHA256` before running
the script.

The package depends on `libmosquitto-nossl` and installs the binary, init
service, and default UCI configuration. Enable and configure it with:

```sh
uci set arp_tracker.main.target='aa:bb:cc:dd:ee:ff'
uci set arp_tracker.main.mqtt='192.168.1.5:1883'
uci commit arp_tracker
/etc/init.d/arp_tracker enable
/etc/init.d/arp_tracker start
```

`target` and `host` accept comma-separated values. `interval` is the number of
seconds without a usable neighbour update before a device is marked away.
Set `debug` to `1` to log probe-send failures; it defaults to `0`. Other error
logs remain visible regardless of debug mode.
When `homeassistant/door` is received while any tracked device is offline, the
tracker sends ICMP echo probes to each configured `host` for ten rounds, using
a raw socket like BusyBox ping. The service needs permission to create raw
sockets (normally available when run as root). The kernel performs normal IPv4
neighbour resolution as needed; this does not force an immediate ARP request
when a valid neighbour entry is already cached.
MQTT uses an unencrypted connection, matching the original implementation.
