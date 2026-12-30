# NXRec

Long gameplay recording for Nintendo Switch on Atmosphère. No PC, no capture card, no 30-second limit.

NXRec records straight to the microSD card, shows a small on-screen timer capsule so you always know it is running, and ships with a gallery app to watch, manage and share your videos on the console.

> Record keys start a recording only while the NXRec HUD is on screen. Turn this off in More > Extras.

## Features

**Recorder (sysmodule)**
- 720p H.264 video (30 fps, or experimental 60 fps) with AAC game audio, saved as MKV
- Standard or high video bit rate
- File names with game name, date, time and title ID
- Timer limit from 30 seconds to 1 hour, or unlimited
- File split from 30 seconds to 30 minutes, plus automatic split below the FAT32 4 GB limit
- Pause and resume
- Stops by itself when free space drops under the chosen limit (500 MB, 1 GB or 2 GB) or nothing new arrives for 2 minutes
- Recordings are sorted into month folders

**HUD overlay (Tesla / Ultrahand)**
- Movable capsule with touch start, stop and pause; three shapes and ten sizes
- Separate record and pause key combos, including hold-to-trigger choices
- Choose whether the capsule appears in the video
- Themes: follow Ultrahand, dark, OLED black or light
- Adjustable opacity for the menu and the capsule
- Place, resize and restyle the capsule with the sticks
- Optional vibration, and a capsule that fades while recording
- English and Indonesian

**Gallery (homebrew app)**
- Videos and photos together, as a grid, as folders (by game or month) or as a list
- Filter by type, game or month; newest or oldest first
- Full screen viewer with a button bar and a side menu (send, cut, photo, speed, lock, info, delete)
- Cut a clip on a picture timeline, without re-encoding
- Delete or send several files at once; the delete screen shows the space you get back
- Send up to 10 videos or photos to your phone over Wi-Fi with one QR code, optionally deleting them after sending
- Dark, light and OLED black themes with three accent colors; touch and buttons

## Requirements
- Nintendo Switch running Atmosphère (developed on firmware 23.0.1, Atmosphère 1.12.3)
- Ultrahand Overlay or Tesla Menu, with nx-ovlloader

## Install
1. Download the latest release.
2. Copy the `atmosphere` and `switch` folders to the root of your microSD card.
3. Reboot the console.

## Controls
| Action | Default |
| --- | --- |
| Start / stop recording | L + R + Up, or tap the capsule |
| Pause / resume | L + R + Down, or tap the capsule |
| Open / close the NXRec menu | L + R + Left |
| Close the overlay | Press both sticks (L3 + R3) |

Recordings are saved to `videos/NXRec/YYYY-MM/`. Closing the overlay does not stop a recording.

Some key combos may clash with a game or another overlay; the menu notes this. Delete after sending cannot be undone, so check that your phone really saved the video before relying on it.

## Known limitations
- Output comes from the console's own recorder: 720p.
- 60 fps and the high bit rate change the console's system settings (`atmosphere/config/system_settings.ini`), need a reboot and also affect Capture button clips. Heavy games may slow down. NXRec changes only its own three lines and keeps the original file in `config/nxrec/`. If the console does not start after a change, put that file back with a PC.
- Ultrahand menus can appear in the video.
- Some games block video capture and cannot be recorded.
- Only one program can use the recorder service at a time, so do not run NXRec together with SwitchStudio, SysDVR or similar tools.
- Some game names may show as an ID in the gallery. Recordings made before v0.4.5 have no game information.

## Optional: record games that block capture
Some games disable video recording. You can try [dvr-patches](https://github.com/exelix11/dvr-patches/releases) by exelix11:

1. Download the release that matches your firmware.
2. Merge it into `/atmosphere/exefs_patches/` on the SD card.
3. Reboot.

It is experimental and third-party: it may not work with every game, and may cause crashes or lower performance. Use at your own risk.

## Building
With devkitPro (devkitA64, libnx, SDL2, SDL2_ttf and FFmpeg portlibs):

```
make
```

The result is in `dist/`. GitHub Actions can also build it (see `.github/workflows`).

## Credits
- [SwitchStudio](https://github.com/angekko/SwitchStudio) by angekko: the recording core NXRec is derived from, and the names of the video settings
- [libtesla](https://github.com/WerWolv/libtesla) by WerWolv
- [vo-aacenc](https://github.com/mstorsjo/vo-aacenc) by VisualOn (Apache 2.0)
- [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki (MIT)
- [stb_truetype](https://github.com/nothings/stb) by Sean Barrett

## License
GPL-3.0. See [LICENSE](LICENSE).

## Disclaimer
Homebrew for consoles you own. Not affiliated with Nintendo. Use at your own risk; modded consoles can be banned from online services.

Made by MZee.
