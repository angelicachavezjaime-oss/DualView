# Building

| Folder | Contents |
|---|---|
| `core/` | Protocol, encryption, scaling, JPEG encoding, sender and viewer logic in C. Shared by everything |
| `3ds/` | 3DS app |
| `ios/` | SwiftUI app and broadcast extension |
| `tools/` | Tests and the computer test sender |

`.github/workflows/build.yml` builds and tests all of it.

## 3DS

Install [devkitPro](https://devkitpro.org/wiki/Getting_Started), then:

```
dkp-pacman -S 3ds-dev 3ds-libjpeg-turbo
make -C 3ds
```

[makerom](https://github.com/3DSGuy/Project_CTR) and [bannertool](https://github.com/carstene1ns/3ds-bannertool) must be on your PATH.

The included `.cia` was not made with the official devkitARM release, which could not be downloaded where it was built. It was made with GCC 13.2 plus devkitPro's own C library patches, link scripts, libctru, citro3d and citro2d source. The workflow uses the official toolchain, so its `.cia` is the better one to keep.

## iOS

`ios/build-ipa.sh` generates the Xcode project, builds without a developer account and adds an ad-hoc signature. That signature carries the App Group request, which sideloading tools read before they sign the app again.

To run from Xcode instead, run `xcodegen generate` in `ios/`, open the project and pick your team for both targets.

## Tests

```
make -C tools test     # needs libjpeg headers
```
