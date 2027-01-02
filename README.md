# Kingdom Hearts Final Mix for the New 3DS

An unofficial fan port of **Kingdom Hearts Final Mix** (PS2) to the New Nintendo 3DS. Beta.

## Install

**You do not need to build anything.** The finished game file is ready to install; you only add your own copy of the game.

<img src="docs/install-beta-4.1.png" width="220" align="right" alt="QR code that installs Beta 4.1 with FBI">

**1. Scan.** On your New 3DS, open **FBI**, choose *Remote Install*, then *Scan QR Code*, and point the camera at the code on this page.

**2. Start it once.** *Kingdom Hearts Final Mix 3D* is now on your HOME Menu. It says that the disc image is missing and makes the folder for it.

**3. Add your game.** Copy your own disc image to the SD card, into the folders `3ds` and `kh1`, named exactly `kh1.iso`:

```
SD card
└── 3ds
    └── kh1
        └── kh1.iso
```

That's all. Start it again and play.

No camera or Wi-Fi? Download [kh1-3ds.cia](https://github.com/zapputeevee/KHFM3DS/releases/download/v0.4.1-beta.4/kh1-3ds.cia), copy it to the SD card and install it with FBI from there.

**Before you start, you need:**

- a **New** 3DS, New 3DS XL or New 2DS XL with [Luma3DS](https://github.com/LumaTeam/Luma3DS) and FBI (the old 3DS and 2DS do not work)
- your own **Kingdom Hearts Final Mix for the PS2** (Japan, SLPS-25198) as an `.iso`. To play in English, apply the English fan patch to it on a computer first
- about 5 GB free on the SD card

**If it does not start,** read the lower screen; it says what is wrong:

| It says | Do this |
|---|---|
| Your disc image is missing | Check the folder and the name. Windows hides file endings, so the file may really be called `kh1.iso.iso` |
| This is not a disc image | It may still be packed (.zip, .7z, .chd). Unpack it first |
| The disc image is cut short | Copy the whole image to the SD card again |
| This disc image does not work | It is another game or version. Needed is Final Mix for the PS2, not the Western or an HD version |
| This version is not known | Press **A** to try it, and please tell us the number it shows |

Updating? Install the new file over the old one. Your saves stay. This is [Beta 4.1 (build 64.1)](https://github.com/zapputeevee/KHFM3DS/releases/tag/v0.4.1-beta.4); please do not use Beta 1 any more, it can stand still for good in the last fight.

This port is not made, approved or supported by Disney or Square Enix. Kingdom Hearts, its name, its logo and everything in the game belong to them.

## No game data

Neither this repository nor the built program holds the game's data. You need your own copy of the game as a disc image. Please do not ask
for one, and do not post one, or files made from one, in the issues.

## Status

| | |
|---|---|
| Title, menus, saving, rooms, fights, scenes, films, sound | run |
| Speed | The aim is 30 pictures a second everywhere. Most rooms hold it. Busy places can still dip below it: Traverse Town's First District with a fight in it, the second part of Clayton's fight, Kurt Zisa, and the last rooms of the End of the World. Large parts of the Deep Jungle dip too, and players have reported drops on Destiny Islands, near the tree house and in the sword fight with Riku |
| Lower screen | A map of the room with its exits in red and Sora's place on it; *Zoom* shows it larger. Since Beta 4 the port draws it itself, from your own disc: there is nothing to install. Slide over it to turn the camera |
| Start to finish | Not played through on a console yet. In the emulator the story's bosses have been beaten one by one, each started at its own point of the story, and the scenes after them have played, up to the end of the game |
| Stereo 3D | Raise the 3D slider on a New 3DS or New 3DS XL. Every picture is then drawn twice, so busy places get slower; with the slider down it costs nothing. Since Beta 4 the depth follows the camera and the nearest character; before, play looked flat and close-ups jumped out of the screen (a player's report). We can only check it in the emulator, eye by eye, so reports are welcome |
| Discs | Kingdom Hearts Final Mix for the PS2 only (Japan, SLPS-25198); the Western and the HD versions do not work. Tested: the English fan patch of 2026-02-26 (ISOMaker). Recognised, not tested: its v2.001, the Japanese original, the Portuguese and the Spanish patch. Since Beta 3.1 the game says so when it does not know a disc, and offers to try an unknown patch; before, the upper screen just stayed black |
| Known faults | None that stops the game is known. Up to build 54 (Beta 1 is build 53) the game could stand still in the last fight, the World of Chaos: use the newest beta. The load menu opens on the newest save since build 54; that has only been seen in the emulator so far, so look at the slot before you load or save |
| Consoles | New 3DS, New 3DS XL and New 2DS XL. The old 3DS and 2DS do not work: the game needs the New models' memory and processor |

## Playing

START during a scene opens a pause menu with *Skip Scene*. Saves are in `/3ds/kh1/mc0/`: copy that folder now and then. The port reads the
language from your image and patches nothing itself.

### In the emulator Azahar

Our tests run in Azahar 2127.1. Turn on *Enable New 3DS mode* in its settings, install `kh1-3ds.cia` with *File > Install CIA*, and put the image on the
emulator's own SD card: *File > Open Azahar Folder*, then `sdmc/3ds/kh1/kh1.iso`. The films are left out there. The log is beside the image.

## Reporting a problem

Say where you were and what you were doing. **Before starting the game again**, copy these from the SD card and attach them:

- `/3ds/kh1/log.txt`
- `/3ds/kh1/stuck.txt`, if it is there. Delete it from the card afterwards, so that an old one does not come along next time
- the newest file in `/luma/dumps/arm11/`, if Luma3DS showed an error screen

If you have started the game again already, the log you want is `log_1_ago.txt`. Please do not post `report_*`, `shot_*` or `freeze.bin`: they are
made from the game's pictures and models.

## Building it yourself

Only for people who want to change the port. To play, use [Install](#install) above.

You need Python 3.11 or later, git, make, Docker (with about 4 GB of memory for it) and your own disc image. Docker fetches the compiler, and
`debian:trixie-slim` for the packing.

```bash
git clone https://github.com/zapputeevee/KHFM3DS
cd KHFM3DS
python3 -I tools/n3ds/prepare.py /path/to/your/kh1.iso
bash tools/n3ds/release.sh
```

`prepare.py` fetches the decompilation, applies `patches/decomp-3ds.patch` to it and takes the files the build needs from your image. They stay on
your computer. `release.sh` builds `out/n3ds/kh1-arm` and then checks that the program holds no bytes of the disc. To pack a CIA too, set `MAKEROM`
([makerom](https://github.com/3DSGuy/Project_CTR), for your computer) and `BANNERTOOL` (bannertool, its x86-64 Linux build) to the two programs: the
result is `build/3ds/kh1-3ds.cia`.

How the port works: [host/n3ds/README.md](host/n3ds/README.md).

## Credits

This port stands on other people's work:

- [kh1-vita](https://github.com/ShayVD/kh1-vita) by ShayVD and contributors: the PS Vita port this one is made from. Its history is kept here, and its
  own README is [README.vita.md](README.vita.md).
- [kh1-decomp](https://github.com/ShayVD/kh1-decomp): the decompilation of the game.
- [devkitPro](https://devkitpro.org), libctru and citro3d: the 3DS tools and libraries.
- [Azahar](https://github.com/azahar-emu/azahar): the emulator the tests run in.

- [KH System](https://fontstruct.com/fontstructions/show/1356607) by Victor La: the letters on the lower screen of the file you install (FontStruct Non-Commercial
  License). They are not in this repository, because that licence does not allow passing the font on.
- [PT Serif and PT Sans](https://www.paratype.com/public/) by ParaType: the letters there in a build of your own (`host/n3ds/maptext.licence.txt`).
- KH2FM-new3ds and [MKW-3DS](https://github.com/MiniBandit/MKW-3DS): what they found out about the console's sound and graphics chip.

The code is under the [MIT licence](LICENSE), as the projects it comes from, except `host/n3ds/queue.c` (altered from citro3d, zlib licence, in the
file) and `third_party/` (each folder's own licence). The licences cover the code only, not the game.
