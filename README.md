# BLEInspector

A standalone, pocket-sized **Bluetooth Low Energy (BLE) diagnostic instrument** for ESP32-S3 (pure ESP-IDF + Apache NimBLE).

Pair any phone, tablet, laptop, or watch (iOS, Android, macOS, Windows, Linux) directly from its native Bluetooth settings using a 6-digit MITM passkey, and `BLEInspector` captures a complete, structured snapshot across the Bluetooth Core Specification layers — browsable right on the 128×128 TFT with one-tap **fullscreen QR export** for copying values off the screen, plus a structured **JSON report over USB-C serial**.

---

## Design Principles

- **Inbound-only & privacy-first:** Never passively snoops on bystanders. Only inspects devices that explicitly pair with it via a randomly generated 6-digit MITM passkey.
- **Stateless (RAM-only):** Holds one active peer snapshot in RAM; wiping via *New Capture* or rebooting clears all captured data and bonds.
- **BLE-only (no Wi-Fi):** Pure ESP-IDF + NimBLE with no Wi-Fi stack — lower power draw, faster pairing, and ~3 MB of spare flash for full offline lookup tables.
- **Board-agnostic (`boards/`):** Hardware pins, display controller, LED, and future battery monitoring are isolated behind a thin Board Support layer so new revisions or custom battery-powered PCBs drop in cleanly.

---

## What It Inspects

Once a peer completes 6-digit MITM passkey pairing, `BLEInspector` holds the encrypted link open briefly (~0.5–1.5 s) to collect data across three standard Bluetooth Core Spec layers, then cleanly disconnects:

1. **Security Manager Protocol (SMP)** — *Vol 3, Part H*
   - **IRK** (128-bit Identity Resolving Key) with live AES-128 cryptographic verification against the peer's over-the-air RPA
   - **Identity Address** (permanent MAC + Public/Random type + offline IEEE OUI vendor lookup)
   - **Over-the-Air RPA** (rotating address used to establish the link)
   - **LTK** (Long Term Key), **CSRK** (if distributed), and pairing flags (LE Secure Connections vs. Legacy, MITM authenticated, key size)
2. **Link Layer (LL) & HCI** — *Vol 6, Part B & Vol 4, Part E*
   - **LL Version Info (`LL_VERSION_IND`):** Bluetooth spec version + BT SIG Company ID (decoded offline) + subversion
   - **LL Feature Set (`LL_FEATURE_RSP`):** 64-bit capability flags (2M PHY, Coded PHY, DLE, Extended Adv, CSA#2, etc.)
   - **Radio & Transport:** RSSI (dBm), active PHY, Data Length Extension (DLE), ATT MTU, and connection parameters (interval, latency, supervision timeout)
3. **ATT / GATT Client Discovery** — *Vol 3, Parts F & G*
   - Full Primary Service & Characteristic tree discovery + reads of readable characteristics
   - Offline decoding of 100% of Bluetooth SIG 16-bit Service, Characteristic, and Appearance UUIDs (e.g., `0x1800` GAP Device Name/Appearance, `0x1805` Current Time, `0x180F` Battery, `0x180A` Device Info) plus common 128-bit vendor UUIDs (e.g., Apple ANCS / AMS)

### Offline Flash Lookup Tables
Generated at build time into read-only flash `const` tables (0 bytes of RAM):
- **Bluetooth SIG Assigned Numbers:** Complete Company IDs, 16-bit Service/Characteristic UUIDs, and Appearance codes
- **IEEE OUI Registry:** Deduplicated MAC prefix → vendor database (from IEEE `oui.csv`)

---

## Navigation & Display UX

The TFT is rotated **`-90°`** so the three tactile buttons sit vertically along the right edge of the display like a bench instrument:

| Physical Button | Position | In Menus / Tree | On a Leaf Datum Screen | On Fullscreen QR |
| :--- | :--- | :--- | :--- | :--- |
| **`GPIO48`** | Top | `▲` Up | `◀` Back to tree | Any key escapes |
| **`GPIO47`** | Middle | `●` Enter *(long-press = Back)* | `QR` Export *(direct QR or format submenu)* | Any key escapes |
| **`GPIO0`** | Bottom | `▼` Down | `▼` Scroll | Any key escapes |

### Root Tree (Post-Capture)
1. **`★ Quick Access`** — MVPs in one view (`Device Name`, `IRK` + RPA check, `Identity MAC` + OUI, `BT Version / Vendor`, `RSSI & Security`)
2. **`Security (SMP)`** — Full SMP keys, addresses, and pairing metadata
3. **`Link Layer (LL)`** — Radio, PHY/MTU/DLE, version, and features
4. **`GATT Services`** — Discovered services → characteristics → values
5. **`New Capture`** — Wipe RAM & bonds, resume BLE advertising

### Fullscreen QR Export
Leaf datums open in **text view first**. Pressing `QR` (`GPIO47`) displays a full 128×128 high-contrast QR code (or opens a format submenu for binary/key datums):
- **`Base64-LE`** — Wire/Apple Keychain byte order (matches Home Assistant's `private_ble_device` Base64 parser)
- **`Base64-BE`** — Standard big-endian byte order
- **`Hex`** — Uppercase hex string (big-endian)
- **`String`** — Plain UTF-8 text (for device names, MACs, UUIDs, printable GATT values)

---

## Supported Hardware

### Wemos LOLIN S3 Mini Pro (`ESP32-S3FH4R2` — 4 MB Flash, 2 MB PSRAM)

Two PCB silkscreen revisions (printed on the back of the board) use different TFT controllers:

| Board Revision | Display Controller | Resolution / Offsets |
| :--- | :--- | :--- |
| **`v1.0.0`** | ST7789 | `128×128`, offset `2, 1` |
| **`v1.1.0`** | GC9107 | `130×129`, offset `0, 0` (native GC9107 init) |

#### Pinout (LOLIN S3 Mini Pro)
| Peripheral | GPIOs |
| :--- | :--- |
| **TFT SPI** | `SCK=40`, `MOSI=38`, `MISO=39`, `CS=35`, `DC=36`, `RST=34`, `BL=33` |
| **Buttons** *(active-low, internal pull-up)* | `GPIO48` (Top), `GPIO47` (Middle), `GPIO0` (Bottom / Boot) |
| **RGB LED (WS2812, RGB order)** | `GPIO7` (Power Enable, active HIGH), `GPIO8` (Data) |

#### LED Status Colors
- **Green:** Advertising / ready to pair
- **Purple / White:** Pairing (displaying 6-digit passkey) or inspecting peer
- **Cyan / Blue:** Snapshot captured & ready to browse

---

## Build Setup (ESP-IDF)

`BLEInspector` targets **native ESP-IDF (`v5.5+`)** with its own isolated Python environment under `~/.espressif/` (no conda environment required; run `conda deactivate` before installing or building).

```bash
# 1. One-time ESP-IDF install (macOS)
mkdir -p ~/esp && cd ~/esp
git clone -b v5.5 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s3

# 2. Activate ESP-IDF in your shell
source ~/esp/esp-idf/export.sh

# 3. Build & flash (once project sources are in place)
cd /path/to/bleinspector
idf.py set-target esp32s3
idf.py build flash monitor
```

*(Note: A brand-new LOLIN S3 Mini Pro shipping with factory MicroPython needs to enter ROM download mode once for the first flash — hold `GPIO0` while tapping `RST` or plugging in USB-C. Subsequent flashes auto-reset over USB-Serial-JTAG.)*
