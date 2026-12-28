# Testing

The apps install on a real 3DS and iPad (through E-Sign), and pairing works between them. Streaming has not been confirmed on real devices yet. The numbers below come from the Azahar emulator, with the computer test sender on the same machine. An emulator's CPU, GPU and network speed are nothing like a real 3DS, so **they do not show whether the speed goals are met**.

## Done without hardware

| Test | Result |
|---|---|
| Core tests: colour, rotation, crops, JPEG, rate control, pairing, lockout, malformed data, reconnect | About 700 checks, all pass |
| Same tests with memory-error checking | Pass. One timing check failed once while the machine was overloaded, then passed 5 runs in a row |
| 3DS program taken from the `.cia` and run in the emulator | Pairing, approval, denial, all views, all controls, freeze, lockout, rotation, reconnect and errors work |
| QR code | Read back correctly from a screenshot |
| 30-minute stream, original 3DS mode | 37,141 frames with no crash or disconnect. 20.8 fps average with a 24 fps source |
| App memory on the 3DS side | Same to the byte after a 15-second and a 150-second session |
| Swift pairing and streaming code | Compiled on Linux and run against the 3DS app |
| Other Swift code (screens, camera, ReplayKit) | Compiles with Xcode 16.4. Not yet run on a device |
| Website in Chrome 159, against the 3DS app in the emulator | Pairing, wrong code, streaming, a hidden tab, zoom, stop and reconnecting to a saved 3DS work |

## Your performance goals

| Goal | Status |
|---|---|
| Original 3DS, 12+ fps | Needs hardware |
| New 3DS, 24+ fps | Needs hardware |
| Under 200 ms delay on 2.4 GHz Wi-Fi | Needs hardware |
| 30 minutes with no crash or memory growth | Passed in the emulator. Needs hardware |
| Extension under 50 MB | Needs hardware. The test sender used 25 MB in total, including its fake phone screen |

## Hardware checklist

Go in order and stop at the first failure. For speed, press SELECT to show numbers before you start timing. A line is saved to `/3ds/DualView/performance.csv` when the session ends.

**Stage 1 and 2: 3DS and a computer**
- [ ] The CIA installs, opens and shows an address
- [ ] `dualview-send --image` shows a still picture the right way up
- [ ] The animated page runs for 30 minutes. Record fps and delay
- [ ] HOME and back. The stream pauses or reconnects
- [ ] Close the lid for 10 seconds, then open it. It reconnects
- [ ] Turn off the router for 10 seconds. It reconnects
- [ ] Repeat on an original 3DS and a New 3DS if you have both

**Stage 3: iPhone or iPad**
- [ ] The app installs with a free Apple ID, and there is no App Group warning
- [ ] iOS asks about Local Network, and pairing succeeds
- [ ] Start sharing opens the system sheet with DualView selected
- [ ] The picture continues in other apps
- [ ] Turn the phone both ways. If it is upside down, use Flip landscape and please note it: Apple's orientation values are the least certain part
- [ ] Lock the phone, take a call, then unlock
- [ ] 30 minutes of streaming

**Stage 4: controls**
- [ ] Zoomed text turns sharp within a moment
- [ ] Sideways reads correctly with the top screen on the left
