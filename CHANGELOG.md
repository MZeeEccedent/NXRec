# Changelog

## 0.7.3
- HUD: removed "Capsule in video". The capsule is never recorded, as recordings with it came out green or stuck
- HUD: the idle capsule reads "REC" again
- Gallery: smoother 60 fps playback (decoder threads spread over the cores, lighter decoding for 60 fps)
- Gallery: a note before playing a 60 fps video, and a 30/60fps label in the grid and list

## 0.7.2
- HUD: while recording with the capsule shown in the video, every shape shows only the numbers; the buttons come back when recording stops or when the option is off. A tap opens the menu

## 0.7.1
- Removed the "trim first 0.5 s" option of 0.7.0: recordings with the capsule came out all green
- HUD: the idle capsule reads 00:00 again, as in 0.6.3

## 0.7.0
- Gallery rebuilt in the style of the console's Album: videos and photos together
- Grid, folder (by game or month) and list views; filter by type, game or month
- Full screen viewer with a bottom button bar and a side menu
- New clip editor with a picture timeline and two handles, by touch or buttons
- Delete several files at once, with the freed space shown; send photos to the phone too
- Settings show only what matters where you are

## 0.6.3
- HUD: the idle capsule reads 00:00 instead of "REC", so "REC" no longer appears at the start of a video

## 0.6.2
- Record keys now start a recording only while the HUD is on screen (can be turned off in More > Extras)
- HUD: the capsule switches to 00:00 much sooner after pressing the keys
- HUD: the instruction card keeps one size while you resize the capsule
- Gallery: the console can sleep again while a video is paused or finished

## 0.6.1
- HUD: fixed the capsule flashing while recording
- HUD: fixed "Custom" position showing only a dark screen (the dimming is removed)
- HUD: the red recording dot no longer fades with the capsule
- Gallery: saving a photo is faster and no longer freezes the player

## 0.6.0
- Gallery: cut a part of a video and save it as a new one (no re-encoding, within 1 s)
- Gallery: send up to 10 videos with one QR code; faster transfer settings
- Gallery: lock videos, storage info, 0.5x / 2x playback, save a photo from a video
- HUD: move, resize and restyle the capsule
- HUD: optional vibration and fading capsule; choose how much SD space to keep free

## 0.5.0
- New download page on the phone: thumbnail, video preview, date, length and size
- Gallery: text and numbers are centered in buttons, labels and the player
- HUD: language is picked from a list

## 0.4.9
- New Video menu: 30 or 60 fps (experimental), standard or high bit rate; applies after a reboot
- Capsule size now has ten levels, from smaller to larger than before
- Idle capsule text is centered
- Player title shows the game name, date and time
- Larger video buffer and more patience with a slow SD card

## 0.4.8
- Video file names now include the game name, date, time and title ID
- Send to phone as MP4, converted on the fly (no extra copy on the SD card)
- Optional "Delete after sending" (off by default)
- Gallery: simpler side settings with pop-up lists, smaller footer and text
- Gallery: month view is now a list like the game list; ZL/ZR month switching removed
- HUD: themes (follow Ultrahand, dark, OLED black, light) and sliders for opacity and capsule size
- HUD: many more key combos, separate record and pause lists, choices shown in a list
- HUD: capsule shapes (capsule, square, time only); close button removed from the capsule
- HUD: "In video" simplified to show the capsule in recordings or not
- Fixed the HUD menu shrinking together with the capsule

## 0.4.7
- HUD menu redesigned as cards, semi-transparent and aligned with Ultrahand
- Bigger round capsule buttons, blinking red dot while recording, yellow timer when paused
- Separate transparency settings for the menu and the capsule
- Gallery: dark, light and OLED black themes, accent colors, settings panel from the side
- Gallery: one view button for month, game or all
- Player: tap or A shows/hides the controls without pausing; pause with X or the center button

## 0.4.6
- Gallery: "By game" now opens a list of games to choose from
- Capsule shows REC when there is no time limit, then 00:00 as soon as recording is started

## 0.4.5
- Gallery: view by game, newest/oldest order, grid sizes listed small to large
- Record and pause keys are chosen as one pair
- More split choices: 30 s, 1, 5, 10, 15 and 30 min
- Option to show NXRec in the recorded video

## 0.4.4
- Bigger capsule that widens with long times; SD warning only below 1 GB
- Recordings are saved in month folders; older files still show
- Gallery: grid size, monthly view and settings menu
- Added ZL+ZR+Down and arrow symbols for key names
- Fixed the status sometimes staying on "recording" after stop

## 0.4.3
- Hold-button choices, English and Indonesian languages
- Gallery grid with thumbnails and send to phone by QR code
- Timer blinks while paused

## 0.4 - 0.4.2
- Pause, selectable keys, side panel and recording list
- First version of the gallery app, with a playback fix
- Panel restyled to match other overlays

## 0.3
- Seekable MKV files, AAC audio and file splitting
- Overlay menu and semi-transparent capsule

## 0.1 - 0.2
- First standalone recorder with an on-screen HUD
