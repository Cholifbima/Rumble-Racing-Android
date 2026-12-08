# Journal

How the port came to be, with measurements as they were taken. "fps" before step 7 counts pictures drawn, which turned out to flatter us.

## 1. Looking before building

The disc was read with our own tool, the program's hash was matched against public research, and every chunk of every file was listed. Static analysis found about 2,300 candidate functions and 5,200 calls. The choice was between a decompilation (readable, but years of work) and static recompilation with PS2Recomp. A published set of Rumble Racing patches settled it.

## 2. Alive on a PC

2,146 C++ files later, the memory card screen appeared. The first race ran at **6.8 fps**. Native vector unit code, asynchronous presentation and compiler settings brought about 48. Three threads instead of one brought 60.

Two bugs worth remembering:

- *Stutter near the camera.* Triangles with large texture coordinates fell back to the CPU, with a full copy of video memory each time. Scaling the coordinates by a power of two removed all of those fallbacks.
- *Dragging the window froze the game forever.* Windows stopped the sound thread, all voices stayed busy, and the game waited for a free one. Sound got its own thread.

## 3. First time on a phone

It started, drew a correct picture, and ran at **10 to 13 fps**. No CPU thread was busy: the GPU was the limit. Compute shaders that imitate a rasterizer do not suit a phone.

## 4. A real renderer

Drawing with ordinary triangles took the phone from 10 to **60 fps** at the PS2's resolution. To trust it, frames were recorded and replayed through both renderers: 15 recordings, average difference 0.05 to 5 of 255, mostly at the edges of text.

## 5. The CPU

With the GPU fast, the CPU became the limit in crowded scenes. NEON for all vector unit programs, profile-guided optimization, vertices sent in batches, unread flags never computed. Every native replacement was compared with the interpreter: 256 packets per kind, no differences.

## 6. The track that hung

Track 13 stopped dead. The game sends sounds to the sound processor in batches and waits for an answer. Our 48 voices were full, so we refused a batch, and the answer never came. The original has rules for which sound to drop. We now use 64 voices, skip what does not fit, and always answer.

## 7. Sixty that was not sixty

The counter said 60 and the game still did not feel smooth. The counter was wrong: it counted pictures drawn, not shown. On one track only 2,244 of 2,400 reached the screen; 146 were shown twice. An ordered queue of pictures, and letting the display set the pace, brought that to 4 of 2,201.

The last dips, to 51 fps, came from the GPU driver compiling pipelines in mid-race, 23 to 51 ms each. They are now built ahead. All 15 tracks then measured **59.3 to 59.9 fps shown**.

## 8. Made for fingers

Touch buttons, a layout editor, throwing skills backwards by sliding, stunts. Two findings:

- The game squares the stick and ignores its middle, so plain touch steering felt dead. The port applies the inverse.
- Rolling and flipping together turns the car across its path. The game's own drivers do it only on jumps longer than 2.2 seconds. Our diagonal stunt follows the same rule.

The menus became wide and tappable, saves got slots, and gamepads of any layout can be mapped.

## 9. Small mysteries

- *A pink flash at the start* was our own "no picture yet" color.
- *Missing functions:* throwing a skill forward crashed until we found that the analysis had missed six functions reached only through pointers.
- *Broken pictures after eight minutes:* a chain of graphics transfers was cut at 4,096 links. The limit is higher now and logs when it would have mattered. This cause is still a guess.

## 10. Open test

Version 0.3 adds gyro steering, setup from a disc image, and bug reports. What we most want to learn is how it runs on phones unlike ours.
