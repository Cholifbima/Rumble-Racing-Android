# Playing

## Install

1. Download the APK from [Releases](../../../releases) and open it on the phone. Android asks you to allow installing from that source.
2. Start the game once. It creates its folder and says that the data is missing.
3. Connect the phone to a computer with USB and choose file transfer. Copy the `.bin` or `.iso` of your own disc to `Android/data/com.rumble.port/files`.
4. Keep the game open, or start it again. It unpacks the data once (about 500 MB). Afterwards you can delete the image.

Only the USA release (SLUS-20174) works. Compressed images (`.chd`, `.cso`) do not: convert them first. File managers on the phone usually cannot see `Android/data`, hence the computer. With adb: `adb push game.bin /sdcard/Android/data/com.rumble.port/files/`.

**Uninstalling deletes your saves.** They are in `files/saves`; copy that folder first.

## Controls

| Control | What it does |
|---|---|
| Arrows, or drag on the left half | Steer |
| Gas | Hold. Slide up to lock it, tap to release |
| Skill pictures | Tap to use. Slide down to throw behind, sideways to cancel |
| Pad that appears in the air | Stunts: sideways rolls, up and down flips |
| Drag on an empty part of the right | Look around |

**Gyro steering:** Settings, tab *Game*. Turn the phone like a wheel; level is straight ahead. A finger or a gamepad stick takes over while it steers.

**Gamepad:** connect it and press a button. Buttons are changed in the pause menu under *Gamepad*; calibration is there for unusual pads.

**Layout:** pause menu, *Edit Layout*.

## Running badly?

In Settings choose a lower preset, then a lower resolution, then 30 fps. A hot phone slows down by itself.

## Reporting a bug

Turn on *Bug reports* (Settings, tab *Game*). A small button appears at the top. It takes a picture, lets you write what happened, and sends the two with a log. [What is sent](../PRIVACY.md). You can also open an issue here.

## Saves

Progress is saved by itself. *Load and Save* in the main menu has slots. A PS2 save (`.psu` or `.zip`) put in `files/saves` is imported.
