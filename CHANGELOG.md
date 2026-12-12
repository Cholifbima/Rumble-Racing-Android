# Changelog

## 1.0.2

- **Updates from inside the game:** when a newer version is out, press *Update*: the game downloads it with a percentage, checks it (SHA-256 and signing key) and hands it to Android's installer, which asks you. Versions 1.0 and 1.0.1 open this page instead, one last time

Tested on the development phone (moto g57 power): a build that took itself for 1.0 downloaded the public 1.0.1 from here and Android installed it over the game, saves unchanged; 1.0.2 refused the older file and offered this page.

## 1.0.1

- Crash on the very first screen on some phones (setup font, reports #233, #234, #235, #255): fixed
- A race that turned black for good while the buttons and the timer went on (#260): fixed. A damaged 3D list now costs one frame instead of the whole picture
- A race that froze for good after many power-ups (#275, #276): fixed
- The GPU test note that could not be closed (#263): fixed
- The storage permission step on Android 10: fixed. The app can also be installed on Android 8 and 9 now
- **Auto quality** (on by default, was Auto resolution): after a race the processor could not keep up with, world detail goes down too, with a note (#288)
- **45 FPS** option
- Pick your disc image and import saves with the phone's file manager
- New save slots can start from the beginning, or copy your progress
- Quit button, and the main menu's words sit right on wide screens

Tested on the development phone (moto g57 power): the black picture and the freeze were caused on purpose, with and without the fix; Auto quality after a race held at 30 fps; new slots; 45 FPS; True Grits at 60 fps. Not tested: a real Android 8, 9 or 10 phone (the Android 10 step was only simulated). Still open: some phones with a PowerVR GE8320 on Android 11 (OPPO CPH2269, realme RMX2180) stop in the race.

## 1.0

- More protection against freezes in long races: the game's track grid, memory table and drawing list are kept in bounds (found with a stress test that fires a power-up ten times a second; ordinary races on PC did not hit them)
- Memory that grew with every screen change on some phones (dma-buf, seen on Mali-G52): fixed
- Back and Continue no longer blink on the new car screen
- The freeze watch also sees shared pictures
- "Dust and debris" is now "Dust, debris and fire": power-up flames (Super Traction) are particles and turn off with it
- A little less work for the phone on every track (profile-guided build recorded on all 15 tracks, about 2% less CPU)
- New README, with a video and screenshots recorded on a phone
- 2 Players: the gamepad now picks player 2's car too (before, on the car screen every gamepad was player 1's; report #227)
- Gamepad: the right stick down now brakes, as up gives gas

Tested: PC test races (a 9-lap race with no cheats, and the stress test), and the 1.0 APK on the development phone (moto g57 power): menus, settings, almost two laps of True Grits on Ultra at 60 fps, the pause menu and the layout editor. Not tested on the testers' phones yet: whether the OPPO A3x freeze (#208) and the Mali texture noise (#204) are gone.

## 0.6

- **Multiplayer menu:** 2 Players on one phone (touch is player 1, a gamepad is player 2), split screen in wide format with sound. Online is coming
- Black or striped cars on the car select screen (Adreno 8xx and phones without wide menu pictures): fixed
- Freezes with many power-ups on the road: fixed
- Shaking cars on slow phones and with Super Speed: fixed
- PowerVR phones (GE8320 and others) draw the game right; a GPU self-test picks a safe way to draw when the picture stops
- **Auto resolution** (on by default): lowered by itself after a race that ran slow. Choices too heavy for the phone are marked
- Phones locked to 60 Hz ask for 90/120 Hz when that option is on
- **Check for updates** (Settings, on by default): the main menu says when a newer version is on GitHub
- What's new screen, no test watermark, build version optional (Display), Mod Loader page (coming soon)
- The APK is much smaller: about 13 MB

Tested: the development phone (Adreno 710), a Galaxy S25 Ultra (Adreno 830, rented test phone), and reports from 14 tester phones. Not tested: 2 Players with a real gamepad, OPPO phones with PowerVR GE8320 (still being worked on).

## 0.5 (open test)

Cheats, a Nitro slot, the power-up list, Fast Stunts 5x, 90/120 FPS, right stick jobs, slide gas/brake/drift, save names, bug form kinds, Adreno 8xx shadow fix.

## 0.4 (open test)

Controls menu (Buttons, PS2 style, Gyro), Auto steer, 2x/3x power-ups, wide menus made from your own ISO, videos, low-memory and PowerVR fixes, logs in bug reports.

## 0.3 (open test)

- Gyro steering, with five sensitivities
- Bug reports: a button, a picture, an optional description. Off until you turn it on.
- Setup from your own disc image: choose it on screen, packed (about 310 MB) or plain, then delete the image if you like
- The game's folder is `RumbleRacing` in the phone's storage, visible in file managers (needs "All files access")
- Graphics chosen from the phone's GPU and memory on the first start
- Bug reports use the phone's own keyboard; crashes and force closes are reported by themselves while reports are on
- The frame counter sits small in the top left corner
- Builds carry an "open test" mark
- Gamepads: any button can be changed, with a picture of the pad; calibration; two pads
- After a race, Save and Load open the slot screen
- Nothing runs or sounds while the app is in the background
- New opening screen

Not tested: two gamepads, calibration, GPUs other than Adreno 710, automatic crash reports, packing a disc image on the phone from start to end.

## 0.2

First version with touch controls, wide menus, saves and Indonesian. Not published.
