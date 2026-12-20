# Privacy

The game collects nothing by itself. It uses the internet for two things: bug reports, which are off until you turn them on, and the check for a newer version (Settings, *Check for updates*, on by default).

The check asks GitHub for this game's list of releases once per start, when the main menu opens. If you press *Update*, the APK is downloaded from GitHub and handed to Android's installer. GitHub sees your IP address, as with any website; nothing about you or your phone is sent.

A report is sent when you press *Send*, or later if there was no connection. While reports are on, the game also sends one by itself when it finds, on the next start, that Android ended it by a crash, a freeze or lack of memory; such a report has no picture and no text of yours. A report contains:

- a picture of the game, taken when you pressed the report button
- what you wrote
- the game's own log, and how the game last closed or crashed
- the phone's model, Android version, chip, graphics and memory
- the game's settings, including names of gamepads you calibrated
- frame rate, temperature and memory use of the last two minutes

No account, contacts, location, phone number or advertising ID. The server does not store IP addresses; it keeps a keyed hash of yours for about an hour to limit abuse. Reports are read by the developer only, and deleted when no longer needed.

## Online play (from 1.1.1)

Online play needs an account: a name you choose and a password. The password is sent over HTTPS and stored only as a one-way hash (Argon2); the server keeps the name, the hash, your trophies and how many races you ran. While you play online, the server sees your IP address and port, as it must to connect you with the other player; it keeps them only while you are in a room, and its logs, which hold the IP addresses of account requests, are small and overwritten as they fill. The game remembers your sign-in on the phone (`account.cfg` in the game's folder); *Sign out* removes it. The server is run by the developer; nothing is sold or shared.

"All files access" is asked only so that the game's folder is visible to you. The game reads only its own folder and looks for disc images in `RumbleRacing`, `Download`, `Documents` and the top of the storage.
