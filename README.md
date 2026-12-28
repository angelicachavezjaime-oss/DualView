# DualView

Shows a live iPhone or iPad screen on a Nintendo 3DS over your own Wi-Fi. The 3DS only views. It cannot control the phone.

| Part | File | State |
|---|---|---|
| 3DS viewer | `3ds/DualView.cia` | Built and tested in an emulator. Pairs on a real 3DS. **Streaming not confirmed there yet.** |
| iPhone and iPad sender | `DualView.ipa` | Built by GitHub's Macs with Xcode 16.4 (below). Installs and pairs on a real iPad. **Streaming not confirmed there yet.** |
| Computer test sender | `tools/dualview-send` | Built and tested on Linux. |

See [docs/TESTING.md](docs/TESTING.md) for what was measured and what still needs hardware.

## 1. Install on the 3DS

You need a 3DS, 2DS or New 3DS running Luma3DS, and FBI.

1. Copy `3ds/DualView.cia` to the SD card.
2. In FBI, open `SD`, pick the file and choose **Install CIA**.
3. Join the same Wi-Fi network as your phone. The 3DS only supports 2.4 GHz networks.

## 2. Test the 3DS before touching the phone

On a Mac or Linux computer:

```
cd tools
make dualview-send
./dualview-send --host 192.168.1.20 --code 123456
```

Use the address and code from the 3DS, then press A on it. You should see an animated test page, with red in the top left corner and green in the top right. Add `--image picture.ppm` to send a still picture instead.

## 3. Get the .ipa

An `.ipa` can only be compiled on a Mac.

- **No Mac:** put this folder in a GitHub repository. Open the **Actions** tab, choose **Build DualView**, wait for it to finish and download `DualView-ipa`.
- **Mac with Xcode 15 or newer:** run `brew install xcodegen`, then `./ios/build-ipa.sh`.

## 4. Install on the iPhone or iPad (iOS 16 or newer)

Open `DualView.ipa` in AltStore, SideStore, Sideloadly or E-Sign. If it offers to remove app extensions, **keep them**. The extension is what captures the screen.

With a free Apple ID:

- The app stops opening after 7 days until you refresh it.
- You can have 3 sideloaded apps active at once.
- You can register 10 App IDs a week. DualView uses 2, one for the app and one for the extension.
- The app and extension normally share your pairing through an App Group. Some installers, such as E-Sign, remove it. DualView then hands the pairing over inside the device while the app is open, so stay in DualView until the 3DS asks for approval.

## 5. Use it

1. Open DualView on the 3DS.
2. On the phone, tap **Scan the code on the 3DS**. Allow the camera and Local Network.
3. Tap **Start sharing**, choose DualView and start the broadcast.
4. Press **A** on the 3DS to allow it. This is asked every time.

| 3DS control | What it does |
|---|---|
| A | Next view: Fit, Fill, Zoom, Sideways |
| Circle Pad | Move around (Fill and Zoom) |
| L / R | Zoom out / in, 1x to 4x |
| Touch the small map | Jump there, or drag to move |
| B | Reset the view |
| X | Freeze |
| Y | Picture quality: Smooth, Balanced, Sharp |
| SELECT | Show numbers |
| D-pad down | Mute the microphone sound |
| START | Stop. On the pairing screen, hold it to close the app |

**Sideways:** turn the console a quarter turn counterclockwise, so the top screen is on the left. A tall phone screen then fills both screens, upper half on the left.

## Microphone

Off by default. Turn on **Send microphone** in the phone app, tap **Start sharing**, then tap the microphone on the broadcast screen so it is on. The 3DS shows **Mic on** and plays your voice. Sound from apps is not sent.

The 3DS needs a DSP firmware dump to play sound. If its pairing screen says it was not found, press L + Down + SELECT for the Luma3DS menu, open **Miscellaneous options**, choose **Dump DSP firmware**, and reopen DualView.

## From a computer, with the website

The `web/` folder is a website that shows a computer window on the 3DS. It needs Chrome or Edge on a computer and DualView 1.2.0 or newer on the 3DS. Phones and tablets can't use it, because their browsers don't let websites see the screen.

It is published at https://angelicachavezjaime-oss.github.io/DualView/ and updates when `web/public` changes on `main`.

To put it on Vercel instead, import this repository, set **Root Directory** to `web`, and deploy. There is nothing to build. The picture goes from the browser straight to the 3DS (port 5051) with the same pairing and encryption as the app. The web host only serves the page.

## If something goes wrong

| Problem | Try |
|---|---|
| The phone can't find the 3DS | Check the address, use the same network and avoid guest Wi-Fi. In iOS Settings > Privacy & Security > Local Network, turn DualView on. |
| The picture is upside down when the phone is sideways | Turn on **Flip landscape** in the phone app, then start sharing again. |
| A video app shows black | It is copy-protected. DualView can't show it. |
| Slow or blocky | Press Y for Smooth, move closer to the router, and use Fit instead of Zoom. |
| Wrong code five times | Wait a minute and use the new code. |

## Privacy

Everything stays on your local network: no accounts, servers, analytics or recording. The stream is encrypted, and a guessed code gets one try per connection. The pairing method follows a published design but has not been independently audited, so use a network you trust.

While you share, everything on the phone's screen is shown, including notifications. iOS shows its recording indicator the whole time.

The 3DS saves the names and keys of up to 8 paired devices on the SD card in plain form. Press X on the pairing screen to erase them. If numbers are showing when a session ends, one line of speed figures is added to `/3ds/DualView/performance.csv`.

## More

[Building](docs/BUILDING.md) · [Protocol](docs/PROTOCOL.md) · [Testing](docs/TESTING.md) · [Third-party code](docs/THIRD-PARTY.md)
