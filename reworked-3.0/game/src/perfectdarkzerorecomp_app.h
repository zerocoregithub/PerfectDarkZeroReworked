// perfectdarkzerorecomp - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include <cstdint>
#include <cstdlib>
#include <span>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/rex_app.h>
#include <rex/runtime.h>

#include "debug_tools.h"
#include "game_cvars.h"
#include "patches/patches.h"
#include "local_profiles.h"
#include "pdz_input.h"
#include "pdz_sway.h"
#include "pdz_gameplay_hud.h"
#include "mod/fov_settings.h"
#include "mod/third_person.h"
#include "mouse/locktopus_input.h"
#include "mouse/menu_pointer.h"
#include "mouse/mouse_look.h"
#include "render/graphics_backend.h"
#include "render/engine/engine.h"
#include "settings/settings.h"
#include "settings/graphics_compare.h"
#include "timing/frame_rate.h"
#include "utils.h"

#ifdef REXGLUE_ENABLE_PERF_COUNTERS
#include <rex/perf/counter.h>
#endif

class PerfectdarkzerorecompApp : public rex::ReXApp
{
public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext &ctx)
  {
    return std::unique_ptr<PerfectdarkzerorecompApp>(new PerfectdarkzerorecompApp(ctx, "perfectdarkzerorecomp",
                                                                                  PPCImageConfig));
  }

  void OnPreSetup(rex::RuntimeConfig &config) override
  {
    graphics_backend::Select(config);
  }

  // void OnLoadXexImage(std::string& xex_image) override {}
  std::span<const uint64_t> CompatibleXexFingerprints() const override
  {
    static constexpr uint64_t kFingerprints[] = {
        0x42947AF0D2B6220F, // media ID 6A78E206 in Jabberwocky's Russian translation: only its subtitle patch differs
    };
    return kFingerprints;
  }

  void OnPostLoadXexImage() override
  {
    game_patches::ApplyStartupPatches();
    pdz::engine::Initialize();
  }

  void OnConfigureFonts(ImFontAtlas *atlas) override
  {
    pc_settings::comparison::AddFonts(atlas);
  }

  void OnCreateDialogs(rex::ui::ImGuiDrawer *drawer) override
  {
    // Registered before OnPostSetup reloads the mapping file, so the key
    // can be rebound from mapping.toml.
    third_person::RegisterBinds();
    PDZ_RegisterGyroBinding();
    local_profiles::Init(drawer);
    fov_settings::Init(drawer);
    pc_settings::comparison::Init(drawer, immediate_drawer(), [this] { return HasInteractiveOverlay(); });
    pdz::mouse::MouseLook::Get().Attach(window(), drawer, [this]
                                        { return HasInteractiveOverlay() || pc_settings::comparison::Active(); });
    menu_pointer::Attach(window());
    locktopus_input::Attach(window());
  }

  bool HasAppOverlay() const override
  {
    return fov_settings::IsOpen() || local_profiles::IsOpen();
  }

  void OnPostSetup() override
  {
    // Only reapply input bindings. The SDK replays pending hardware values
    // when the GPU plugin registers its flags. Another LoadConfig here would
    // fire graphics callbacks again after pipeline warmup, even on equal values.
    utils::LoadMappingFile();
    pdz::timing::InitializeFrameRate();
    PDZ_InitializeInput();
    pdz::hud::Initialize();
    pdz::sway::Initialize();
    pdz::assist::Initialize();
    pc_settings::Initialize(window());

#ifdef REXGLUE_ENABLE_PERF_COUNTERS
    // SDK exposes the perf_log_csv cvar but never wires it up; do it here so
    // --perf_log_csv=<path> actually produces per-frame CSV output.
    // Use GetFlagByName to avoid needing a cross-DLL declaration of the cvar.
    rex::perf::SetCsvLogPath(rex::cvar::GetFlagByName("perf_log_csv"));
#endif

    // Run debug tools only if enabled via hardware.toml (dev_debug_runtime = true)
    if (REXCVAR_GET(dev_debug_runtime))
    {
      debug_tools::PerformMissingFunctionScan();
      debug_tools::PerformStubSweep();
    }
  }

  void OnShutdown() override
  {
    PDZ_ShutdownInput();
    pc_settings::Shutdown();
    pdz::engine::Shutdown();
    fov_settings::Shutdown();
    local_profiles::Shutdown();
#ifdef REXGLUE_ENABLE_PERF_COUNTERS
    rex::perf::FlushCsv();
#endif
  }

  void OnPreTerminateTitle() override
  {
    PDZ_ShutdownInput();
    pc_settings::Shutdown();
    // ReXApp hard-exits after terminating the title; OnShutdown is not reached
    // on that path. Persist diagnostics before guest memory is torn down.
    pdz::engine::Shutdown();
  }

  void OnConfigurePaths(rex::PathConfig &paths) override
  {
    // --game_data_root / REX_GAME_DATA_ROOT still win: this cvar is read
    // before any config file loads, so it's already non-empty here if set.
    if (paths.game_data_root.empty())
    {
      paths.game_data_root = utils::RepoRoot() / "assets";
    }

    // Hardware/rendering settings become the SDK's primary config file, so
    // the in-game Settings overlay's "Save to config" also lands here.
    paths.config_path = utils::SettingsDir() / "hardware.toml";

    // Input mapping lives in its own file, loaded manually below (the SDK
    // only auto-loads the single path above).
    utils::LoadMappingFile();

    // Each local profile keeps its saves in its own folder. The cache root
    // was derived before this point, so the shader cache stays shared.
    paths.user_data_root = local_profiles::Load(paths.user_data_root);
  }

  // Override virtual hooks for customization:
  // void OnPostInitLogging() override {}
  // void OnPreSetup(rex::RuntimeConfig& config) override {}
  // void OnLoadXexImage(std::string& xex_image) override {}
  // void OnPostLoadXexImage() override {}
  // void OnPostSetup() override {}
  // void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {}
  // std::unique_ptr<rex::ui::ImGuiDialog> CreateAchievementsOverlay() override;
  // std::unique_ptr<rex::ui::ImGuiDialog> CreateAchievementNotificationDialog() override;
  // void OnShutdown() override {}
  // void OnConfigurePaths(rex::PathConfig& paths) override {}
};
