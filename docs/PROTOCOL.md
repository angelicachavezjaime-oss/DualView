# DualView protocol, version 1

One TCP connection. The 3DS listens on port 5050 and the sender connects. All numbers are little-endian. `core/dv_core.h` is the reference.

## Header (20 bytes)

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Magic: ASCII `DVV1` |
| 4 | 1 | Version: 1 |
| 5 | 1 | Message type |
| 6 | 2 | Flags: bit 0 = encrypted, bit 1 = reply (PING) |
| 8 | 4 | Sequence number: starts at 0 in each direction and rises by exactly 1 |
| 12 | 4 | Timestamp: sender's clock in ms |
| 16 | 4 | Payload length, including the 16-byte tag when encrypted |

The receiver closes the connection if the magic, version, type, sequence or encrypted flag is wrong, or a payload is too long. The limit is 160 KB for FRAME 512 bytes for AUDIO and 256 bytes for everything else.

## Messages

| Type | Name | Direction | Payload |
|---|---|---|---|
| 1 | HELLO | both | Sender, 100 bytes: auth mode, purpose, resume, reserved, client ID (16), name (32), public share (32), nonce (16). 3DS, 84 bytes: status, model, retry seconds (2), name (32), public share (32), nonce (16) |
| 2 | AUTH | to 3DS | Proof (32) |
| 3 | AUTH_RESULT | to sender | Status, tries left, retry seconds (2), then the 3DS's proof or the pairing key (32) |
| 4 | CONFIG | to sender | Model, preset, maximum fps, abilities (bit 0 = plays AUDIO) |
| 5 | FRAME | to 3DS | Metadata (28), then a baseline 4:2:0 JPEG |
| 6 | ACK | to sender | Frame ID (4), frame timestamp (4), decode ms (2), shown (2) |
| 7 | VIEW_CHANGE | to sender | Mode, preset, zoom x256 (2), centre x (2), centre y (2) |
| 8 | PAUSE | both | 1 = paused, 0 = running |
| 9 | PING | both | Clock (4). The reply repeats it. Sent every second as the heartbeat |
| 10 | DISCONNECT | both | Reason |
| 11 | AUDIO | to 3DS | Microphone, 40 ms: starting sample (2), step index (1), reserved (1), 640 samples of 4-bit IMA ADPCM at 16 kHz mono (320) |

Frame metadata: ID (4), source width and height, crop x, y, width and height, encoded width and height (2 each), mode, minimap flag, quality, fps limit (1 each), last measured delay in ms (2), reserved (2).

VIEW_CHANGE sends the centre and zoom, not pixel edges. Both ends turn them into a crop with the same function, `dv_view_compute`, so rotating the phone needs no round trip.

AUDIO is only sent to a 3DS that says it can play it, so older versions keep working. At most 200 ms waits on either side, and older sound is dropped.

## From a web page

Browsers can't open plain sockets, so the 3DS also listens for HTTP on port 5051. The page POSTs the same protocol bytes to `/t/<16 hex digits>`, one request at a time. Each reply is one byte (0 = open, 1 = closed, 2 = busy) and then whatever the 3DS has to send. `GET /` says whether DualView is there.

## Pairing and encryption

1. Both sides hash a shared secret into a point on Curve25519. The secret is the 6-digit code, or a saved 32-byte key for a paired device.
2. They run a Diffie-Hellman exchange from that point. This is the CPace construction. A recorded exchange can't be used to test guesses, and someone in the middle gets one guess per connection.
3. The session keys come from the shared result and both HELLO messages. The sender proves it has the key first, then the 3DS does.
4. Everything afterwards is encrypted with XChaCha20-Poly1305, with a key per direction and the sequence number as the nonce.

Five wrong codes in a row lock code pairing for 60 seconds and create a new code. The primitives come from Monocypher. How they are combined here has not been audited.

There are two purposes. **Pair** saves a key and closes the connection, with the correct code as consent. **Stream** needs someone to press A on the 3DS every time. The only exception is a device resuming within 30 seconds of a dropped connection.

## Flow control

- At most 2 frames may be waiting for an ACK. The sender keeps one pending screen image, and a newer one replaces it.
- If the average ACK time is over 150 ms, quality falls in steps to 20 below the preset, and only then the frame rate falls, down to 8. Under 100 ms, the frame rate recovers first, then quality.
- Unchanged pictures are not sent. After a picture has been still for 400 ms, it is sent once more at full quality if it had been reduced.
- While the view is cropped, a small picture for the map is sent when the screen changes, at most every 2 seconds.
- With nothing received for 4 seconds, the connection counts as lost. The sender retries every second for 30 seconds.
