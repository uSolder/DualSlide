# DualSlide web integration

This guide is for the team building the DualSlide website. It covers what the
page can do with a DualSlide plugged into a computer by USB-C:

1. **Real controls in the web emulator**: the DualSlide streams its sliders and
   buttons to the page.
2. **Asset upload**: copying fonts and sounds (`.dsa` files) onto the DualSlide.
3. **Firmware update**: putting new firmware on the DualSlide from the page.
4. **The drive** (section 7): the DualSlide describes itself in a file on its
   drive and installs firmware saved there, so the device page and firmware
   updates also work in browsers without WebUSB.

Features 1 to 3 need firmware 1.1.0 or later and use WebUSB (1 and 3) and the
File System Access API (2), so they work in Chrome and Edge. Feature 4 needs
firmware 1.2.0 or later and works in every
browser, because the person copies the file themselves. In Firefox and Safari,
offer the drive route (section 7) instead of a "use Chrome or Edge" message.

---

## 1. What the DualSlide looks like over USB

When it's plugged in, the DualSlide is one USB device with two interfaces:

| | Interface 0 | Interface 1 |
|---|---|---|
| What | USB drive named `DUALSLIDE` (mass storage) | **DualSlide Stream** (vendor-specific) |
| Class / subclass / protocol | 0x08 / 0x06 / 0x50 | **0xFF / 0x44 / 0x01** |
| Endpoints | 0x01 out, 0x81 in | **0x02 out, 0x82 in** (bulk, 64-byte packets) |
| Used by | The operating system (Explorer, Finder) | Your page, through WebUSB |

| Device field | Value |
|---|---|
| Vendor ID | `0x1209` |
| Product ID | `0x0002` |
| Configuration | 1 |
| Product string | `DualSlide` |
| Serial | 24 hex digits (the chip's 96-bit unique ID) |
| Device version (`bcdDevice`) | **The firmware version**: 1.1.0 is `0x0110` (see below) |

> **Note:** `1209:0002` is a pid.codes *test* ID. We'll replace it with our
> own allocated product ID before release. Keep the IDs in one constant.

The device has the descriptors each platform needs:
- **Windows**: Microsoft OS 2.0 descriptors bind interface 1 to the WinUSB
  driver automatically, so no driver install is needed for the stream.
- **macOS**: works without setup.
- **Linux**: users need a udev rule for `1209:0002` (section 6, Platform notes).

The drive keeps working alongside the stream. The page never touches
interface 0. Chrome won't let it, and you don't need to.

### Connecting

```js
const DUALSLIDE = { vendorId: 0x1209, productId: 0x0002 };
const STREAM_INTERFACE = 1;
const EP_IN = 2, EP_OUT = 2;          // WebUSB uses endpoint numbers without the direction bit

async function connect() {
  // Must be called from a click: the browser shows its device picker.
  const device = await navigator.usb.requestDevice({
    filters: [{ ...DUALSLIDE, classCode: 0xFF, subclassCode: 0x44, protocolCode: 0x01 }]
  });
  await device.open();
  if (device.configuration === null) await device.selectConfiguration(1);
  await device.claimInterface(STREAM_INTERFACE);
  return device;
}

// Later visits: reconnect without the picker.
const known = (await navigator.usb.getDevices())
  .filter(d => d.vendorId === DUALSLIDE.vendorId && d.productId === DUALSLIDE.productId);

navigator.usb.addEventListener('disconnect', e => { /* device unplugged or restarted */ });
navigator.usb.addEventListener('connect', e => { /* a known device came back */ });
```

`claimInterface` fails if another tab or program already has the stream. Tell
the user to close the other tab.

### Detecting a DualSlide when it's plugged in

The DualSlide appears on USB as soon as it's plugged in, **whether it's on or
off**. When off, the screen stays dark but the drive, the stream, GET_INFO and
firmware updates all work. GET_INFO flag bit 3 says it's off (section 2).

Browsers only let a page see devices the user has approved, so the first
connection always goes through `requestDevice()` from a click. After that the
page is told about that DualSlide every time it's plugged in, with no prompt:

- On page load, `navigator.usb.getDevices()` lists approved DualSlides that are
  already plugged in.
- The `connect` event fires when one is plugged in, or comes back after an
  update or an install.
- The `disconnect` event fires when it's unplugged or restarts, and for a
  moment while it installs a game copied with its bundle (file-formats.md,
  section 9): USB goes and comes back about a second later. Reconnect on
  `connect` as after an update.

**The firmware version is readable without opening the device.** It's the USB
device version, which WebUSB gives on the `USBDevice` object straight away, even
while another tab has the stream open:

```js
const firmwareOf = d => [d.deviceVersionMajor, d.deviceVersionMinor, d.deviceVersionSubminor];

async function checkForUpdate(device) {
  const [major, minor, patch] = firmwareOf(device);          // e.g. [1, 1, 0]
  const latest = await (await fetch(LATEST_FIRMWARE_JSON, { cache: 'no-cache' })).json();   // section 6, Firmware releases
  if (newer(latest.version, `${major}.${minor}.${patch}`)) showUpdateBanner(device, latest);
}

navigator.usb.addEventListener('connect', e => { if (isDualSlide(e.device)) checkForUpdate(e.device); });
for (const d of await navigator.usb.getDevices()) if (isDualSlide(d)) checkForUpdate(d);
```

The device version holds minor and patch numbers up to 15 each. GET_INFO
(section 2) gives the same version as full 16-bit numbers, plus everything else
(serial, running game, memory), once the page has opened the device.

**No landing page.** The device names no WebUSB landing page, so Chrome
doesn't offer to open the website when a DualSlide is plugged in. Detection is
up to the page (above).

---

## 2. Control requests (work any time, game or no game)

Every request is a vendor request to interface 1, so `requestType: 'vendor'`,
`recipient: 'interface'`, `index: 1`.

| Request | Code | Direction | `value` | Data |
|---|---|---|---|---|
| GET_INFO | `0x10` | in | 0 | 112 bytes back (below) |
| SET_HOST_STATE | `0x11` | out | `1` = page is listening, `0` = page is going away | none |
| UPDATE_BEGIN | `0x12` | out | 0 | 16 bytes: size, CRC, version (section 6) |
| UPDATE_WRITE | `0x13` | out | block number | up to 1024 bytes of firmware (section 6) |
| UPDATE_FINISH | `0x14` | out | 0 | none (section 6) |

Any other value makes the request stall (the promise rejects or returns
`status: 'stall'`).

### GET_INFO reply (112 bytes, little-endian)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | Info version (1) |
| 1 | u8 | Size of this reply (112). Later firmware may add fields at the end, so read what you know and ignore the rest |
| 2 | u16 | Stream protocol version (1) |
| 4 | u16 | Flags: bit 0 a game is running · bit 1 the game has the stream open · bit 2 a page is listening · bit 3 the DualSlide is off (plugged in, screen dark) |
| 6 | u16 ×3 | Firmware version major, minor, patch |
| 12 | u16 ×2 | Game API version major, minor |
| 16 | u32 | Short serial number: a 32-bit hash of the chip's unique ID, the same one the drive uses as its volume serial |
| 20 | u16 | Largest message payload (1024) |
| 22 | u16 | Board revision |
| 24 | char[48] | Running game's identifier, NUL-padded (empty if none) |
| 72 | char[32] | Running game's name, NUL-padded |
| 104 | u32 | Memory for games, bytes |
| 108 | u32 | Memory for assets, bytes |

```js
async function getInfo(device) {
  const r = await device.controlTransferIn(
    { requestType: 'vendor', recipient: 'interface', request: 0x10, value: 0, index: 1 }, 112);
  const v = r.data, text = (o, n) =>
    new TextDecoder().decode(new Uint8Array(v.buffer, v.byteOffset + o, n)).replace(/\0.*$/s, '');
  const flags = v.getUint16(4, true);
  return {
    protocol: v.getUint16(2, true),
    gameRunning: !!(flags & 1), streamOpen: !!(flags & 2), hostListening: !!(flags & 4),
    firmware: [v.getUint16(6, true), v.getUint16(8, true), v.getUint16(10, true)],
    api: [v.getUint16(12, true), v.getUint16(14, true)],
    serial: v.getUint32(16, true).toString(16).toUpperCase().padStart(8, '0'),
    maxMessage: v.getUint16(20, true),
    board: v.getUint16(22, true),
    gameId: text(24, 48), gameName: text(72, 32),
    gameMemory: v.getUint32(104, true), assetMemory: v.getUint32(108, true),
  };
}

const setHostState = (device, listening) => device.controlTransferOut(
  { requestType: 'vendor', recipient: 'interface', request: 0x11, value: listening ? 1 : 0, index: 1 });
```

---

## 3. The stream

The stream carries **messages** between the page and whichever DualSlide app
is running. The firmware passes them through without reading them, so each
app defines its own meanings. The USB controller app (section 4) is the first,
and later apps will stream other data the same way.

### Message framing

Each message is a 4-byte header followed by the payload:

| Offset | Type | Field |
|---|---|---|
| 0 | u16 LE | Payload length, 0–1024 |
| 2 | u8 | Type |
| 3 | u8 | Reserved, 0 |
| 4 | … | Payload |

Messages run back to back in both directions. **USB packets don't line up
with message boundaries.** One read can hold several messages, or only part of
one, so always parse from a byte buffer.

| Types | Owner |
|---|---|
| `0x00`–`0x0F` | The firmware. Pages never send these |
| `0x10`–`0xFF` | The running app; the meaning depends on which app (check HELLO) |

The firmware's messages to the page:

| Type | Name | Payload |
|---|---|---|
| `0x01` | HELLO | An app opened the stream (92 bytes, below). Everything after it comes from that app |
| `0x02` | GOODBYE | The app closed the stream or quit (empty). Wait for the next HELLO |

HELLO payload (92 bytes):

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | Stream protocol version (1) |
| 1 | u8 ×3 | Reserved |
| 4 | u16 ×3 | App version major, minor, patch |
| 10 | u16 | Reserved |
| 12 | char[48] | App identifier, such as `dualslide.usb-controller` |
| 60 | char[32] | App name |

### Session rules

1. The DualSlide only sends while a page is listening. Send
   **SET_HOST_STATE 1** after claiming the interface, and again after any
   reconnect. It also empties any stale data on both sides, so whatever you
   read next starts on a message boundary.
2. If an app already has the stream open, HELLO arrives right away. Otherwise
   it arrives when the user starts an app that opens the stream.
3. The user can quit to the launcher at any time. GOODBYE follows, and later
   maybe a HELLO from a different app. Always check the identifier in HELLO
   before interpreting types `0x10`+.
4. Send **SET_HOST_STATE 0** before you close (also on `pagehide`), so the app
   on the DualSlide can show "not connected".
5. Messages you send while no app has the stream open are thrown away.
6. Keep reading all the time. When the page stops reading, the DualSlide's
   4 KB buffer fills and the app's sends start failing (it drops data rather
   than stalling). In the other direction, when you send faster than the app
   reads, USB flow control slows your `transferOut` down. Nothing is lost.

```js
class DualSlideStream {
  constructor(device, onMessage) { this.device = device; this.onMessage = onMessage; this.buf = new Uint8Array(0); }

  async start() {
    await setHostState(this.device, true);
    this.running = true;
    while (this.running) {
      let r;
      try { r = await this.device.transferIn(EP_IN, 4096); }
      catch (e) { this.running = false; break; }        // unplugged, or closed
      if (r.status !== 'ok' || !r.data.byteLength) continue;
      this.append(new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength));
      this.parse();
    }
  }

  append(bytes) { const b = new Uint8Array(this.buf.length + bytes.length); b.set(this.buf); b.set(bytes, this.buf.length); this.buf = b; }

  parse() {
    while (this.buf.length >= 4) {
      const len = this.buf[0] | (this.buf[1] << 8);
      if (len > 1024 || this.buf[3] !== 0) {              // never expected; recover by starting a new session
        this.buf = new Uint8Array(0); setHostState(this.device, true); return;
      }
      if (this.buf.length < 4 + len) return;              // wait for the rest
      const type = this.buf[2], payload = this.buf.slice(4, 4 + len);
      this.buf = this.buf.slice(4 + len);
      this.onMessage(type, new DataView(payload.buffer));
    }
  }

  send(type, payload = new Uint8Array(0)) {               // type 0x10..0xFF, payload ≤ 1024 bytes
    const m = new Uint8Array(4 + payload.length);
    m[0] = payload.length & 0xFF; m[1] = payload.length >> 8; m[2] = type; m[3] = 0; m.set(payload, 4);
    return this.device.transferOut(EP_OUT, m);
  }

  async stop() {
    this.running = false;
    try { await setHostState(this.device, false); await this.device.releaseInterface(STREAM_INTERFACE); await this.device.close(); } catch {}
  }
}
```

---

## 4. Real controls: the USB Controller app

The user starts the **USB Controller** app (`dualslide.usb-controller`) from
the DualSlide's launcher. Ship its `.dsg` file with the website so users can
copy it onto the drive, like any game. While it runs, it streams the controls
to the page every frame (about 60 times a second). The DualSlide's screen shows
the slider and button positions and whether a page is listening.

### Messages

| Type | Direction | Name | Payload |
|---|---|---|---|
| `0x10` | DualSlide → page | CONTROLS | 12 bytes, below |
| `0x11` | page → DualSlide | PING | 0–64 bytes of anything |
| `0x12` | DualSlide → page | PONG | The PING's bytes, echoed |

CONTROLS payload (12 bytes, little-endian):

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | Version (1). Ignore messages with a version you don't know |
| 1 | u8 | Buttons: bit 0 primary held · bit 1 secondary held · bit 2 primary pressed since the last CONTROLS · bit 3 secondary pressed since · bit 4 primary released since · bit 5 secondary released since |
| 2 | u16 | Left slider, 0 (bottom) to 65535 (top) |
| 4 | u16 | Right slider, same scale |
| 6 | u16 | Sequence number, +1 per message, wraps. A jump means messages were dropped |
| 8 | u32 | DualSlide's clock, milliseconds |

Use the "pressed since" and "released since" bits for input events. A press
and release shorter than one frame shows up only there, never in "held".

```js
const CONTROLLER_ID = 'dualslide.usb-controller';
let activeApp = null;

const stream = new DualSlideStream(device, (type, v) => {
  if (type === 0x01) { activeApp = new TextDecoder().decode(new Uint8Array(v.buffer, 12, 48)).replace(/\0.*$/s, ''); return; }
  if (type === 0x02) { activeApp = null; emulator.releaseAllInputs(); return; }
  if (activeApp !== CONTROLLER_ID) return;
  if (type === 0x10 && v.getUint8(0) === 1) {
    const b = v.getUint8(1);
    emulator.setSliders(v.getUint16(2, true) / 65535, v.getUint16(4, true) / 65535); // 0..1, 1 = top
    if (b & 0x04) emulator.pressPrimary();
    if (b & 0x08) emulator.pressSecondary();
    if (b & 0x10) emulator.releasePrimary();
    if (b & 0x20) emulator.releaseSecondary();
  }
  if (type === 0x12) { /* PONG: round trip = now - the time you put in the PING */ }
});
stream.start();
```

### Wiring it into the web emulator

The web emulator runs the real firmware in WebAssembly. Its slider and button
inputs come from the host layer (`DualSlide-WebEmulator`, `core/host.c` and the
JS around it). Feed the values above into the same place the on-screen or
keyboard controls write:

- **Sliders:** the firmware expects raw slider readings. Map the 0..65535
  value straight to the emulator's slider position, with no smoothing; the
  firmware does its own.
- **Buttons:** apply presses and releases in the order the bits give them. If
  both "pressed since" and "released since" are set in one message, apply the
  press, then the release on the next emulator frame, so the game sees it.
- **Disconnect or GOODBYE:** release both buttons and leave the sliders where
  they are, so the emulated game doesn't keep a button held.
- Show a "Real controls connected" indicator while CONTROLS arrive. Fall back
  to the on-screen controls when they stop for more than about 250 ms.

> The emulator also needs traps in `core/host.c` for the new Game API 1.1
> functions (assets and stream). For the stream functions, have them report
> "no host listening" so emulated games behave as if unplugged.

---

## 5. Asset upload

Assets are fonts and sounds that games share. Each one is a `.dsa` file, and
games name the assets they need in their `.dsg` file. The DualSlide checks a
game's assets before loading it, and the launcher says which asset is missing
or too old.

### Where they go

Copy assets into the **`ASSETS`** folder at the root of the `DUALSLIDE` drive
(create the folder if it's missing). Games stay in the root.

```
DUALSLIDE (drive)
├── CANALTUG.DSG
├── USBCTRL.DSG
└── ASSETS
    ├── PIXEL16.DSA
    └── CHIME.DSA
```

- **Use 8.3 names** (up to 8 characters, `.DSA`, letters and digits). Long
  names work, but the extension must be `.dsa`.
- Up to 64 assets. Files starting with `.` (such as macOS `._` files) are ignored.
- The DualSlide re-reads the drive about one second after the last write, or
  straight away when the user ejects it.

### From the page (File System Access API)

The browser can't find the drive by itself. The user picks it once, and you
can store the handle in IndexedDB to reuse it later.

```js
async function uploadAssets(files /* File[] from an <input type=file> or a download */) {
  const root = await window.showDirectoryPicker({ id: 'dualslide', mode: 'readwrite' });
  // Check it's the DualSlide: look for any .DSG file or an existing ASSETS folder,
  // and warn otherwise (users do pick the wrong drive).
  const assets = await root.getDirectoryHandle('ASSETS', { create: true });
  for (const file of files) {
    const bytes = new Uint8Array(await file.arrayBuffer());
    const check = checkAsset(bytes);                     // below
    if (!check.ok) { report(file.name, check.reason); continue; }
    const out = await assets.getFileHandle(file.name.toUpperCase(), { create: true });
    const w = await out.createWritable(); await w.write(bytes); await w.close();
  }
  // The DualSlide sees the new files about a second after the last write; no eject needed.
}
```

### The `.dsa` header: check files before copying

All numbers are little-endian. The CRC is standard CRC-32 (zlib/PNG), the same
as JS `crc32` libraries produce.

| Offset | Type | Field |
|---|---|---|
| 0 | u8[8] | Signature `89 44 53 41 0D 0A 1A 0A` (`\x89DSA\r\n\x1a\n`) |
| 8 | u16 | Format major (1). Refuse files with another major |
| 10 | u16 | Format minor |
| 12 | u32 | Header size |
| 16 | u32 | File size. Must equal the file's length |
| 20 | u32 | CRC-32 of every byte from offset 24 to the end |
| 24 | u32 | Type: `'FONT'`, `'SND '`, `'PCM '`, `'DATA'` (four ASCII characters, read as text) |
| 28 | u16 | Type version |
| 30 | u16 | Flags (0) |
| 32 | u16 ×4 | Asset version major, minor, patch, reserved |
| 40 | u16 ×4 | Minimum firmware major, minor, patch, reserved |
| 48 | u32 | Info offset: an info block of 240 bytes, below |
| 52 | u32 | Data offset |
| 56 | u32 | Data size |

Info block (240 bytes at the info offset, NUL-padded text):

| Offset | Size | Field |
|---|---|---|
| 0 | 48 | Identifier, such as `dualslide.font.pixel16`: what games ask for |
| 48 | 32 | Name, for display |
| 80 | 32 | Author |
| 112 | 128 | Description |

```js
function checkAsset(b) {
  const v = new DataView(b.buffer, b.byteOffset, b.byteLength), sig = [0x89,0x44,0x53,0x41,0x0D,0x0A,0x1A,0x0A];
  if (b.length < 72 || sig.some((x, i) => b[i] !== x)) return { ok: false, reason: 'not a DualSlide asset' };
  if (v.getUint16(8, true) !== 1) return { ok: false, reason: 'made for a different DualSlide' };
  if (v.getUint32(16, true) !== b.length) return { ok: false, reason: 'file is incomplete' };
  if (crc32(b.subarray(24)) !== v.getUint32(20, true)) return { ok: false, reason: 'file is damaged' };
  const txt = (o, n) => new TextDecoder().decode(b.subarray(o, o + n)).replace(/\0.*$/s, '');
  const info = v.getUint32(48, true);
  return {
    ok: true,
    type: txt(24, 4).trim(),
    version: [v.getUint16(32, true), v.getUint16(34, true), v.getUint16(36, true)],
    minimumFirmware: [v.getUint16(40, true), v.getUint16(42, true), v.getUint16(44, true)],
    id: txt(info, 48), name: txt(info + 48, 32), author: txt(info + 80, 32), description: txt(info + 112, 128),
  };
}
```

Compare `minimumFirmware` with the firmware version from GET_INFO when a
DualSlide is connected, and suggest a firmware update if it's newer.

### Matching rules (for showing "this game needs…")

A game's dependency says identifier, type and minimum version. An installed
asset satisfies it when the identifier and type match, the **major** version
is the same, and its version is at least the minimum. When the drive holds
two copies with the same identifier and major version, the DualSlide uses the
newer one. Assets are made with `software/sdk/tools/make_dsa.py`. The
dependency list in a `.dsg` is described in `software/sdk/README.md`.

---

## 6. Firmware update

The page sends the new firmware to the running DualSlide over the same USB
connection as everything else, so no driver, extra device or second
permission prompt is involved. The DualSlide stores the download in a spare
half of its flash and checks it. Then it restarts, its bootloader installs the
firmware, and it comes **straight back on**, normally within 2 seconds. The
user doesn't press anything.

It's safe at every step. Nothing is installed until the whole image has
arrived and its CRC matches. If the cable comes out or the power fails
partway, the DualSlide keeps (or returns to) working firmware, and the page
can simply start again. Games, assets and saves are never touched, with one
exception: firmware 1.2.0 can't be reached this way from 1.1 or earlier (see
"Updating from firmware 1.1 or earlier" below).

### Firmware releases

Every firmware version is a GitHub release of `uSolder/DualSlide`, built by
GitHub Actions from the tagged source (`.github/workflows/firmware-release.yml`).
The asset names never change:

| Asset | What |
|---|---|
| `firmware.json` | The manifest the website reads (below) |
| `DualSlideFirmware.bin` | The update image, sent with UPDATE_BEGIN/WRITE/FINISH |
| `DualSlideFirmware.elf`, `DualSlideBootloader.elf` | The full install, with STM32CubeProgrammer: a new board, or a DualSlide on 1.1 or earlier moving to 1.2.0 or later (below). Not for the website. Every DualSlide should leave the factory with 1.2.0 or later, so it can be updated from any browser (section 7) |

`firmware.json`:

```json
{
  "version": "1.1.0",
  "tag": "v1.1.0",
  "file": "DualSlideFirmware.bin",
  "size": 133776,
  "crc32": "2171c319",
  "sha256": "ff1c34db…",
  "update_from": "1.2.0",
  "url": "https://raw.githubusercontent.com/uSolder/DualSlide/firmware/v1.1.0/DualSlideFirmware.bin",
  "release": "https://github.com/uSolder/DualSlide/releases/tag/v1.1.0"
}
```

`size` and `crc32` are what UPDATE_BEGIN needs. Check the downloaded `.bin`
against both, and `sha256`, before sending anything.

`update_from` is the oldest running firmware that may take this image as an
ordinary update. Releases from 1.2.0 on have it; a manifest without it (1.1.0)
means `"1.0.0"`. Offer the update, by WebUSB or `FIRMWARE.BIN`, only when the
DualSlide's firmware (GET_INFO, or `firmware=` in `DSINFO.TXT`) is at least
`update_from`.

### Updating from firmware 1.1 or earlier

**Never offer 1.2.0 or later as an update to a DualSlide on 1.1.x or 1.0.x.**
Firmware 1.2.0 changes the flash layout and the bootloader, which an update
can't replace:
- The 1.1 bootloader looks for staged updates where 1.1 keeps them. Firmware
  1.2.0 stages them elsewhere, so after such an update no later update would
  ever install.
- The drive is laid out differently, so 1.2.0 would start with an empty drive:
  every game and asset on it would be gone.

The rule for the page: compare the running firmware with `update_from`. When
it is older, don't send the image. Say instead that this DualSlide needs a
full install of the new firmware (a support procedure), and that its games
should be copied off the `DUALSLIDE` drive first.

The full install, for support:
1. Copy everything off the `DUALSLIDE` drive and check that the copies open.
2. Put the DualSlide in ST's ROM bootloader (Recovery, below).
3. Program `DualSlideBootloader.elf` and `DualSlideFirmware.elf` with
   STM32CubeProgrammer. Don't choose a full-chip erase: programming the files
   erases only what they need, which keeps the saves.
4. On its first start the DualSlide finds the old drive layout, starts an
   empty drive and formats it.
5. Copy the games back. Each bundled `.dsg` installs what it needs; old games
   (format 1) show "Game update needed" until replaced with their 1.2 builds.

To go back to 1.1, do the same with the 1.1.0 release's `.elf` files. That
also empties the drive, so copy it off first.

**Fetching from the page.** GitHub serves release downloads without CORS
headers, so browser code can't fetch them. The release workflow therefore also
copies `firmware.json` and `DualSlideFirmware.bin` onto the repository's
`firmware` branch, served by raw.githubusercontent.com, which does allow it:

| URL | What |
|---|---|
| `https://raw.githubusercontent.com/uSolder/DualSlide/firmware/latest/firmware.json` | The newest release's manifest |
| `https://raw.githubusercontent.com/uSolder/DualSlide/firmware/v1.1.0/…` | A particular release, kept for good |

The manifest's `url` points at its own version's folder, so a manifest and its
image always match. GitHub caches these files for up to 5 minutes, so a new
release can take that long to appear. For the release history (version list,
dates, notes), `https://api.github.com/repos/uSolder/DualSlide/releases` also
works from the page. It's limited to 60 requests an hour per visitor, so don't
poll it.

```js
async function latestFirmware() {
  const manifest = await (await fetch(
    'https://raw.githubusercontent.com/uSolder/DualSlide/firmware/latest/firmware.json', { cache: 'no-cache' })).json();
  const bin = await (await fetch(manifest.url)).arrayBuffer();
  if (bin.byteLength !== manifest.size || hex(crc32(new Uint8Array(bin))) !== manifest.crc32 ||
      hex(await crypto.subtle.digest('SHA-256', bin)) !== manifest.sha256) throw new Error('download damaged');
  return { version: manifest.version.split('.').map(Number), bin };
}
```

**Publishing a new version** is up to the firmware team: raise
`firmware/system/firmware_version.h`, commit, then push a tag `v<version>`. The
workflow refuses a tag that doesn't match the version in the source.

### The requests

All are vendor requests to interface 1 (`requestType: 'vendor'`,
`recipient: 'interface'`, `index: 1`), sent one after another. Each one either
succeeds, or **stalls** (the promise rejects, or resolves with
`status: 'stall'`), meaning "refused, nothing installed".

| Step | Request | `value` | Data |
|---|---|---|---|
| 1 | UPDATE_BEGIN `0x12` | 0 | 16 bytes, little-endian: u32 image size, u32 CRC-32 of the image, u16 version major, minor, patch, u16 0 |
| 2 | UPDATE_WRITE `0x13` | block number, from 0 | The image in 1024-byte blocks, in order. Only the last may be shorter |
| 3 | UPDATE_FINISH `0x14` | 0 | none. The DualSlide checks the whole image, then restarts to install it |

- The CRC is standard CRC-32 (zlib, PNG, `crc32` npm packages), over the whole `.bin`.
- A BEGIN always starts afresh. After any stall, retry from BEGIN.
- FINISH stalls if bytes are missing, the CRC differs, or the file isn't
  DualSlide firmware (the device checks it would run before accepting it).
- Sending takes about half a second at full speed.

### Steps

1. **Check the version.** Read it from the device version as soon as the
   DualSlide is detected (section 1, "Detecting a DualSlide"). Offer the update
   when the published version is newer. It works whether the DualSlide is on or
   off.
2. **Send it.** Ask the user to eject the drive in their file manager first,
   so no copy is left half-written.
3. **Wait for it to come back.** After FINISH the DualSlide disconnects within
   a fraction of a second (a `disconnect` event) and reconnects about 2 seconds
   later (a `connect` event; the device is in `getDevices()` again, with no
   prompt). A DualSlide that was on comes back on. One that was off comes back
   off. Open it, call GET_INFO and check the version. That's the success
   check. If it hasn't returned within 15 seconds, say so and suggest
   unplugging and replugging.

```js
async function updateFirmware(device, bin /* ArrayBuffer */, [major, minor, patch]) {
  const image = new Uint8Array(bin);
  const ctl = (request, value, data) => device.controlTransferOut(
    { requestType: 'vendor', recipient: 'interface', request, value, index: 1 }, data);
  const check = r => { if (r.status !== 'ok') throw new Error('DualSlide refused the update'); };

  const begin = new DataView(new ArrayBuffer(16));
  begin.setUint32(0, image.length, true);
  begin.setUint32(4, crc32(image), true);           // any zlib-compatible CRC-32
  begin.setUint16(8, major, true); begin.setUint16(10, minor, true); begin.setUint16(12, patch, true);
  check(await ctl(0x12, 0, begin.buffer));

  for (let block = 0; block * 1024 < image.length; block++) {
    check(await ctl(0x13, block, image.subarray(block * 1024, (block + 1) * 1024)));
    onProgress((block + 1) * 1024 / image.length);
  }

  const back = new Promise(resolve => navigator.usb.addEventListener('connect', e => resolve(e.device), { once: true }));
  check(await ctl(0x14, 0));                         // the DualSlide restarts now
  const again = await Promise.race([back, new Promise((_, no) => setTimeout(() => no(new Error('did not come back')), 15000))]);
  await again.open();
  if (again.configuration === null) await again.selectConfiguration(1);
  return (await getInfo(again)).firmware;            // e.g. [1, 1, 1]
}
```

### Recovery (should firmware ever fail to start)

The bootloader never starts firmware that wasn't completely installed, so
this shouldn't be needed. ST's ROM bootloader is still available as a last
resort: **plug the DualSlide in while it is off, then press the secondary
button**. It appears as `0483:DF11` ("STM32 BOOTLOADER") and can be loaded with
STM32CubeProgrammer. That's a support procedure, not part of the website.

### Platform notes

- **Windows, macOS, ChromeOS:** nothing to install.
- **Linux:** one udev rule lets the browser open the DualSlide:
  ```
  SUBSYSTEM=="usb", ATTR{idVendor}=="1209", ATTR{idProduct}=="0002", TAG+="uaccess"
  ```

---

## 7. The drive (every browser)

The DualSlide's drive (`DUALSLIDE`) is an ordinary USB drive, so any browser
can use it: the page reads a file from it through a file picker or a dropped
folder, and saves files for the person to copy onto it. Two files at the top
of the drive make this work, `DSINFO.TXT` and `FIRMWARE.BIN`. Both need
firmware 1.2.0 or later; older firmware has neither. (Test builds before 1.2.0
also wrote a `SYSTEM.DSA`; the release doesn't, and an old copy can be
deleted.)

If the DualSlide can't read its drive, it shows that on its screen and the
computer sees a drive with no disk in it (like an empty card reader). The
person chooses on the DualSlide whether to erase it; WebUSB, including
firmware updates, still works meanwhile.

### `DSINFO.TXT`: the DualSlide describes itself

A read-only text file of `key=value` lines. The first line is `DualSlide`.
Lines end in CRLF.

```text
DualSlide
firmware=1.2.0
serial=3135510A
drive_bytes=624128
free_bytes=509952
update_problem=it is older than the firmware this DualSlide has
```

| Key | Value |
|-----|-------|
| `firmware` | Running firmware version, `major.minor.patch`. |
| `serial` | 8 capital hex digits, the same serial as GET_INFO. |
| `drive_bytes` | Size of the drive's data area: clusters × cluster size. |
| `free_bytes` | Free clusters × cluster size, worked out when the file is read. |
| `update_problem` | Only present after the DualSlide turned down a `FIRMWARE.BIN`. A short sentence to show the person. It lasts until the DualSlide next restarts, apart from the restart that brings an ejected drive back. |

Rules for the page:
- Ignore lines you don't know; later firmware may add keys.
- The file is always 512 bytes. The text is padded with spaces up to a final
  CRLF, so trim each line.
- The DualSlide generates the contents each time the computer reads it. If the
  file is deleted, the DualSlide recreates it at its next start.
- The computer keeps the copy it read earlier. Tested on Windows: after a
  file was copied onto the drive, reading `DSINFO.TXT` again (even 30 s
  later) still gave the old `free_bytes`, though the DualSlide had the new
  number. So treat `free_bytes` as it was when the drive appeared. It is
  fresh again whenever the drive reappears: after the DualSlide is replugged,
  or after it restarts (an update, or an ejected `FIRMWARE.BIN` that was
  turned down).

### `FIRMWARE.BIN`: install firmware by copying a file

To update without WebUSB, give the person the release's `DualSlideFirmware.bin`
saved as **`FIRMWARE.BIN`** and ask them to copy it to the top of the
`DUALSLIDE` drive, then eject the drive.

The DualSlide looks at `FIRMWARE.BIN` once the computer has finished with it:
- when the drive is ejected,
- when the computer has written nothing for 1 second, or
- when the cable comes out (or, if the DualSlide loses power, at its next
  start).

It checks the file as UPDATE_FINISH does: it must be firmware for this board,
complete and undamaged, and the same version or newer than the one running.
- **Good file:** it is copied to the spare flash, `FIRMWARE.BIN` is deleted,
  and the DualSlide restarts. The bootloader installs it and the DualSlide
  comes back as it was (on if it was on, off if it was off). Games, assets and
  saves stay. The drive disappears and comes back during this, which is
  normal.
- **The firmware already installed:** the file is deleted and nothing else
  happens.
- **Bad file:** the file is deleted, nothing is installed, and `DSINFO.TXT`
  gains an `update_problem` line. If the drive was ejected, the DualSlide
  restarts as well, so the drive comes back by itself with the reason in
  `DSINFO.TXT` (the line survives that one restart). The texts are:

  | `update_problem=` | Meaning |
  |-------------------|---------|
  | `it isn't firmware for this DualSlide` | No info block, wrong board, or not a runnable image. |
  | `it is older than the firmware this DualSlide has` | Older version than the running one. |
  | `it is incomplete or damaged` | Size or CRC doesn't match the info block (a half-copied file, or one changed after building). |
  | `it could not be stored; try again` | Writing the spare flash failed. |

  While the computer is still writing, a file that looks incomplete is left
  alone; it is only turned down once the computer has finished (one of the
  three signals above).

After the person ejects, the drive comes back by itself within a few seconds
either way: read `DSINFO.TXT` again and check that `firmware=` shows the new version, or that
an `update_problem` line explains why not.

### The image info block

The DualSlide only accepts an image that carries an info block, so the page
should check for it before offering `FIRMWARE.BIN`. Images built from this
version on have it; **the 1.1.0 release image does not**, so don't offer the
drive route for it.

The block is 24 bytes at offset `0x400` (1024) of the `.bin`, little-endian:

| Offset | Size | Field | Value |
|--------|------|-------|-------|
| 0x400 | 4 | Magic | `INFO` (bytes `49 4E 46 4F`, `0x4F464E49` as a little-endian u32) |
| 0x404 | 2 | Info version | 1 |
| 0x406 | 2 | Board | 1 |
| 0x408 | 2 | Version major | |
| 0x40A | 2 | Version minor | |
| 0x40C | 2 | Version patch | |
| 0x40E | 2 | Reserved | 0 |
| 0x410 | 4 | Image size | Must equal the file size. |
| 0x414 | 4 | Image CRC | zlib CRC-32 of the whole file with these 4 bytes read as zero. |

```js
function imageInfo(image) {                         // image: Uint8Array of the .bin
  if (image.length < 0x418) return null;
  const v = new DataView(image.buffer, image.byteOffset, image.byteLength);
  if (v.getUint32(0x400, true) !== 0x4F464E49 || v.getUint16(0x406, true) !== 1) return null;
  const copy = image.slice(); copy.fill(0, 0x414, 0x418);
  if (v.getUint32(0x410, true) !== image.length || crc32(copy) !== v.getUint32(0x414, true)) return null;
  return { version: [v.getUint16(0x408, true), v.getUint16(0x40A, true), v.getUint16(0x40C, true)] };
}
```

The `crc32` in `firmware.json` is the CRC of the file as it is, which is not
the same number as the stamped image CRC.

---

## 8. Test checklist

Stream and controls:
- [ ] Connect on Windows, macOS and Linux with no driver install (Linux: udev rule).
- [ ] The drive still appears and games still copy while the page is connected.
- [ ] GET_INFO shows the right firmware version, serial, and the running game.
- [ ] Start USB Controller after connecting: HELLO arrives, then CONTROLS at about 60/s.
- [ ] Connect while USB Controller is already running: HELLO arrives right away.
- [ ] Quit to the launcher: GOODBYE arrives, and the emulator releases its buttons.
- [ ] A quick button tap is never missed (watch the "pressed since" bits).
- [ ] Sequence numbers don't jump during normal use.
- [ ] PING/PONG round trip is within about two frames (under 35 ms): apps answer once a frame.
- [ ] Unplug and replug: the page reconnects via `getDevices()` and SET_HOST_STATE 1.
- [ ] Closing the tab makes the DualSlide show "not connected".
- [ ] A second tab gets a clear "already in use" message.

Assets:
- [ ] A good `.dsa` copies into `ASSETS` (created if missing).
- [ ] A truncated or edited `.dsa` is refused before copying.
- [ ] A game that needs a missing asset says so in the launcher, and runs after upload.

Firmware:
- [ ] Plug in an approved DualSlide that's off: the page detects it and shows its version without a click.
- [ ] Plug in one that's on, and one already plugged in when the page loads: both are detected.
- [ ] An update banner appears only when the published version is newer.
- [ ] Update to a newer build: the DualSlide comes back by itself (on if it was on, off if it was off) and shows the new version.
- [ ] Games, assets and saves are still on the drive afterwards.
- [ ] Update while a game is running, and while USB Controller is streaming.
- [ ] A wrong file (not a DualSlide `.bin`) is refused at FINISH and the DualSlide keeps running.
- [ ] Unplugging mid-download: the old firmware still runs, and a retry succeeds.
- [ ] Closing the tab mid-download: same.
