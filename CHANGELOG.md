# Changelog

## 1.1.1

### Online (new, still a test)

- **Race other players over the internet**: Multiplayer > Online. Up to 8 players in one race; empty seats are computer cars, and every game sees the same computer cars
- **Accounts and trophies**: pick a name and a password. The password goes over HTTPS and the server keeps only a hash. Your name is shown over your car, and a board lists the players with the most trophies
- **Competitive**: the server finds the other players and picks the track. First place wins a trophy
- **Rooms with a code** for friends: the host sets computer cars (0-6) and laps (1-9). Everyone picks a car on the game's own car screen. No trophies in rooms
- **LAN**: up to 8 phones on one Wi-Fi or hotspot, without the internet and without an account (experimental)
- **Losing the connection**: a bot drives your car while you are gone. If you are back within 60 seconds you continue from where the bot got to. After 60 seconds you leave the race and go back to the menu; the others race on
- The pause menu does not stop an online race; your car rolls on without gas while it is open
- Ping beside the FPS, online names on the results screen, and back to the room after the race

Everyone in a race needs version 1.1.1 and the same disc (USA, SLUS-20174). Tested with PC against the development phone, over the same Wi-Fi and through the server, with the connection cut and restored. Not tested yet: many players at once, and many phone models and networks.

### Fixes and other changes

- **The car could not move at all after a long session** (#2288): a broken counter in the game's graphics queue made it loop for ever. The game now keeps that counter in range
- **Blinking exhaust flames, dust, smoke and fire wheels** (#1326, #2240): when a frame came late, these effects were hidden for that frame. Fixed
- **Gamepads that send keyboard keys** (#2248): pads in keyboard or iOS mode, and Bluetooth keyboards, now work. Space or Z is gas
- **Disc images in .chd** can be installed, besides .iso and .bin
- **PowerVR phones** (GE8320 and others): the opening films no longer depend on the graphics chip, and short graphics stalls are waited out instead of failing. Races on slow phones draw about 22% more frames (measured on a Galaxy A04)
- **Auto steer** uses the game's own AI for steering only; gas, brake and power-ups stay yours (#1235)
- The rear view button can work as hold or as tap on, tap off (Settings > Controls)
- Game data can live on the SD card

## 1.0.8

- **The freeze after picking up many power-ups in one race** (#937, #931). Our mistake since 1.0.6: the icons of picked up power-ups were not cleared any more, and the 15th one wrote over the game's own numbers. Reproduced on PC at the same point; afterwards hundreds of pickups in a row without it
- **Replays match your race below 60 FPS and in long races too** (#1090). Nitro and power-ups used from the screen could be lost in the replay when the race ran slower than 60 FPS. Such replays now also play smoothly and at the right speed
- **The "new vehicle unlocked" screens** (#1138): a Back button that did nothing is gone, Continue is the only way on
- **Gyro steering no longer pulls to one side** (#1092, #1108) when the phone is held far over, such as lying on your side. After a pause, straight ahead is how you hold the phone then. Found by calculation; not yet confirmed by those players
- **A black opening film on some PowerVR GE8320 phones** (#981, #1047, #1124, #1131): the pictures are made anew after the graphics chip has stood still, and a film that stays frozen is skipped to the menu. **We have no such phone to test on: please tell us whether it helps**
- Reports sent from the menu carry the last two minutes of the race

Tested on PC and on the development phone (moto g57 power): replays at 23, 41 and 60 FPS with the cars in exactly the same places, 130 pickups in a row without a freeze, the unlock screens, remaking the pictures during a film. Not tested: a real PowerVR phone, and the gyro held by hand lying down. Still open: with all five cheats on at once a replay can part from the race, automatic stunts (#924), water and fire effects, graphics memory on some Mali phones at high resolution (#762), and slow races on PowerVR GE8320 phones (#681).

## 1.0.7

- **The track records after a race can be left again** (#874, #875, #879 to #881). 1.0.6 removed the Continue button there, because it does nothing when the records are opened from the track page (#775); after a race it is the only way on. Each case shows the button that works now
- Reports carry their picture again. In 1.0.6 it was lost on the phone

## 1.0.6

- **The freeze after power-ups and Nitro: the cause is found.** The game moves the icon of a used power-up without checking that there is one. The Nitro button and the cheats use power-ups that have no icon, so after some races the move wrote over the smoke, and from there over the race clock. Reproduced on PC (it froze in race 11 or 12 each time), then 117 races without it. Same marks in #718, #754, #755, #762, #815 and #864. Short freezes that end by themselves (#747, #748, #756) look like the same damage; we made the same kind on PC, but those phones did not record enough to be sure
- **Black cars** (#858): the colour of everything lit in a race had been overwritten. It is put back at once now
- **Replays match the race to the end** (#740 to #749). Before, they could part from it after about a minute, with cars driving into walls or the race taking too long
- **The picture no longer turns into coloured noise for good** (#204, #694): damaged 3D lists could change the graphics settings the game never sets again
- Nitro flames show on the Low and Medium presets when dust or glow is on
- When drawing takes most of a picture's time, pictures start earlier again, as in 1.0.4, for an even pace (#699, #721: reported as lower FPS in 1.0.5; we could not reproduce a large drop)
- The FPS panel shows the memory the game really takes. Before, it also counted system files shared with other apps, most of all on Mali phones (#751: 758 MB shown, 225 MB really taken)
- Menus: no more buttons that did nothing in Player statistics (#735) and Records (#775), and Back on the memory card page after a race works (#737)
- The update check still works when GitHub turns away too many requests from one network
- Reports with a picture are much smaller to send, and tell more about short freezes

Tested on PC and on the development phone (moto g57 power): 24 races in a row with power-ups and Nitro all the time without a freeze, a 78 second replay exact for all 8 cars, 59.9 FPS on average. Not tested: a real Mali or PowerVR phone. Still open: graphics memory on some Mali phones at high resolution (#762; a lower resolution helps), a black screen on one PowerVR phone (#769), a touch layout that is not kept on one phone (#822), a crash in the sound system of Android 11 (#767), and slow races on PowerVR GE8320 phones (#681).

## 1.0.5

- **Freezes after many power-ups in a row**: two causes found and fixed, one in how our own additions (cheats, power-up list, aiming) were interrupted, one in number handling the PS2 does differently. Found with power-ups fired all the time on PC; the same marks are in reports #458, #464, #465, #487, #488 and #640
- **Super speed (cheat) no longer carries the car through walls** and out of the track (#648, perhaps #612). Thrown around at random on PC, the game had to put the car back 37 times in 32 races before, 0 times in 26 races now
- **The car answers your thumb sooner**: touch to screen 99 to 115 ms before, 76 to 78 ms now at 60 FPS; with the heaviest graphics settings 165 to 196 ms before, 78 to 91 ms now. Gamepads take the same way
- **Films and the menu background are smooth on slow or hot phones** (#615, #647): about 15 film pictures a second before, 30 now, on our phone held to its two small cores
- **PowerVR GE8320**: a late graphics chip is no longer taken for a stopped one, which left cars and roads see-through (#526, #596, #644). Black opening films on some of them (#473, #559) should show now. Not confirmed yet on such a phone
- **Replays show only the game's own HUD** (asked in #675): tap the screen for the pause and camera buttons, Back pauses
- **The autosave and the slot you play are one card now.** What an older slot held is kept beside it as a copy
- The picture no longer stops for good when Android remakes the window, after a change of language or font size (#586, #587, #594)
- Gyro: straight ahead is how you hold the phone during the countdown (#499)
- Looking back with the mirror button: a note says how to return, and the camera button does it too (#634)
- The menus fill wide screens on phones with little memory too (#616, #617)
- Car and cup codes: the digits 0 and 1 count as O and I (#597)
- First start in English unless the phone is set to Indonesian or Malay (#483)
- The left arrow also works right at the edge of the screen (#600)
- A check that could stop the picture for two seconds with a gamepad moved out of the way (#560, not confirmed by the player yet)
- Very quick taps in the menus, and a quick press of the phone's Back, are no longer missed
- Fewer false freeze reports (#645, #646)

Tested on the development phone (moto g57 power): races with over a thousand power-ups, all cheats on Car Go, touch delay before and after, films on two small cores, replays, the save cards, remaking the window. With the heaviest graphics settings a single picture comes late now and then (11 to 19 of 3,240; 1 to 5 before), the price of the shorter delay. Not tested: a real PowerVR phone, a real gamepad, and the gyro by hand. Still open: races on PowerVR GE8320 phones run at about 15 to 30 pictures a second (#681), and uneven pictures on one Adreno 710 phone that we could not reproduce (#638).

## 1.0.4

- **Much less memory, same graphics.** On the development phone a race went from 437 to 454 MB down to 284 to 311 MB (the game's own counter: 506 to 303 MB), and the processor from 29% to 17%. Most of it counts for phones that had lost the fast way of showing pictures (below), as ours had; the others save about 40 MB
- **The picture no longer stops while something lies over the game**: the notification shade, a game booster's panel, a popup. The race and its sound went on behind a still picture, which looked like a freeze (#424, #426, #433)
- The check for a stuck graphics chip took that still picture for a real stall and turned off the fast way of showing pictures for good. From then on every frame was copied by the processor. It now asks the graphics chip first, and phones it happened to get the fast way back by themselves
- Unpacked game files wait in the phone's file cache instead of the game's own memory, so Android can take that memory back when it needs it
- Longest gap between two pictures in a race: 21 ms, before 52 ms
- The logo and loading pictures after the opening films no longer start stretched and then jump to their wide version (came with 1.0.3)

Tested on the development phone (moto g57 power), same race and settings before and after. With the notification shade open: pictures stopped for 3.6 seconds before, none missing now. Leaving the game still pauses the race. Not tested: game booster panels of other brands, and phones with little memory.

## 1.0.3

- The opening films no longer pile up their pictures in the graphics memory (up to about 270 MB before). This is the likely reason Android closed the game within a minute on phones with 3 GB, such as the OPPO CPH2269 and realme RMX2180 with a PowerVR GE8320 (#175 to #298)
- **Phones where Android closed the game after 20 to 40 seconds (PowerVR GE8320, such as the OPPO CPH2269):** the graphics driver there can lose one "finished" signal, and from then on the game never gave any graphics memory back (8 MB became 780 MB in 24 seconds, #373). It now goes by the next signal. Reproduced and fixed on PC by losing signals on purpose; not confirmed yet on a PowerVR phone
- Fixed: the FPS panel came up by itself during a race with the counter set to off (a touch in the top left corner did it)
- The full FPS panel can be dragged anywhere in a race, and stays there
- New control preset, PS2 + arrows: arrows steer on the ground; in the air they turn into the analog stick and the PS2 style stunt button comes out (hold it and lean the stick) (asked in #337)
- **Less delay** from a touch or a gamepad to the screen, most of all at 30 and 60 FPS, and pictures come out evenly
- **Replays match the race** with cheats, the Nitro button and swiped power-ups. Before, the replay could show another race, with the car driving into walls (#356)
- **A new version is offered as soon as the app opens**, before the game starts, so a version that crashes or stays black on your phone can still update itself. A normal start does not wait for the internet; after a start that never reached the menu it waits 6 seconds at most. *Check for updates* turns it off
- **The opening films are smooth on slow phones** (#403, #411): every film picture was also made into a wide one, 0.3 seconds each, so the films ran at about 5 pictures a second and filled up to 800 MB. The cause comes from the reports; not confirmed yet on such a phone
- The race no longer pauses by itself when the phone takes the screen away for a moment (#401). Leaving the game for a second or more still pauses it
- Damaged 3D lists (#260, #317, #395: sky and HUD gone, with many power-ups) now cost a small part of one picture
- **Louder sound** (#376, #377): races are about 5 dB louder and the films and menu music about 7 dB, with the peaks held back instead of distorted. *Loudness* under Effects: PS2, Loud, Extra loud
- The EA logo and the intro fill the screen (#386). They were made in 4:3, so they look wider; *Films* under Display brings the original shape back
- A mouse works now (Samsung DeX too): moving it without a click counted as a finger held down, so clicks were missed and the gamepad stayed off in the menus
- Fire and dust are on in every preset. On *Very low* and *Low* they were off, so the wheels did not burn after a power-up. You can still turn them off under Effects
- The frame rate setting tells you when the phone's screen is set lower than the FPS you picked
- Bug reports say how much memory the graphics driver holds
- Fewer automatic reports: "closed for memory" and "picture stands still" are sent once per version; crashes always

Tested on the development phone (moto g57 power): graphics memory grew 16 MB every half second during the film before, and stays flat now. Touch to screen at 60 FPS: about 115 ms, before 129 to 196 ms. A 40 second race with the endless power-ups cheat and its replay: every car in the same place in every frame. Mouse and gamepad: with virtual ones. A short interruption during a race: paused before, goes on now. Not tested: a real DeX screen, a real gamepad, and the PowerVR phones (OPPO, realme, Infinix, TECNO).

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
