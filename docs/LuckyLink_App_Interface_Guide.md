# LuckyLink App ↔ Device Interface Guide

Version 1.0 · 2026-11-17 · BLE protocol version 2 · device firmware 0.2.0

This guide has everything you need to build the LuckyLink mobile app's Bluetooth side. It covers the BLE connection, every message, the end-to-end flows, what the device does, and what the app must do. Read it from start to finish once. After that, use section 6 (message reference) and section 7 (flows) for lookup while you code.

The full product specification is `Docs/LuckyLink开发规范-v0.2.md` (Chinese). This guide is the app-facing extract of that spec. If the two ever disagree, report it — don't guess.

---

## 1. Overview

### 1.1 What the product does

LuckyLink is a small pendant for an elderly person. A family member's phone talks to it over Bluetooth Low Energy (BLE). The pendant has no cellular or Wi-Fi connection; the phone app is its only gateway to the family.

| Direction | Feature | User action |
|---|---|---|
| Pendant → app (uplink) | **HELLO**: "I'm thinking of you" | Elder presses **button 1** |
| Pendant → app | **Voice clip**: up to 30 s | Elder **holds button 2** (≥ 0.6 s) and speaks |
| App → pendant (downlink) | **Family hello**: pendant breathes yellow until the elder confirms | Family taps "Say hello" in the app |
| App → pendant | **Voice message**: up to 30 s, queued in a playlist on the pendant | Family records a message in the app |
| Pendant | **Play next message** | Elder **short-presses button 2** (< 0.6 s) |
| Pendant | **Confirm family hello** | Elder presses **button 1** while the light breathes yellow |

Everything the elder creates while the phone is away (hellos, a voice clip, hello confirmations) is stored on the pendant and delivered when the app reconnects. Voice messages already on the pendant can be played without the phone.

### 1.2 Roles and responsibilities

- **Pendant** = BLE peripheral and GATT server. It owns the hardware, the stored data, and the **playlist** (the authoritative list of voice messages waiting to be played).
- **App** = BLE central and GATT client. It shows information, sends commands, and stores everything it receives before acknowledging it.

The protocol is built around reliable delivery. Anything important is persisted by the sender, retransmitted until acknowledged, and deduplicated by ID on the receiver. Your app must follow the same discipline (section 9).

### 1.3 Terms

| Term | Meaning |
|---|---|
| HELLO | Greeting created by the elder (button 1). Identified by `event_id`. |
| Clip | Voice recording made on the pendant (button 2 hold). Identified by `clip_id`. Uploaded to the app. |
| APP_HELLO / family hello | Greeting sent by the app. Identified by `app_hello_id` (chosen by the app). |
| Message / msg | Voice message recorded in the app and downloaded to the pendant. Identified by `msg_id` (chosen by the app). |
| Playlist / inbox | The ordered list of messages on the pendant. Short press plays item 1. **The pendant's copy is the source of truth.** |
| Owner | The one phone bonded with the pendant. Only the owner can use it. |
| tx_id | Per-connection request number used to match a command to its result. |

### 1.4 Current implementation status

The firmware runs on the LuckyLink product PCB (ESP32-S3; earlier builds ran on a development board, whose support was removed on 2026-11-27). Everything in this guide is implemented. The full protocol has been tested end to end against the reference client `tools/luckylink_app.py` on a **Windows PC**. **No phone has been tested yet.** Treat the iOS and Android notes in section 10 as guidance that still needs verification on real phones.

---

## 2. BLE layer

### 2.1 Advertising and discovery

| Item | Value |
|---|---|
| Advertising data | Flags + complete list of 128-bit service UUIDs (`b7e10000-…`) |
| Scan response | Complete local name `LuckyLink-XXXX` + manufacturer data (below) |
| Advertising interval | 100–150 ms, connectable, general discoverable |
| Connections | One at a time. While connected, the pendant does not advertise. |

`XXXX` is the last 2 bytes of the device ID in upper-case hex. The name is only for humans. **Identify devices by `device_id` from the INFO characteristic, never by MAC address or by the OS-assigned identifier.** iOS hides MAC addresses, and phones may see a different address after bonding.

Filter scans by the service UUID; the name is in the scan response, which some scans don't collect.

**Manufacturer data in the scan response** (added 2026-11-25) tells you, without connecting, whether a charm is paired:

| Bytes | Content |
|---:|---|
| 0..1 | Company ID `0xFFFF` (little-endian `ff ff`; the Bluetooth SIG test ID, to be replaced by an assigned ID before production) |
| 2 | Format version, `1` |
| 3 | Flags: bit 0 = 1 **paired**; 0 = in its pairing window (new, or just factory reset). Other bits are reserved (0). |
| 4..11 | First 8 bytes of `device_id` |

Android `getManufacturerSpecificData(0xFFFF)` and bleak `manufacturer_data[0xFFFF]` return the payload without the company ID (so flags are at index 1). iOS `kCBAdvDataManufacturerData` includes the company ID as its first 2 bytes (flags at index 3).

Use it to:
- hide charms that are already paired (flag bit 0 = 1) from the "add a charm" list;
- spot your own charm after a factory reset: it advertises with your `device_id` prefix and bit 0 = 0 (see 2.4).

**Other phones can see a paired charm.** It keeps advertising so its owner can reconnect at any time, so any BLE scanner sees it. They cannot use it: a phone that pairs is rejected and disconnected, and an unpaired connection is dropped after 30 s. INFO is readable without encryption, so `device_id` and firmware version are visible to anyone who connects.

### 2.2 GATT service

Service UUID: **`b7e10000-6c75-4c6b-9a21-4c75636b794c`**

| Characteristic | UUID | Properties | Security | Purpose |
|---|---|---|---|---|
| CONTROL | `b7e10001-6c75-4c6b-9a21-4c75636b794c` | Write (with response) | Encrypted link + owner | App → pendant commands, 20-byte frames |
| EVENT | `b7e10002-6c75-4c6b-9a21-4c75636b794c` | Notify | Sent only to the authorized owner | Pendant → app events and command results, 20-byte frames |
| AUDIO | `b7e10003-6c75-4c6b-9a21-4c75636b794c` | Notify | Sent only to the authorized owner | Uplink clip audio packets |
| INFO | `b7e10004-6c75-4c6b-9a21-4c75636b794c` | Read | None (readable before pairing) | Device info JSON |
| RX_AUDIO | `b7e10005-6c75-4c6b-9a21-4c75636b794c` | Write without response (also accepts write with response) | Encrypted link + owner | Downlink message audio packets |

Notes:
- Writes to CONTROL or RX_AUDIO from a non-owner, or over an unencrypted link, are rejected with an ATT error (insufficient authentication/authorization) and have no effect.
- A CONTROL write whose length is not exactly 20 bytes is rejected with ATT error "invalid attribute value length".
- If the pendant's command queue is momentarily full, a CONTROL write fails with "insufficient resources". Retry after a short delay.
- The pendant accepts CCCD subscriptions from anyone, but it only sends notifications to the authorized owner.

### 2.3 INFO characteristic

Read it first after connecting. Example:

```json
{"protocol":2,"device_id":"20d2769cff42a93591576098792ba11b","fw":"0.2.0","hw":"luckylink-pcb-v1",
 "audio":{"codec":1,"rate":16000,"channels":1,"bits":16,"max_ms":30000},
 "charging":"unknown","rx_audio":true,
 "inbox":{"capacity_bytes":1441792,"max_msgs":8,"max_ms":30000}}
```

| Field | Meaning |
|---|---|
| `protocol` | Must be `2`. Otherwise show "Please update the pendant/app" and do not continue. |
| `device_id` | 32 lower-case hex chars (128-bit). Stable for the device's life; changes only after a full flash erase. Use it as the device's primary key. |
| `fw`, `hw` | Firmware version and hardware name, for display and bug reports. |
| `audio` | The only audio format, used for both directions: 16 kHz, mono, signed 16-bit little-endian PCM (codec 1). |
| `charging` | Always `"unknown"`. The hardware cannot detect charging. Don't show a charging icon. |
| `inbox.capacity_bytes` | Total storage for messages. See 7.6 for how space is consumed. |
| `inbox.max_msgs` | Maximum number of messages in the playlist (8). |

The JSON is at most 512 bytes. Use a long read if your BLE library needs one.

### 2.4 Pairing, bonding and ownership

The pendant uses LE Secure Connections, "Just Works" (no PIN), with bonding. It accepts **one owner**, and its pairing life cycle has four states:

| State | When | What the pendant does | Leaves when |
|---|---|---|---|
| **Unpaired, asleep** | Powered on or reset with no owner; pairing window timed out; factory reset done | Radio off, deep sleep. **Not advertising — the app cannot find it.** | Any button press wakes it → pairing |
| **Pairing** | Woken by a button while unpaired | Advertises and accepts a bond for **one 2-minute window** (not restarted by connects/disconnects). Light blinks blue. Buttons do nothing else (no owner to deliver to). | A bond is stored → paired. 2 minutes without a bond → back to sleep. |
| **Paired** | A bond was stored during pairing | Advertises for the owner only. Any other phone that pairs is rejected: its bond is deleted and it is disconnected. Once the bond is stored the pendant stays paired, even if the phone disconnects right away. | Factory reset |
| **Factory reset** | Elder holds **both buttons for 8 seconds** (also works while recording; the clip being recorded is discarded) | Deletes **all data** (hellos, clip, messages, family hello and results); play mode back to on; sends **FACTORY_RESET (0x90)** if the app is connected; then deletes the bond and disconnects | Goes straight to "unpaired, asleep" |

**Current firmware (2026-12-11):** the charm sleeps only after a factory reset (both buttons 8 s, or production test TEST_MODE arg0=2), as in the table above. Any button press then wakes it: it plays a short rising two-note **wake chime** and opens the 2-minute pairing window; that press does nothing else. Powering on or resetting an unpaired charm also opens the window straight away (light blinks blue). When a window ends without a bond, a new one opens by itself (no sleep, no quiet). If a charm is put to sleep while on USB power, unplugging USB may wake it (power switchover). There is no BOOT-button pairing: SW1 (BOOT) is a strapping pin, read only by the production test.

What this means for the app:
1. **Onboarding:** tell the user *"Press any button on the charm (the light starts blinking blue), then tap Continue within 2 minutes."* Then scan, connect, and trigger bonding (10.2, 10.3). If the light is not blinking, the charm is asleep or already paired.
2. A charm that is **already paired to another phone** cannot be taken over. The only way is a factory reset on the charm (both buttons, 8 s).
3. After a factory reset the phone still holds its old bond. Ask the user to **forget the device** in the phone's Bluetooth settings before pairing again (10.4).
   How the app learns about a reset:
   - **Connected at the time:** the app receives FACTORY_RESET (0x90) just before the pendant disconnects.
   - **Not connected:** the charm is asleep and invisible. Once someone presses a button, it advertises with your `device_id` prefix and the paired flag cleared (2.1). A reconnect with the old bond also fails with a missing-key error (10.4).
   - In both cases, treat everything the app knew about that charm as void (undelivered messages, pending family hello, playlist) and show "This charm was reset. Forget it in Bluetooth settings and pair again."
4. An owner reconnects without any button press.
5. Any connection that is not authorized within **30 seconds** is disconnected.
6. There is no "re-pair" command over BLE. Pairing and reset are physical actions only.
7. **Quiet mode** (added 2026-12-10; disabled for part of 2026-12-11, **enabled again**). The chip stays awake, but the charm **does not advertise, drops its connection, and its light is off**.
   - **Enters quiet:** both buttons held 5 seconds (the light turns steady red), then released before 8 seconds. Not while a recording is running.
   - **Leaves quiet:** any button press (with the wake chime). That press does nothing else (no hello, playback or recording). A restart also ends quiet mode.
   - **For the app:** a paired charm in quiet mode looks the same as one that is out of range. Item 4 holds only while the charm is not quiet. Keep the normal reconnect loop; do not treat it as a reset. Holding both buttons on to 8 seconds is a factory reset (then sleep), and a connected app still receives FACTORY_RESET (0x90).

**Just Works gives link encryption but no man-in-the-middle protection.** The button-press pairing window is the only proof of possession, and any phone nearby could bond first during those 2 minutes. Don't describe the link as "authenticated".

### 2.5 MTU and connection parameters

- The pendant supports ATT MTU up to 247. Request the largest MTU you can (Android: `requestMtu(247)`; iOS negotiates by itself).
- Audio payload per packet = `floor((min(MTU − 3, 244) − 8) / 2) × 2` bytes. That is 12 bytes at MTU 23 and 236 bytes at MTU ≥ 247. **Always compute it from the negotiated MTU.** Do not hard-code 236.
- After authorization the pendant asks for a 15–30 ms connection interval, latency 0, and a 4 s supervision timeout. The phone may refuse. The protocol does not depend on it, only throughput does.
- Measured throughput on the dev board with a Windows PC is about **20 KB/s** in each direction. One second of audio is 32 KB, so a 30-second message takes about 50 s to send. Show progress.

---

## 3. Data encoding

### 3.1 General rules

- All integers are **unsigned little-endian**, except audio samples (signed 16-bit LE).
- Encode and decode fields **by byte offset**. Never send in-memory structs.
- Reserved fields and unused arguments **must be 0**.
- CONTROL and EVENT frames are always exactly **20 bytes**, so they fit even at MTU 23.

### 3.2 CONTROL frame (app → pendant), 20 bytes

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 1 | `version` | Always `2` |
| 1 | 1 | `opcode` | See 6.1 |
| 2 | 2 | `tx_id` | 1..65535, increments per command within one connection; after 65535 wrap to 1 (0 is invalid) |
| 4 | 4 | `object_id` | clip_id / event_id / msg_id / app_hello_id, or 0 |
| 8 | 4 | `arg0` | |
| 12 | 4 | `arg1` | |
| 16 | 4 | `arg2` | |

Python `struct` format: `"<BBHIIII"`.

### 3.3 EVENT frame (pendant → app), 20 bytes

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 1 | `version` | Always `2`. Ignore frames with any other value. |
| 1 | 1 | `event_type` | See 6.2 |
| 2 | 1 | `flags` | Currently always 0 |
| 3 | 1 | `status` | Status code (3.6); 0 = OK |
| 4 | 4 | `sequence` | Starts at 1 for each connection and increments per notification. For diagnosing lost notifications only; never use it as an ID. |
| 8 | 4 | `object_id` | |
| 12 | 4 | `arg0` | |
| 16 | 4 | `arg1` | |

Python `struct` format: `"<BBBBIIII"`.

### 3.4 Audio packets (AUDIO notify and RX_AUDIO write)

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | `object_id`: clip_id (AUDIO) or msg_id (RX_AUDIO) |
| 4 | 4 | `offset`: byte position of this data in the PCM stream (starts at 0, excludes any header) |
| 8 | n | PCM bytes; `n` is even, ≤ the max payload in 2.5; only the last packet may be shorter |

`offset` is always even. Every packet carries its absolute position, so ordering never depends on arrival order.

### 3.5 Audio format, CRC and WAV

- PCM: 16 000 Hz, mono, signed 16-bit little-endian, no header. 32 000 bytes per second.
- Length limits for both directions: **9 600 bytes (0.3 s) to 960 000 bytes (30 s)**, always even.
- Integrity check: **CRC-32/ISO-HDLC** (the common "zlib/Ethernet" CRC-32): reflected polynomial `0xEDB88320`, initial value `0xFFFFFFFF`, final XOR `0xFFFFFFFF`. Check value: CRC of ASCII `"123456789"` = `0xCBF43926`. It covers the raw PCM only. Java `java.util.zip.CRC32`, Python `zlib.crc32`, and Swift/zlib `crc32` all match.
- To play or share a received clip, prepend a 44-byte PCM WAV header: RIFF size = 36 + N, `fmt ` chunk (PCM=1, 1 channel, 16000 Hz, byte rate 32000, block align 2, 16 bits), `data` size = N.

### 3.6 Status codes

| Code | Name | Typical meaning |
|---:|---|---|
| 0 | OK | Success |
| 1 | BAD_VERSION | Frame `version` or SESSION_HELLO protocol version is not 2 |
| 2 | BAD_LENGTH | (reserved; wrong-length writes get an ATT error instead) |
| 3 | BAD_ARGUMENT | Invalid field: tx_id 0, a reused tx_id with different content, ID 0, window outside 1..8, size out of range, a reused msg_id, … |
| 4 | UNAUTHORIZED | (reserved; non-owners get an ATT error instead) |
| 5 | BUSY | Can't do it now: pendant is recording, has a clip to upload, … |
| 6 | NO_SPACE | Playlist full (8 messages or not enough storage); HELLO queue full |
| 7 | NOT_FOUND | Unknown clip/message ID, or the object is in the wrong state |
| 8 | BAD_OFFSET | Offset odd or out of range; MSG_COMMIT before all data was acknowledged |
| 9 | CRC_MISMATCH | Size/CRC does not match the stored object |
| 10 | IO_ERROR | Flash or audio hardware error on the pendant |
| 11 | TOO_SHORT | Recording under 0.3 s (in ERROR events) |
| 12 | LOW_BATTERY | Battery critically low; recording/playback refused |
| 13 | UNSUPPORTED | Unknown or retired opcode |
| 14 | NOT_READY | Session not established (send SESSION_HELLO first) or notifications not subscribed |
| 15 | TIMEOUT | Upload stalled (in ERROR events) |
| 16 | STALE_LIST | MSG_MOVE used an outdated playlist version |

Show users readable text ("The pendant is recording, please wait"), not codes.

---

## 4. Command/response model

1. **One command in flight.** Send a CONTROL frame, then wait for the `COMMAND_RESULT` event whose `object_id` equals your `tx_id`, before sending the next command. Queue everything else.
2. **Timeout and retry.** If no result arrives within **2 s**, resend the **exact same 20 bytes with the same tx_id**, up to 3 attempts in total. If all fail, disconnect and reconnect.
3. **Idempotency.** The pendant caches its last 32 results. A repeated identical frame gets the cached result again and has no second side effect, so retries are safe. Reusing a tx_id with *different* content returns BAD_ARGUMENT. Never reuse tx_ids within a connection.
4. **tx_id scope.** Restart at 1 on every new connection. After 65535 the next tx_id is 1 (skip 0). This is safe: a value comes back only after 65 535 newer commands, long after it left the 32-entry cache. Object IDs (event_id, clip_id, msg_id, app_hello_id) are permanent and never reset.
5. **ATT success ≠ business success.** A successful GATT write only means the frame arrived. Always check `COMMAND_RESULT.status`.
6. **Follow-up events.** Many commands produce more events right after the result, for example STATUS after GET_STATUS. They arrive in order on the EVENT characteristic.
7. **Unsolicited events** (HELLO, PLAYLIST, PLAYBACK_*, …) can arrive at any time, including between a command and its result. Dispatch every event by type. Don't assume the next event is your result.

---

## 5. Connection and session lifecycle

### 5.1 Connect sequence (do this on every connection)

```
App                                                       Pendant
 |-- connect, (Android) requestMtu(247) ------------------->|
 |-- (first time) trigger bonding during pairing window ---->|  becomes owner
 |-- read INFO --------------------------------------------->|  check protocol == 2, get device_id
 |-- subscribe EVENT, then AUDIO (CCCD = notify) ----------->|
 |-- CONTROL: SESSION_HELLO(arg0=2) ------------------------->|
 |<------------------------------------ COMMAND_RESULT (OK) --|
 |<------------------------------------ STATUS ---------------|
 |<------------------------------------ HELLO × n (unacked) --|  → persist, ACK_HELLO each
 |<------------------------------------ CLIP_META (if any) ---|  → start clip download (7.2)
 |<------------------------ APP_HELLO_RESULT × n (unacked) ---|  → persist, ACK_HELLO_RESULT each
 |<--------- INBOX_ITEM × n + PLAYLIST (current playlist) ----|  → replace playlist UI
 |-- CONTROL: SET_PLAY_MODE(your setting) ------------------->|
 |-- send queued messages (7.5), queued family hello (7.4) -->|
```

Rules:
- **Both** EVENT and AUDIO must be subscribed before SESSION_HELLO; otherwise it returns NOT_READY.
- Every command except PING and SESSION_HELLO returns NOT_READY until SESSION_HELLO succeeds.
- The pendant sends no business events (anything other than COMMAND_RESULT) until the session is ready. Nothing is lost: the session snapshot above re-sends everything that is still pending.
- **Uplink first.** While the pendant has a clip to upload, it refuses new downlink messages with BUSY. Finish (or at least start) the clip download first.
- **Never trust your local state over the pendant's** after reconnecting. The elder may have pressed buttons and played messages while the phone was away.

### 5.2 While connected

- Optional: send GET_STATUS every 10–30 s to refresh battery and state on screen.
- Handle events as they arrive (section 6.2).

### 5.3 Disconnects and reconnects

- Reconnect automatically with backoff (for example 2 s, 5 s, 10 s, max 30 s).
- Abandon in-flight commands. On the new connection, run 5.1 again with tx_id starting from 1.
- Transfers resume from what was acknowledged and persisted: the clip resumes from your file size (7.2), messages resume from the pendant's RX_ACK (7.5).
- If connections drop again and again about 0.3 s after connecting, you have a stale bond. Guide the user through 10.4.

---

## 6. Message reference

Fields not listed are 0. "Result" is the `COMMAND_RESULT.status`. Byte examples are complete 20-byte frames in hex.

### 6.1 Commands (CONTROL, app → pendant)

#### Session and general

**0x01 SESSION_HELLO**: start the business session.
- `arg0` = 2 (the app's protocol version).
- Result: OK; BAD_VERSION if `arg0` ≠ 2; NOT_READY if EVENT/AUDIO are not both subscribed.
- Follow-up: the session snapshot (5.1).
- Example (tx_id 1): `02 01 01 00 00 00 00 00 02 00 00 00 00 00 00 00 00 00 00 00`

**0x02 GET_STATUS**: request a STATUS event.
- Result: OK, then one STATUS event.

**0x30 PING**: liveness check.
- `arg0` = any nonce. Works before SESSION_HELLO.
- Result: OK with `COMMAND_RESULT.arg1` = your nonce.

#### Uplink (pendant → app data)

**0x03 ACK_HELLO**: confirm you have **persisted** a HELLO.
- `object_id` = event_id, `arg0` = 0.
- Result: OK (also for repeated or unknown IDs: it is idempotent); BAD_ARGUMENT if `object_id` = 0 or `arg0` ≠ 0.
- Effect: the pendant deletes the HELLO and flashes green for 0.3 s.
- Example (tx_id 2, event 42): `02 03 02 00 2a 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`

**0x10 LIST_CLIP**: ask again for the pending clip.
- Result: OK, followed by CLIP_META if a clip is pending (nothing otherwise).

**0x11 START_UPLOAD**: start or resume the clip upload.
- `object_id` = clip_id, `arg0` = resume offset (bytes you have already persisted, even, ≤ size), `arg1` = window (1..8 packets; use 8).
- Result: OK; NOT_FOUND if this clip is not pending; BAD_OFFSET; BAD_ARGUMENT for a bad window.
- Follow-up: AUDIO notifications from `arg0` onward (flow 7.2).

**0x12 AUDIO_ACK**: acknowledge clip bytes that you have **written to durable storage**.
- `object_id` = clip_id, `arg0` = next_offset (all bytes before it are persisted).
- Result: OK (a stale or duplicate ACK is OK and ignored); NOT_READY if no upload is active; NOT_FOUND for a wrong clip; BAD_OFFSET if the offset is odd or beyond what was sent.
- Example (tx_id 3, clip 7, offset 6): `02 12 03 00 07 00 00 00 06 00 00 00 00 00 00 00 00 00 00 00`

**0x13 COMMIT_CLIP**: tell the pendant that the whole clip is received, verified and saved.
- `object_id` = clip_id, `arg0` = total bytes, `arg1` = CRC-32.
- Result: OK, then CLIP_COMMITTED (the pendant frees the clip; green flash); CRC_MISMATCH if size/CRC differ (the pendant keeps the clip; restart from offset 0); NOT_FOUND if unknown; IO_ERROR.
- A repeated COMMIT for one of the last 8 committed clips returns OK. Use this when the result of an earlier commit was lost.

**0x14 PAUSE_UPLOAD**: stop sending; the clip stays on the pendant.
- `object_id` = clip_id. Result: OK, then UPLOAD_PAUSED; NOT_FOUND.

#### Family hello

**0x21 APP_HELLO**: send a family hello to the pendant.
- `object_id` = app_hello_id (non-zero, unique, increasing; persist it first).
- Result: OK means the pendant **started showing** it. It does not mean the elder saw it.
- The pendant keeps only one pending family hello. A new one replaces the old one and restarts the timers (7.4).
- Example (tx_id 4, id 5): `02 21 04 00 05 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`

**0x22 ACK_HELLO_RESULT**: confirm you have **persisted** an APP_HELLO_RESULT.
- `object_id` = app_hello_id. Result: OK (idempotent); BAD_ARGUMENT if 0.
- Example (tx_id 8, id 5): `02 22 08 00 05 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`

#### Voice messages and playlist

**0x40 MSG_BEGIN**: start or resume downloading a message to the pendant.
- `object_id` = msg_id (non-zero; must be greater than every msg_id ever sent to this pendant), `arg0` = total bytes (even, 9 600–960 000), `arg1` = CRC-32 of the PCM, `arg2` = window (1..8; use 8).
- Result and what happens next:

| Result | Meaning | Next |
|---|---|---|
| OK, followed by RX_ACK | New message, or resume of a partial one | Send audio from `RX_ACK.arg0` (flow 7.5). The first RX_ACK can take up to ~1 s (flash erase); wait up to 10 s. |
| OK, followed by MSG_STORED | Already fully received: still in the playlist, or one of the last 8 messages that were played or deleted | Mark as delivered. Don't resend. |
| BUSY | Pendant is recording, finalizing, or has a clip to upload | Finish the uplink, retry in a few seconds |
| NO_SPACE | Playlist has 8 messages, or not enough storage | Tell the user to wait until the elder plays some messages, or delete messages |
| BAD_ARGUMENT | Bad size or window, or this msg_id was used before with a different size/CRC, or is lower than an ID already seen | Bug in ID allocation: use a new, larger ID |

- Only one message can be partially received at a time. Beginning a different msg_id discards any other unfinished message.
- Example (tx_id 5, msg 3, 32000 bytes, CRC 0x12345678, window 8): `02 40 05 00 03 00 00 00 00 7d 00 00 78 56 34 12 08 00 00 00`

**0x41 MSG_COMMIT**: finish a message after **all** bytes are acknowledged.
- `object_id` = msg_id, `arg0` = total bytes, `arg1` = CRC-32.
- The pendant reads the stored data back and checks the CRC.
- Result: OK, then MSG_STORED and a playlist push (the message is appended at the end); BAD_OFFSET if not everything is acknowledged yet; NOT_FOUND.
- CRC_MISMATCH has two causes. Either the size/CRC in this commit differ from what you sent in MSG_BEGIN (an app bug; nothing is deleted), or the stored data failed the read-back check, in which case the pendant **deleted** the corrupt copy and you restart with MSG_BEGIN (it returns RX_ACK 0).
- A repeated commit of a stored message, or of one of the last 8 deleted messages, returns OK.
- Example: `02 41 07 00 03 00 00 00 00 7d 00 00 78 56 34 12 00 00 00 00`

**0x42 MSG_ABORT**: discard a partially received message.
- `object_id` = msg_id. Result: OK; NOT_FOUND if no such partial message.

**0x43 MSG_LIST**: request the playlist.
- Result: OK, then the playlist push (INBOX_ITEM × n + PLAYLIST). You rarely need this, because the pendant pushes the playlist by itself whenever it changes.

**0x44 MSG_DELETE**: remove a message from the playlist (audio included).
- `object_id` = msg_id, or 0 to clear the whole playlist. No version needed: deleting by ID can't hit the wrong item.
- If the message is playing, the pendant stops first (PLAYBACK_FINISHED reason 4).
- Result: OK, then a playlist push; NOT_FOUND.

**0x45 SET_PLAY_MODE**: enable or disable short-press playback.
- `arg0` = 1 (on) / 0 (off). Stored on the pendant; factory default is on.
- When off, a short press only sounds a "ding". Result: OK, then a playlist push (PLAYLIST.arg0 reflects the new setting); BAD_ARGUMENT if `arg0` > 1.
- Example (on, tx_id 6): `02 45 06 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00`

**0x46 MSG_MOVE**: change the playback order.
- `object_id` = msg_id, `arg0` = target position (0 = first; values past the end mean last), `arg1` = playlist version you based this on (`PLAYLIST.object_id`).
- Result: OK, then a playlist push with version + 1; **STALE_LIST** if the playlist changed since that version (for example the elder just finished one), followed by a push of the current playlist; NOT_FOUND if the message is not in the playlist.
- Example (tx_id 9, msg 3 to first, version 12): `02 46 09 00 03 00 00 00 00 00 00 00 0c 00 00 00 00 00 00 00`

**0x20**: retired (was SET_UNREAD). Returns UNSUPPORTED. Do not use.

#### Diagnostics

**0x50 RGB_TEST**: make the central RGB light cycle through rainbow colors, for testing the LED and its color order.
- `object_id` = 0, `arg0` = 1 start / 0 stop, `arg1` = milliseconds per full color cycle (0 = default 3000; otherwise 500–60000), `arg2` = 0.
- Result: OK; BAD_ARGUMENT for any other values. No events follow.
- While on, the rainbow overrides every other RGB light effect (section 8); the red recording LED still works. It keeps running until you send stop, the pendant restarts or is factory reset. It is not saved and does not stop when you disconnect, so send stop when your test ends.
- Example (tx_id 10, start, 3000 ms): `02 50 0a 00 00 00 00 00 01 00 00 00 b8 0b 00 00 00 00 00 00`
- Example (tx_id 11, stop): `02 50 0b 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`

**0x54 READ_BATTERY**: measure the battery voltage once, right now.
- `object_id`, `arg0`..`arg2` = 0.
- Result: OK with `COMMAND_RESULT.arg1` = battery voltage in mV (calibrated); UNSUPPORTED if the pendant cannot read the battery; IO_ERROR if the reading failed or is outside 2500–4500 mV (`arg1` then holds the out-of-range reading, or 0). No events follow.
- Read-only: it does not change the pendant's battery level, the lights or any behavior. The pendant does not sample the battery on its own at present, so STATUS and HELLO still report 0 mV (unknown); use this command when you want a voltage.
- A reading taken while the pendant records, plays or receives a message is under load and reads lower. Takes about 40 ms.
- Example (tx_id 12): `02 54 0c 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`

### 6.2 Events (EVENT, pendant → app)

| Type | Name | object_id | arg0 | arg1 | When / what the app must do |
|---:|---|---|---|---|---|
| 0x80 | COMMAND_RESULT | tx_id | opcode | PING nonce; READ_BATTERY mV; else 0 | Result of your command; `status` holds the outcome |
| 0x81 | STATUS | pending clip_id or 0 | battery mV (0 = unknown) | bit field (6.3) | After GET_STATUS and at session start. Update the UI. |
| 0x82 | HELLO | event_id | pendant uptime ms (low 32 bits) | battery mV | Elder pressed button 1. **Persist** with key (device_id, event_id), then ACK_HELLO. Duplicates must not create a second notification. |
| 0x83 | RECORD_STARTED | clip_id | 16000 | 30000 (max ms) | Elder started recording. Show "recording…". Stop any downlink send. |
| 0x84 | RECORD_STOPPED | clip_id | duration ms | 0 released / 1 hit 30 s limit / 2 error | Recording ended. If OK, CLIP_META follows. |
| 0x85 | CLIP_META | clip_id | total bytes | CRC-32 | A clip is ready → flow 7.2 |
| 0x86 | UPLOAD_PAUSED | clip_id | acknowledged offset | 0 | Upload stopped (you paused it, or no progress for 5 × 2 s). Resume with START_UPLOAD later. |
| 0x87 | CLIP_COMMITTED | clip_id | total bytes | CRC-32 | Pendant freed the clip after your COMMIT |
| 0x88 | PLAYBACK_STARTED | msg_id | message length ms | playlist length (including this one) | Elder started playing a message |
| 0x89 | PLAYBACK_FINISHED | msg_id | played ms | reason (below) | Reason 0 = played completely, **deleted from the playlist**; 1 = stopped by short press (kept); 2 = interrupted by long press/recording (kept); 3 = playback error (kept); 4 = deleted by the app |
| 0x8A | RX_ACK | msg_id | next_offset persisted on the pendant | 0 | Downlink progress (flow 7.5) |
| 0x8B | MSG_STORED | msg_id | total bytes | CRC-32 | Message fully stored (after MSG_COMMIT, or on MSG_BEGIN for a known ID) |
| 0x8C | INBOX_ITEM | msg_id | total bytes | bits 0–7 state: 0 receiving / 1 queued / 2 playing; bits 8–15 position (0-based; 0xFF while receiving) | One playlist row. Collect rows until PLAYLIST arrives. |
| 0x8D | PLAYLIST | playlist version | short-press play 1/0 | number of messages in the playlist | End of a playlist push. Replace your playlist UI with the collected rows and remember the version. |
| 0x8E | APP_HELLO_RESULT | app_hello_id | 0 confirmed / 1 timed out (12 h) | seconds waited | **Persist**, then ACK_HELLO_RESULT. Duplicates are possible. |
| 0x8F | ERROR | related ID or 0 | module (below) | diagnostic (0) | Something was refused or failed; `status` holds the code. Show it or log it. |
| 0x90 | FACTORY_RESET | 0 | 0 | 0 | The elder factory reset the charm; all its data is already gone, and it disconnects and sleeps within about a second. Sent once, only if you are connected; no acknowledgement. Handle as in 2.4 item 3. |

ERROR `arg0` modules: 1 controller, 2 recorder, 3 clip store, 4 HELLO store, 5 clip upload, 6 message store, 7 message download, 8 player. Common cases:

| status / module | Meaning |
|---|---|
| BUSY / 1 | Elder tried to record but a clip is still waiting for upload |
| TOO_SHORT / 2 | Recording under 0.3 s, discarded |
| LOW_BATTERY / 1 or 8 | Recording or playback refused because the battery is critical |
| TIMEOUT / 5 | Upload stalled; UPLOAD_PAUSED was also sent |
| **BUSY / 7** | **Pendant started recording during your message download: stop sending now** (object_id = msg_id) |
| IO_ERROR / 6, 7, 8 | Flash or audio failure on the pendant |
| NO_SPACE / 4 | HELLO queue (32) full |

**Ignore unknown event types.** Future firmware may add some.

### 6.3 STATUS bit field (`arg1`)

| Bits | Meaning |
|---|---|
| 0–7 | Main state: 0 BOOT, 1 IDLE, 2 RECORDING, 3 FINALIZING, 4 CLIP_PENDING, 5 UPLOADING, 6 FAULT |
| 8–15 | Battery percent 0–100, 255 = unknown (currently always 255: not calibrated) |
| 16–17 | Battery level: 0 unknown, 1 normal, 2 low, 3 critical |
| 18 | A clip is waiting for upload |
| 19 | There are un-acknowledged HELLOs |
| 20 | A message download is in progress |
| 21 | Short-press playback enabled |
| 22 | A message is playing |
| 23 | A family hello is waiting for confirmation |
| 24–31 | Number of messages in the playlist |

Battery voltage is an estimate. Show the level (normal / low / critical), not a precise percentage.

---

## 7. Flows

### 7.1 HELLO (pendant → app)

1. Elder presses button 1. The pendant stores the HELLO (queue of up to 32), then sends HELLO when connected.
2. The app inserts (device_id, event_id) into its database in a transaction. If the row already exists, it's a duplicate: don't notify the user again.
3. **After the database commit**, send ACK_HELLO. The pendant deletes the HELLO and flashes green.
4. Until it is acknowledged, the pendant resends the oldest HELLO every 5 s, 3 times, then pauses 30 s and repeats. After a reconnect, all pending HELLOs are sent in the session snapshot.
5. HELLO `arg0` is the pendant's uptime, not a clock time. Use the phone's receive time for display.

### 7.2 Voice clip upload (pendant → app)

```
Pendant: CLIP_META(id, size, crc)
App:     open/create partial file; resume = its length if (id,size,crc) match saved metadata, else 0
App:     START_UPLOAD(id, resume, window=8)        → OK
Pendant: AUDIO(id, offset, data) × up to 8 packets beyond the last ACK
App:     every 4 packets (= ceil(window/2)): flush + fsync, then AUDIO_ACK(id, next_offset)
...      (pendant slides its window forward on every ACK)
App:     when next_offset == size: verify CRC-32 of the whole file
App:     write the WAV file (temp file + rename), then COMMIT_CLIP(id, size, crc) → OK
Pendant: CLIP_COMMITTED → clip is freed
```

Receiving rules:
- `offset == next_offset`: append and advance.
- `offset < next_offset`: duplicate. Optionally check the bytes match, then drop.
- `offset > next_offset`: a packet was lost. Drop it and **immediately** send AUDIO_ACK(next_offset). The pendant then resends from there. It also resends by itself after 2 s without progress.
- Acknowledge every `ceil(window/2)` packets, not once per full window. If you wait for a full window, the pendant sits idle and throughput drops to about one third.
- Only acknowledge bytes that are **on disk**: the pendant may free the clip after COMMIT.
- If the CRC fails: delete your partial file, send START_UPLOAD from offset 0. The pendant still has the original.
- If you lose the connection: on reconnect, CLIP_META arrives again. Resume from your file length.
- If the commit result was lost and the clip is already saved locally: just send COMMIT_CLIP again. The pendant answers from its record of recent commits.
- The pendant stores only one clip. Until you commit it, the elder cannot record another one.

### 7.3 Short-press playback and the playlist (what the pendant does)

- Short press (button 2 released within 0.6 s):
  - If playback is off: "ding", nothing plays.
  - If the playlist is empty: "ding".
  - Otherwise: play **item 1** (PLAYBACK_STARTED, then a playlist push with that item in state 2 "playing").
- Played completely: PLAYBACK_FINISHED(reason 0), the message and its audio are **deleted**, version + 1, playlist push.
- Short press during playback: **stop**; the message stays at its position (reason 1). The next short press plays it again from the start. This prevents accidental deletion.
- Long press during playback: stop (reason 2, message kept), then start recording.
- Playback error or power loss: the message is kept.
- There is no looping and no replay of deleted messages. If the elder missed something, the family must send it again.
- The pendant never deletes messages by itself. When it is full, MSG_BEGIN returns NO_SPACE.

### 7.4 Family hello (app → pendant) and its result

```
App:     persist app_hello_id (state "waiting"), APP_HELLO(id) → OK
Pendant: light breathes yellow 5 min, off 10 min, repeat (15-min cycle)
Elder:   presses button 1 while it breathes   → result CONFIRMED (no HELLO is created by this press)
  or     12 h without confirmation              → result TIMEOUT
Pendant: APP_HELLO_RESULT(id, 0|1, seconds_waited)   (stored and resent until acknowledged)
App:     persist result → ACK_HELLO_RESULT(id)
```

- During the 10-minute off phase the light is dark, so a button-1 press is a **normal HELLO**, not a confirmation.
- The pendant keeps one pending family hello. A newer APP_HELLO replaces it. A result for ID N therefore also ends every older pending family hello: mark them as superseded.
- The pending hello and its timer survive a pendant reboot (saved every minute).
- If the pendant is not connected, queue the hello locally and send only the most recent one on reconnect, and only if it is less than 10 minutes old. Mark older ones "expired". **The 10 minutes count from when the elder's phone (the app connected to the charm) received the hello**, using that phone's clock. Not from when the family member tapped the button, and not from when the server forwarded it.
- Results are resent every 5 s (3 tries, 30 s pause) and included in every session snapshot until acknowledged. Up to 4 results are stored.

### 7.5 Sending a voice message (app → pendant)

Preparation (app side):
1. Record with the phone microphone, or import audio. Convert to 16 kHz mono signed 16-bit PCM: downmix, resample, clip to range.
2. Enforce 0.3–30 s. Make sure the length is even.
3. Allocate `msg_id` and **persist it before use** (7.6). Compute the CRC-32. Store the PCM file and the metadata with state "queued".

Transfer:
```
App:     MSG_BEGIN(id, size, crc, window=8)                → OK
Pendant: RX_ACK(id, start)          (start = 0, or resume point; may take up to ~1 s)
App:     write RX_AUDIO packets from `start`, keeping at most 8 packets beyond the last RX_ACK in flight
Pendant: RX_ACK every 4 packets / on gap / 200 ms after the last packet / at the end
App:     on an advancing RX_ACK: slide the window and keep sending (don't stop and wait)
App:     on a non-advancing RX_ACK (pendant saw a gap or duplicate): resend from RX_ACK.arg0
App:     no progress for 2 s: resend from the last RX_ACK; 5 times without progress → give up (resume later)
App:     when RX_ACK.arg0 == size: MSG_COMMIT(id, size, crc)  → OK
Pendant: MSG_STORED(id, size, crc), then playlist push (message at the end)
```

- Use **write without response** for RX_AUDIO. Rely on RX_ACK for reliability and pacing, never on the write callback alone. Never write the whole file at once: the pendant buffers only 16 packets and drops the rest.
- If RECORD_STARTED or ERROR(BUSY, module 7) arrives, **stop sending immediately**. Once the clip has been uploaded, send MSG_BEGIN again with the same parameters to resume.
- After a disconnect: send MSG_BEGIN again with the same id/size/crc. RX_ACK tells you where to continue.
- If MSG_COMMIT returns CRC_MISMATCH, the pendant discarded the data: start again from MSG_BEGIN at offset 0.
- Reference implementation: `send_message()` in `tools/luckylink_app.py` (Python, bleak). It reached about 20 KB/s on the dev board.

### 7.6 Managing the playlist (app side)

- **Display**: the pendant pushes the complete playlist after SESSION_HELLO and after **every** change (new message, played, deleted, moved, play mode). Collect INBOX_ITEM rows and, when PLAYLIST arrives, **replace** your list with them and store `PLAYLIST.object_id` as the current version. Never "patch" your list locally from your own commands; wait for the push.
- **Reorder**: send MSG_MOVE(msg_id, position, current_version). On OK, a new push arrives. On STALE_LIST, a fresh push also arrives; refresh the UI and let the user try again (or reapply the intent automatically if it is still valid). For multi-step reorders, send one move at a time and use the latest version each time.
- **Reorder while playing**: allowed, and playback is not interrupted. If item 1 is playing and you move another message to position 0, the playing message shifts to position 1 (still state "playing"). When it finishes it is deleted, so the moved message plays next. If the elder stops it with a short press instead, it stays at position 1 and the moved message still plays next.
- **Delete**: MSG_DELETE(msg_id). Ask for confirmation in the UI, because the elder will never hear it.
- **Space**: storage is allocated in 64 KiB blocks (about 2.05 s of audio) per message. `capacity_bytes` / 65536 = total blocks (22 on the current hardware). A message uses `ceil(size / 65536)` blocks. Show remaining capacity and refuse to start a message that cannot fit. The pendant would answer NO_SPACE anyway.
- **History**: messages that disappear from the playlist after a PLAYBACK_FINISHED reason 0 were heard. Messages that disappear without one (for example played while the phone was away) should be shown as "played or removed".

### 7.7 Message ID allocation (msg_id, app_hello_id)

- Must be non-zero, unique per pendant, and **strictly increasing**. The pendant rejects a msg_id lower than or equal to any it has seen before (unless it is the same message).
- Persist the next ID **before** sending, so a crash or reconnect reuses the same ID for the same message, and never for a different one.
- Simple robust choice: Unix time in seconds, bumped to `last + 1` if needed (the reference client does this). Note: the dev-board serial command `tone` creates test messages with small IDs; time-based IDs stay above them.

---

## 8. Device behavior summary (for UI text and testing)

| Element | Behavior |
|---|---|
| Button 1 | Press: create a HELLO (stored, sent when connected). While the light **breathes yellow**: confirm the family hello instead. **While button 2 is held for recording: nothing** (it only starts the two-button reset timer). Holding does not repeat. |
| Button 2 | Short press (< 0.6 s): play item 1, or stop if playing, or "ding" if there is nothing to play. Long press (≥ 0.6 s): record until release (red LED on); max 30 s; under 0.3 s is discarded. |
| Pairing | Unpaired charm sleeps; any button press wakes it into a 2-minute pairing window (light blinks blue). Current firmware: also opens the window at power-on, and reopens it when it ends instead of sleeping (2.4) |
| Button 1 timing | Acts on **release** (so a two-button hold can be recognized). A two-button hold cancels both buttons' normal functions. |
| Red LED | On only while the microphone is recording |
| Status light, highest priority first | 1 error: red blinks ×3 · 2 recording: RGB off (red LED on) · 3 playing: white · 4 HELLO or clip delivered to the app: green 0.3 s · 5 nothing to play: no light, "ding" · 6 family hello waiting: yellow breathing · 7 playlist not empty: yellow blinking · 8 low battery: red breathing · 9 pairing window: blue blinking · 10 not connected: solid blue · 11 connected and idle: off |
| Storage | 32 HELLOs; 1 clip (30 s); 8 messages / ~45 s; 4 family-hello results. Everything survives power loss. |
| Recording vs. downlink | The pendant does not receive messages while recording or while a clip is pending (BUSY). |
| Factory reset | Hold both buttons 8 s (also during recording: the clip being recorded is discarded). Clears HELLOs, clip, messages, family hello and results; play mode returns to on; sends FACTORY_RESET if connected; clears the bond; then the charm sleeps. The phone must "forget" the device and pair again. |

---

## 9. Requirements for the app

**MUST**
1. Check `INFO.protocol == 2`. Identify devices by `device_id`.
2. Send SESSION_HELLO(2) on every connection after subscribing to both EVENT and AUDIO.
3. Keep one command in flight. Retry with an identical frame after 2 s, at most 3 attempts.
4. Persist HELLOs, clip data and APP_HELLO_RESULTs **before** acknowledging them. Deduplicate by ID.
5. Use non-zero, unique, increasing msg_id and app_hello_id values, persisted before use.
6. Send only 16 kHz mono 16-bit LE PCM, 0.3–30 s, even length, with a correct CRC-32.
7. Respect window ≤ 8 packets and payload ≤ the computed maximum for the current MTU.
8. Treat the pendant's pushed playlist as the truth. Always send MSG_MOVE with the latest version and handle STALE_LIST.
9. Stop downlink sending on RECORD_STARTED or ERROR(BUSY, module 7). Retry on BUSY later; never in a tight loop.
10. Ignore unknown event types and tolerate duplicate events.
11. Never call link encryption "authentication". Keep voice data out of logs and analytics.

**SHOULD**
1. Upload pending clips before sending messages.
2. Show progress for transfers and plain-language errors for every status code.
3. Reconnect automatically and resume transfers.
4. Detect stale bonds (repeated disconnects about 0.3 s after connecting) and guide the user (10.4).
5. Keep a local history: hellos received, clips, messages sent and their fate, family hellos and their results.
6. Show the battery level from STATUS, and a hint when it is low or critical.

---

## 10. Platform notes

### 10.1 General

- Serialize **all** GATT operations (writes, reads, descriptor writes) through one queue. Both mobile stacks misbehave with concurrent operations.
- Subscribe to EVENT and AUDIO one after the other. Wait for each descriptor write to complete.
- Keep received audio on disk, not in memory. A 30-second clip is 960 KB.

### 10.2 iOS (CoreBluetooth)

- Writing to the encrypted CONTROL characteristic (or reading after a failed write) makes iOS show its own **"Pair"** dialog. There is no API to start bonding directly. A practical approach: send SESSION_HELLO; if it fails with an insufficient-authentication error, iOS pairs, then retry.
- MTU is negotiated automatically. Use `maximumWriteValueLength(for: .withoutResponse)` to get the write payload size. The audio payload is `min(that, 244) − 8`, rounded down to even. Expect around 182–244.
- Write-without-response pacing: check `canSendWriteWithoutResponse` and wait for `peripheralIsReady(toSendWriteWithoutResponse:)`. RX_ACK pacing still applies on top.
- `CBPeripheral.identifier` is per-phone and can change. Map it to `device_id` after reading INFO.
- Background operation needs the `bluetooth-central` background mode. Use state restoration if you want delivery while the app is suspended. Background throughput is lower. Test with the screen locked.
- To recover from a stale bond, the user must go to Settings › Bluetooth › LuckyLink-XXXX › **Forget This Device**.

### 10.3 Android

- Android 12+: request `BLUETOOTH_SCAN` and `BLUETOOTH_CONNECT`. Older versions need location permission for scanning.
- After connecting: `requestMtu(247)` and wait for `onMtuChanged`. Optionally use `requestConnectionPriority(CONNECTION_PRIORITY_HIGH)` during transfers.
- Bonding: call `createBond()` while the pendant is in its 2-minute pairing window, or let the first encrypted write trigger it. Watch `ACTION_BOND_STATE_CHANGED`.
- RX_AUDIO: use `WRITE_TYPE_NO_RESPONSE`. Even so, wait for `onCharacteristicWrite` before the next write (Android's own flow control). `writeCharacteristic` returns false or busy while an operation is pending.
- Enable notifications with `setCharacteristicNotification` **and** by writing `0x0001` to the CCCD descriptor (`00002902-0000-1000-8000-00805f9b34fb`).
- Recover from a stale bond: call `removeBond` (hidden API) or ask the user to unpair in system settings.

### 10.4 Stale bond (both platforms)

**Symptom:** the connection drops about 0.3 s after connecting, again and again. The pendant reports disconnect reason 0x13.

**Cause:** the phone still has a bond, but the pendant does not: it was factory reset, re-flashed, or the phone tried to pair while the pendant already had another owner.

**Fix:** forget the device on the phone; if the pendant was reset, press any button to wake it into pairing; connect again within 2 minutes.

---

## 11. Testing

### 11.1 Protocol test vectors

Make your codec reproduce these exactly. They are complete 20-byte frames.

| What | Hex |
|---|---|
| SESSION_HELLO, tx 1 | `02 01 01 00 00 00 00 00 02 00 00 00 00 00 00 00 00 00 00 00` |
| HELLO event, seq 1, event 42, uptime 123456, 3800 mV | `02 82 00 00 01 00 00 00 2a 00 00 00 40 e2 01 00 d8 0e 00 00` |
| ACK_HELLO, tx 2, event 42 | `02 03 02 00 2a 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00` |
| Audio packet, id 7, offset 0, samples 0, 1000, −1000 (14 bytes) | `07 00 00 00 00 00 00 00 00 00 e8 03 18 fc` |
| AUDIO_ACK, tx 3, clip 7, next_offset 6 | `02 12 03 00 07 00 00 00 06 00 00 00 00 00 00 00 00 00 00 00` |
| APP_HELLO, tx 4, id 5 | `02 21 04 00 05 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00` |
| MSG_BEGIN, tx 5, msg 3, 32000 B, CRC 0x12345678, window 8 | `02 40 05 00 03 00 00 00 00 7d 00 00 78 56 34 12 08 00 00 00` |
| RX_ACK event, seq 7, msg 3, offset 6 | `02 8a 00 00 07 00 00 00 03 00 00 00 06 00 00 00 00 00 00 00` |
| SET_PLAY_MODE on, tx 6 | `02 45 06 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00` |
| MSG_COMMIT, tx 7, msg 3 | `02 41 07 00 03 00 00 00 00 7d 00 00 78 56 34 12 00 00 00 00` |
| PLAYBACK_STARTED, seq 8, msg 3, 1000 ms, list 1 | `02 88 00 00 08 00 00 00 03 00 00 00 e8 03 00 00 01 00 00 00` |
| ACK_HELLO_RESULT, tx 8, id 5 | `02 22 08 00 05 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00` |
| APP_HELLO_RESULT, seq 9, id 5, confirmed, 120 s | `02 8e 00 00 09 00 00 00 05 00 00 00 00 00 00 00 78 00 00 00` |
| MSG_MOVE, tx 9, msg 3 → position 0, version 12 | `02 46 09 00 03 00 00 00 00 00 00 00 0c 00 00 00 00 00 00 00` |
| RGB_TEST, tx 10, start, 3000 ms per cycle | `02 50 0a 00 00 00 00 00 01 00 00 00 b8 0b 00 00 00 00 00 00` |
| RGB_TEST, tx 11, stop | `02 50 0b 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00` |
| READ_BATTERY, tx 12 | `02 54 0c 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00` |
| CRC-32 of ASCII "123456789" | `0xCBF43926` |

### 11.2 Testing with the pendant

- **Reference client:** `tools/luckylink_app.py` (Python 3 + bleak) implements every flow in this guide. Run it to see the expected behavior, or capture its traffic as a reference: `--app-hello`, `--send file.wav`, `--send-tone 3000`, `--send-list send/messages.json`, `--move ID POS`, `--delete ID`, `--clear-list`, `--play-mode on|off`, `--battery`, `--drop-every N` (fault injection).
- **Test audio:** `send/` contains six WAV files and `messages.json`.
- **Debug console** (the pendant's Type-C port, native USB; open it with `idf.py -p COMx monitor --no-reset`, because a plain monitor resets the chip). **Off in shipping firmware** (`BOARD_DEBUG_CONSOLE = 0`); build with 1 to use it. It simulates the elder without touching the buttons:

| Command | Effect |
|---|---|
| `hello` | Button 1 press |
| `short` | Button 2 short press |
| `rec 3000` | Record for 3 s |
| `factory` | Hold both buttons for 8 s (factory reset, then deep sleep) |
| `quiet` | Hold both buttons 5.5 s, then release (quiet mode) |
| `tone 2000` | Add a 2 s test message to the playlist |
| `inbox` | Print the playlist |
| `fh 300` | Move the family-hello timer forward 300 s (`fh 43200` triggers the 12 h timeout) |
| `status` | Print the state |
| `reset` | Factory reset (directly), then restart |
| `ship` | Factory reset, then deep sleep (same as both buttons 8 s) |

- **Buttons:** button 1 = SW5, button 2 = SW4. Both buttons 5 s then release = quiet mode (any button restores it); both buttons 8 s = factory reset, then deep sleep (any button wakes it with a wake chime, into pairing). An unpaired pendant also opens its 2-minute pairing window at power-on and reopens it whenever it ends. The BOOT button (SW1) has no pairing function.
- **Demo walkthrough:** the README's "演示步骤" section (Chinese) lists the end-to-end cases.

### 11.3 App acceptance checklist

- [ ] Onboarding works within the 2-minute window after a button press; a second phone cannot take over a paired charm; reconnect needs no button; stale-bond hint shown after a factory reset.
- [ ] 100 button-1 presses → exactly 100 HELLOs in the app; none lost across disconnects; no duplicate notifications.
- [ ] Clip upload at MTU 23 and 247; resume after killing the app mid-transfer; CRC verified; WAV plays.
- [ ] Family hello: confirmed result arrives (also when confirmed offline); timeout result after `fh 43200`; ACK stops the retries.
- [ ] Message download resumes after a disconnect and after a pendant reboot; BUSY while recording handled; NO_SPACE handled.
- [ ] Playlist UI always matches the pendant: after playback on the pendant, offline playback, reorder, STALE_LIST, delete.
- [ ] Play mode toggle works; a short press only "dings" when off.
- [ ] Works with the screen locked or the app in the background, as far as the platform allows (record the observed behavior).

---

## Appendix A: constants

| Constant | Value |
|---|---|
| Protocol version | 2 |
| Frame length | 20 bytes |
| Audio header | 8 bytes |
| Max notify / write payload used | 244 bytes (audio data ≤ 236) |
| Audio format | 16 kHz, mono, PCM16 LE, 32 000 B/s |
| Audio length | 9 600 – 960 000 bytes (0.3 – 30 s) |
| Transfer window | 1–8 packets (use 8) |
| Device ACK interval | every ceil(window/2) packets; also on gap, completion, 200 ms idle |
| Command timeout / attempts | 2 s / 3 |
| Upload stall timeout | 2 s per attempt, 5 attempts |
| Result cache | last 32 tx_ids per connection |
| HELLO retry | every 5 s × 3, then 30 s pause |
| Unauthorized connection timeout | 30 s |
| Pairing window | 120 s, single shot, opened by waking an unpaired charm with any button |
| Factory reset | both buttons held 8 s, then deep sleep |
| Quiet mode | both buttons held 5 s, released before 8 s; any button restores |
| Long-press threshold | 600 ms |
| Family hello cycle | 5 min breathing + 10 min off; timeout 12 h |
| Playlist | ≤ 8 messages, 22 × 64 KiB blocks (1 441 792 bytes) |
| Storage on pendant | 32 HELLOs, 1 clip, 4 family-hello results; remembers the last 8 committed clips and the last 8 deleted messages (for idempotent retries) |

## Appendix B: changes from earlier drafts

If you started from an earlier internal draft, note what changed on 2026-11-16/17:
- Protocol version 2 only (frame byte 0 = 2; version 1 is not supported).
- Button 2: short press plays or stops, long press records. Button 1 also confirms family hellos.
- 2026-11-21: pairing life cycle (unpaired sleep → 2-minute pairing on button wake → paired; both buttons 8 s = factory reset). The 5-second BOOT hold and owner replacement are gone. Button 1 now acts on release.
- Added APP_HELLO_RESULT (0x8E) and ACK_HELLO_RESULT (0x22).
- 2026-11-27: diagnostic command RGB_TEST (0x50), rainbow cycling of the RGB light for testing.
- 2026-12-11: diagnostic command READ_BATTERY (0x54), on-demand battery voltage in `COMMAND_RESULT.arg1`.
- 2026-12-11: factory reset (both buttons 8 s, TEST_MODE arg0=2) ends in deep sleep; a button wake plays a wake chime. Quiet mode (both buttons 5 s) stays. An unpaired charm reopens its pairing window when it ends. Shipping firmware has the debug console off; the pairing QR code is generated from the BLE `device_id`.
- 2026-11-25: event FACTORY_RESET (0x90); scan-response manufacturer data with a paired flag; button 1 does nothing while recording, and the two-button reset during recording discards the clip; tx_id wraps from 65535 to 1; MSG_MOVE during playback keeps playing; the family-hello 10-minute limit counts from when the elder's phone received it.
- Playlist model: SET_UNREAD (0x20) retired. Event 0x8D is now **PLAYLIST** (`object_id` = version). INBOX_ITEM carries state + position. Added MSG_MOVE (0x46) and status 16 STALE_LIST. Messages are deleted only after complete playback. The pendant pushes the playlist on every change.
