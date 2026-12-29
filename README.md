# Perfect Dark Zero Reworked

[Download Reworked for Windows x64](https://github.com/zerocoregithub/PerfectDarkZeroReworked/releases/tag/v0.9.0-rc2) · [What's changed](RELEASE_NOTES.md) · [Build from source](reworked-3.0/README.md)

Reworked brings classic Perfect Dark aiming, a configurable HUD and native motion controls to [PerfectDarkZeroRecomp 3.0](https://github.com/nikolaygorb/PerfectDarkZeroRecomp/releases/tag/3.0). It uses the game's own PC Settings menu. This is a community project and is unaffiliated with Microsoft or Rare.

**No game files are included.** You need a legally owned, supported Xbox 360 copy of Perfect Dark Zero. Use a fresh folder and keep your old installation and saves until you've checked the new version.

## Getting started

1. Download **PerfectDarkZeroReworked-v0.9.0-rc2-Windows-x64.zip** under Assets and unpack it to a writable folder. GitHub's automatic source archives are for developers.
2. Extract your own disc image with [extract-xiso](https://github.com/XboxDev/extract-xiso/releases), using its -x option. Mounting the ISO in Windows may show only DVD video files. If you already have the complete extracted game, you can reuse it.
3. Copy the **contents** of the extracted disc into the supplied **assets** folder. Check that you have both **assets/default.xex** and **assets/pdz/**. Keep all other disc files and folders together. The old RC1 ROM-folder importer is no longer used.
4. Start **perfectdarkzerorecomp.exe** or use **perfectdarkzerorecomp_launcher.exe** for display settings. Let graphics preparation finish on first launch.
5. Keep the **Native Vulkan** renderer selected for **PC Settings**. Open **Reworked** to try the presets. Go to **Controls → Button icons** for Auto, Xbox, PlayStation or Keyboard.

The [upstream game data notes](https://github.com/nikolaygorb/PerfectDarkZeroRecomp/blob/3.0/README.md) identify PAL media ID 750FF1D9 and describe compatibility with 6A78E206. Other revisions are unverified here. A different default.xex alone will not replace a complete matching game.

## Controllers and gyro

Use the Controller and Gyro pages to tune stick speeds, response, gyro sensitivity, activation and calibration separately. Native gyro needs a controller that exposes a motion sensor. For a Steam Controller on Windows, either exit Steam completely and start the game directly, or add the game executable as a non-Steam shortcut and launch it through Steam. Avoid simultaneous Steam gyro-to-mouse output. Starting outside Steam while Steam runs can cause duplicate desktop input. If Steam presents a PlayStation controller as Xbox, choose PlayStation icons manually.

## Performance and reporting issues

The Windows package starts with a 60 FPS target, native rendering and frame generation off. Frame counters can include repeated or generated frames. If movement looks uneven, tell us the mission, renderer, GPU, resolution, scaling, frame generation and preset in [Issues](https://github.com/zerocoregithub/PerfectDarkZeroReworked/issues). Please keep disc files, personal configs and saves out of public reports.

## Development

The [3.0 source overlay](reworked-3.0/) contains the current changes for both the game and matching ReXGlue SDK. The v13 folders, integration inventories and original verification guide are retained for RC1 only. For contributions, start with the pinned revisions in the 3.0 guide and submit a focused pull request with reproduction and test steps.

[Watch the original walkthrough](https://youtu.be/fIbKRaN6MFM). It shows the earlier release. The menu, installation and some options have changed since that recording.

Thanks to Nikolai Gorb and the upstream contributors, [ReXGlue](https://github.com/rexglue/rexglue-sdk), Xenia and the [projects credited upstream](https://github.com/nikolaygorb/PerfectDarkZeroRecomp/blob/3.0/README.md#credits). The game project and SDK retain [separate](reworked-3.0/game/LICENSE) [licences](reworked-3.0/sdk/LICENSE). Additional third-party terms accompany the Windows download.
