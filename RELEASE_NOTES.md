# Perfect Dark Zero Reworked v0.9.0-rc2

This is the update for everyone who said RC1 looked choppy even when the FPS counter was high. I could see it too. I rebuilt Reworked on [PerfectDarkZeroRecomp 3.0](https://github.com/nikolaygorb/PerfectDarkZeroRecomp/releases/tag/3.0), and the difference in my playtesting has been substantial. I'd especially like to hear how it feels on the systems that had trouble with RC1.

**[Installation instructions](https://github.com/zerocoregithub/PerfectDarkZeroReworked/blob/v0.9.0-rc2/README.md#getting-started)** · Download the Windows x64 ZIP under Assets. Extract your own legally owned supported game into the assets folder with default.xex directly inside. Use a new folder. RC1's ISO importer and separate F8 settings interface have been retired.

## What changed

- **Rendering and performance.** The new base brings upstream's native Vulkan renderer, startup shader preparation and scaling options. Reworked draws its classic sight and meters with the game's HUD work. The previous continuously presented custom HUD layer is gone.
- **Settings and controls.** Use PC Settings → Reworked for presets and personal profiles. Settings save automatically. Upstream 3.0 adds button prompts that can follow your controller or display your bound keys.
- **Controller and motion aiming.** Separate stick response and speed settings, gyro spaces, acceleration, calibration, activation choices and Steam Controller support. Rumble and motion filtering can be tuned independently.
- **Classic aiming and HUD.** Custom health and ammo displays, auto-hide options, reticle controls, Classic scope, weapon sway and aim assist. The new zoom lettering is drawn from scratch, scales with the viewport and keeps the slash centred as the numbers change.
- **Gameplay and camera.** Configurable movement and dodge, reload-first interaction, weapon handling, horizontal FOV and third-person refinements built on the upstream camera. Optional simplified weapon models and full-colour threat vision are available.

## Before you play

- Native Vulkan is required for in-game PC Settings. Some options require a full restart. Cel shading is excluded from this release.
- The package includes FSR and XeSS libraries. Optional NVIDIA DLSS libraries are not bundled. Steam desktop mappings can still produce double input if you start the game directly while Steam is running.
- The 3.0 development build was gameplay-tested. The public variant passed build, menu, preset and zoom layout checks. Its clean installation and performance on other systems still need community verification. No universal frame-rate guarantee or measured speedup is claimed.
- [Source and build guide](https://github.com/zerocoregithub/PerfectDarkZeroReworked/tree/v0.9.0-rc2/reworked-3.0) · [Report an issue](https://github.com/zerocoregithub/PerfectDarkZeroReworked/issues)
