# Claude Hardware Buddy ↔ Sphero R2-D2 Bridge

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

Turn a Sphero R2-D2 toy into a physical status indicator for [Claude](https://claude.ai) — R2-D2 reacts in real time as Claude thinks, waits for your permission, and finishes tasks.

<img src="media/r2d2_buddy.jpg" width="400" alt="Claude R2D2 Buddy">

https://github.com/user-attachments/assets/fcc4098f-7bdc-48ee-8253-63602be982d3

When Claude is **working**, R2-D2 chirps and looks around with a blue glow. When Claude **needs your approval** for a tool call, R2-D2 gets impatient with an orange alert. When Claude **finishes**, R2-D2 chatters happily in white. All driven by a tiny ESP32-C6 bridging Claude Desktop's Hardware Buddy feature to the R2-D2 over BLE.

```
Claude Desktop (Hardware Buddy)
          ↕  Nordic UART Service (BLE peripheral)
       ESP32-C6
          ↕  Sphero V2 BLE protocol (BLE central)
       Sphero R2-D2
```

## How It Works

The ESP32-C6 runs simultaneously as a BLE **peripheral** (for Claude) and a BLE **central** (for R2-D2). Claude Desktop sends newline-delimited JSON heartbeats and commands over the Nordic UART Service; the translator maps them to Sphero V2 binary packets that drive R2-D2's LED, animations, and head rotation.

The R2-D2 Sphero BLE protocol was reverse-engineered by the [freer2](https://github.com/njbernstein/freer2) project — this firmware owes its R2-D2 UUIDs, magic handshake string, and packet format to that work.

## Hardware

- **ESP32-C6** development board (any variant with NimBLE support)
- **Sphero R2-D2** app-enabled toy

## Build & Flash

```bash
idf.py set-target esp32c6
idf.py build flash monitor
```

NimBLE is already selected in `sdkconfig.defaults`; no `menuconfig` step needed.

## Usage

1. Flash the firmware and power on the ESP32-C6.
2. Power on R2-D2 — the firmware scans for any BLE device whose name starts with `D2-` and connects automatically.
3. In Claude desktop: **Developer → Open Hardware Buddy → Connect → "Claude-R2D2"**.

## R2-D2 Behaviour

All reactions are defined in the action table in `translator.c` and can be freely customized:

| Event | Animation | Front LED | Back LED | Head |
|-------|-----------|-----------|----------|------|
| **Connected** | Happy | 🟢 (0, 255, 80) | 🟢 (0, 255, 80) | 90° |
| **Permission pending** | Alert | 🟠 (255, 80, 0) | 🟠 (255, 40, 0) | 45° |
| **Claude working** | Chatty | 🔵 (0, 100, 255) | 🔵 (0, 60, 255) | −30° |
| **Task complete** | Happy | ⚪ (255, 255, 255) | ⚪ (255, 255, 255) | 0° |
| **Disconnected** | Sad | ⚫ (0, 0, 0) | ⚫ (0, 0, 0) | 0° |

A keepalive wake packet is sent every 3 s to prevent R2-D2's inactivity timeout.

### Customizing R2-D2 Reactions

Edit the action table in `main/translator.c` (lines 126–133):

```c
static const r2d2_action_t s_actions[EVT_COUNT] = {
    //                       front            back             head
    [EVT_CONNECTED]   = { ANIM_HAPPY,     0, 255,  80,    0, 255,  80,   90.0f },
    [EVT_WAITING]     = { ANIM_CHATTY,  255,  80,   0,  255,  40,   0,   45.0f },
    [EVT_RUNNING]     = { ANIM_UNK_10,    0, 100, 255,    0,  60, 255,  -30.0f },
    [EVT_DONE]        = { ANIM_ASTERISK,255, 255, 255,  255, 255, 255,    0.0f },
    [EVT_DISCONNECTED]= { ANIM_SAD,       0,   0,   0,    0,   0,   0,    0.0f },
};
```

Each row format: `{ animation, front_R, front_G, front_B, back_R, back_G, back_B, head_degrees }`

**Available animations** (defined lines 89–106):

| ID | Macro | Description |
|----|----|---|
| 0 | `ANIM_IDLE` | Blinks red/blue — avoid, not a static state |
| 3 | `ANIM_ALERT` | Impatient / waiting |
| 4 | `ANIM_SAD` | Denied |
| 7 | `ANIM_HAPPY` | Approved / excited |
| 9 | `ANIM_WIGGLE` | Wiggle body |
| 13 | `ANIM_CHATTY` | Longer R2D2 chatter |
| 15 | `ANIM_HAHAHA` | Hahaha laugh |
| 1, 2, 5, 6, 8, 10–12, 14 | `ANIM_UNK_*` | Unknown — try experimentally! |

**Tips for experimentation:**
- Change any event's animation to try new effects (e.g., swap `EVT_DONE` to `ANIM_WIGGLE`)
- Adjust RGB values (0–255) for front and back LEDs independently
- Adjust `head_degrees` (−160° to +180°) to tilt the head

After editing, rebuild and flash:
```bash
idf.py build flash monitor
```

Monitor the logs to confirm your changes:
```bash
idf.py monitor
# Look for "→ animate(N)" and "→ front_led(...)" in the output
```

## Sphero Connection Handshake

R2-D2 requires a two-phase BLE setup before it will accept commands:

1. **Phase 1** — discover `CONNECT_SERVICE`, subscribe `HANDLE_CHAR` for notifications, write the magic string `"usetheforce...band"` to `CONNECT_CHAR`.
2. **Phase 2** — after the magic write is ACKed, R2-D2 exposes `MAIN_SERVICE`; re-discover, find `CMD_CHAR`, subscribe its CCCD, then send the wake command.

## Protocol

**Claude → ESP32** (NUS RX characteristic): newline-terminated JSON objects.

| Field | Meaning |
|-------|---------|
| `total`, `running`, `waiting` | Heartbeat — active tool counts |
| `cmd` | Command string (`status`, `owner`, `name`, `unpair`, `char_begin`, `file`, `chunk`, `file_end`, `char_end`) |

**ESP32 → Claude** (NUS TX notify): JSON ack objects, one per line, e.g. `{"ack":"status","ok":true,...}`.

**ESP32 → R2-D2** (Sphero V2 BLE): binary packets — `8D FLAGS DID CID SEQ [payload] CHK D8`. No length byte; checksum covers FLAGS through the last payload byte.

| Command | DID | CID | Payload |
|---------|-----|-----|---------|
| Wake / keepalive | `0x13` | `0x0D` | — |
| Animation | `0x17` | `0x05` | `00 <anim_id>` |
| Front LED colour | `0x1A` | `0x0E` | `00 07 R G B` (mask=0x0007, channels 0–2) |
| Back LED colour | `0x1A` | `0x0E` | `00 70 R G B` (mask=0x0070, channels 4–6) |
| Head rotation | `0x17` | `0x0F` | float32 degrees (big-endian) |

Animation IDs used: `0` idle, `3` alert, `4` sad, `7` happy, `13` chatty.

## Limitations

- **No R2-D2 sleep/wakeup support** — the firmware does not implement Sphero sleep commands (`DID=0x13 CID=0x01`); R2-D2 stays awake as long as the keepalive packets are sent every 3 s.
- **No persistent pairing** — on each boot, R2-D2 re-scans and re-connects from scratch (no NVS pairing cache implemented).
- **No error recovery** — if R2-D2 disconnects abruptly, the firmware retries the scan but does not implement exponential backoff or jitter.

## Source Files

| File | Role |
|------|------|
| `main/main.c` | Entry point — NVS init, queue creation, NimBLE init, module wiring |
| `main/common.h` | Shared types, UUIDs, queue handles, connection-state globals |
| `main/nus_peripheral.c` | BLE peripheral — NUS GATT service, advertising, RX → queue, TX notify |
| `main/r2d2_central.c` | BLE central — scan, connect, two-phase GATT discovery, TX task, keepalive |
| `main/translator.c` | JSON parser, Sphero packet builder, state-machine mapping Claude → R2-D2 |

## Acknowledgements

- [Claude Desktop Buddy](https://github.com/anthropics/claude-desktop-buddy) — Anthropic's original hardware design and Hardware Buddy feature reference
- [freer2](https://github.com/njbernstein/freer2) — R2-D2 BLE protocol reverse engineering (UUIDs, magic handshake, Sphero V2 packet format)
- [Espressif ESP-IDF](https://github.com/espressif/esp-idf) — ESP32 SDK with NimBLE

## License

MIT — see [LICENSE](LICENSE).
