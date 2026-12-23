# DualSlide web integration

This guide is for the team building the DualSlide website. It covers three
features, all through Chrome or Edge on a computer the DualSlide is plugged
into by USB-C:

1. **Real controls in the web emulator**: the DualSlide streams its sliders and
   buttons to the page.
2. **Asset upload**: copying fonts and sounds (`.dsa` files) onto the DualSlide.
3. **Firmware update**: putting new firmware on the DualSlide from the page.

All of it needs firmware 1.1.0 or later. The browser APIs are WebUSB (features 1
and 3) and the File System Access API (feature 2). Firefox and Safari have
neither, so show a clear "use Chrome or Edge" message there.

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
| WebUSB landing page | `https://dualslide.usolder.com/#connect` |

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
  update.
- The `disconnect` event fires when it's unplugged or restarts.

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

**Landing page.** The device names `https://dualslide.usolder.com/#connect` as
its WebUSB landing page. Some Chrome versions use this to suggest the site when
a DualSlide is plugged in, and Chrome's device picker may show it. Make that
URL open the connect flow.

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
  // Tell the user to eject the drive (or wait a second) before starting the game.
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
can simply start again. Games, assets and saves on the drive are never
touched.

### Firmware releases

Every firmware version is a GitHub release of `uSolder/DualSlide`, built by
GitHub Actions from the tagged source (`.github/workflows/firmware-release.yml`).
The asset names never change:

| Asset | What |
|---|---|
| `firmware.json` | The manifest the website reads (below) |
| `DualSlideFirmware.bin` | The update image, sent with UPDATE_BEGIN/WRITE/FINISH |
| `DualSlideFirmware.elf`, `DualSlideBootloader.elf` | First install on a new board, with STM32CubeProgrammer. Not for the website |

`firmware.json`:

```json
{
  "version": "1.1.0",
  "tag": "v1.1.0",
  "file": "DualSlideFirmware.bin",
  "size": 133776,
  "crc32": "2171c319",
  "sha256": "ff1c34db…",
  "url": "https://raw.githubusercontent.com/uSolder/DualSlide/firmware/v1.1.0/DualSlideFirmware.bin",
  "release": "https://github.com/uSolder/DualSlide/releases/tag/v1.1.0"
}
```

`size` and `crc32` are what UPDATE_BEGIN needs. Check the downloaded `.bin`
against both, and `sha256`, before sending anything.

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

## 7. Test checklist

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
