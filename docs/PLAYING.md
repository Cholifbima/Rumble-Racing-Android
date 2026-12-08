# Playing

## Install

1. Download the APK from [Releases](../../../releases) and open it on the phone. Android asks you to allow installing from that source.
2. Start the game. It asks for "All files access", so that its folder `RumbleRacing` sits in the phone's storage where file managers see it. You may say no: the files then stay in `Android/data/com.rumble.port/files`, which needs a computer to reach.
3. Put the `.bin` or `.iso` of your own disc in `RumbleRacing` or `Download`, and choose it on the game's screen.
4. Choose **Compressed** (about 310 MB, a few minutes) or **Plain** (about 520 MB, faster). The game asks afterwards whether to delete the image.

Only the USA release (SLUS-20174) works. Compressed images (`.chd`, `.cso`) do not: convert them first. With adb: `adb push game.bin /sdcard/Download/`.

Saves are in `RumbleRacing/saves`. If you kept the hidden folder, uninstalling deletes them: copy `files/saves` first.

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
