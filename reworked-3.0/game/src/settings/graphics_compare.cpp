#include "graphics_compare.h"
#include "model.h"
#include "../render/far_lighting.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <utility>

#include <fmt/format.h>
#include <imgui.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/ui/display_aspect.h>
#include <rex/ui/flags.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/presenter.h>
#include <rex/ui/shader_compile_activity.h>
#include <rex/ui/window.h>

namespace pc_settings::comparison
{
  namespace
  {
    // The guest publishes the snapshot to the UI thread with active=true.
    // The UI returns the result with active=false. No XUI lock during readback.
    std::atomic<bool> active{false};
    std::atomic<uint64_t> swaps{0};

    struct Option
    {
      size_t entry;
      std::string key, label;
      std::vector<Choice> choices;
      size_t before, after;
      bool temporal;
    };
    struct Result { uint32_t scene; size_t entry, value; std::string key; };
    std::optional<Result> result;

    size_t Alternative(const Option &option)
    {
      // Auto and an explicit value can resolve to the same lighting state.
      const auto &values = option.choices;
      const auto &key = option.key;
      std::string preferred;
      if (key == "anisotropic_override") preferred = option.before == values.size() - 1 ? "-1" : "5";
      const auto &from = values[option.before].value;
      if (key == "pdz_far_lighting") preferred = far_lighting::Resolve(from, "1").on ? "off" : "on";
      if (key == "pdz_light_draw_distance")
        preferred = far_lighting::Resolve("off", from).distance > 1 ? "1" : "4";
      for (size_t i = 0; i < values.size(); ++i)
        if (i != option.before && values[i].value == preferred) return i;
      return option.before == 0 ? 1 : 0;
    }

    bool UpscalerOn(const std::string &provider) { return !provider.empty() && provider != "off"; }

    double ResolutionScale()
    {
      auto value = [](const char *key) { return std::strtod(rex::cvar::GetFlagByName(key).c_str(), nullptr); };
      const double native = value("native_resolution_scale");
      return native > 0 ? native : value("resolution_scale"); // 0: not set.
    }

    enum class Upscaler { kStarting, kRunning, kFailed };

    // The renderer reports what its upscaler does in one line of upscaler.log.
    // It keeps the plain picture while a provider starts or when it can't run.
    Upscaler ReadUpscaler(const std::string &provider, std::string &status)
    {
      status.clear();
      std::ifstream file(rex::filesystem::GetExecutableFolder() / "logs" / "upscaler.log");
      if (!file) return Upscaler::kRunning; // No logs folder: only the frame count is left.
      std::string line;
      // The file is rewritten in place. Its line is complete once it ends.
      if (!std::getline(file, line) || file.eof()) return Upscaler::kStarting;
      const std::string name = provider == "xess" ? "Intel XeSS" : provider == "dlss" ? "NVIDIA DLSS" : "AMD FSR";
      if (!line.starts_with(name)) return Upscaler::kStarting;
      const auto state = std::string_view(line).substr(name.size());
      if (state.starts_with(" on, not used")) return Upscaler::kStarting;
      const bool failed = state.starts_with(" unavailable") || state.starts_with(" failed");
      status = line.substr(0, line.rfind(", ")); // Without the GPU's name.
      return failed ? Upscaler::kFailed : Upscaler::kRunning;
    }

    using Picture = std::unique_ptr<rex::ui::ImmediateTexture>;

    Picture Capture(rex::ui::ImmediateDrawer &drawer)
    {
      auto *runtime = rex::Runtime::instance();
      auto *gpu = runtime ? runtime->graphics_system() : nullptr;
      auto *presenter = gpu ? gpu->presenter() : nullptr;
      rex::ui::RawImage frame;
      if (!presenter || !presenter->CaptureGuestOutput(frame)) return {};
      const auto w = frame.width, h = frame.height;
      const size_t row = size_t(w) * 4;
      if (!w || !h || w > 8192 || h > 8192 || uint64_t(w) * h > 24u * 1024 * 1024 ||
          frame.stride < row || frame.data.size() < row ||
          (h > 1 && frame.stride > (frame.data.size() - row) / (h - 1))) return {};
      // RawImage is RGBX. Compact padded rows and make the unused channel opaque.
      for (uint32_t y = 0; y < h; ++y)
      {
        auto *dst = frame.data.data() + row * y;
        if (frame.stride != row) std::memmove(dst, frame.data.data() + frame.stride * y, row);
        for (size_t i = 3; i < row; i += 4) dst[i] = 255;
      }
      return drawer.CreateTexture(w, h, rex::ui::ImmediateTextureFilter::kLinear, false, frame.data.data());
    }

    enum Action { kBack, kPrevious, kNext, kLower, kHigher, kUseBefore, kKeepAfter, kActions };

    // One row per action: its place in the bar (parts of the width), key and pad button.
    struct Button
    {
      float from, to;
      const char *label;
      ImGuiKey key;
      unsigned pad;
    };
    constexpr std::array<Button, kActions> kButtons{{
        {.86f, 1, "Back", ImGuiKey_Escape, rex::input::X_INPUT_GAMEPAD_B},
        {0, .05f, "<", ImGuiKey_UpArrow, rex::input::X_INPUT_GAMEPAD_DPAD_UP},
        {.25f, .30f, ">", ImGuiKey_DownArrow, rex::input::X_INPUT_GAMEPAD_DPAD_DOWN},
        {.30f, .35f, "<", ImGuiKey_Q, rex::input::X_INPUT_GAMEPAD_LEFT_SHOULDER},
        {.50f, .55f, ">", ImGuiKey_E, rex::input::X_INPUT_GAMEPAD_RIGHT_SHOULDER},
        {.55f, .71f, "Use before", ImGuiKey_R, rex::input::X_INPUT_GAMEPAD_X},
        {.71f, .86f, "Keep after", ImGuiKey_Enter, rex::input::X_INPUT_GAMEPAD_A},
    }};

    constexpr auto kCyan = IM_COL32(75, 235, 255, 255), kGold = IM_COL32(255, 205, 80, 255);
    constexpr auto kPanel = IM_COL32(3, 17, 48, 245), kInk = IM_COL32(233, 247, 255, 255);

    struct Layout
    {
      ImVec2 origin, size;
      float scale, top, bottom; // The bars end at top and start at bottom.
      ImVec2 lo, hi;            // The picture.
      float X(float part) const { return origin.x + size.x * part; }
    };

    Layout Arrange(ImVec2 origin, ImVec2 size)
    {
      Layout at{origin, size, std::min(size.x / 960, size.y / 510)};
      at.top = origin.y + 38 * at.scale;
      at.bottom = origin.y + size.y - 74 * at.scale;
      ImVec2 picture = size;
      if (REXCVAR_GET(present_letterbox))
      {
        const auto ratio = rex::ui::display_aspect::GetTitleFrameAspect();
        const float aspect = ratio.valid() ? float(ratio.value()) : 16.f / 9;
        picture = {std::min(size.x, size.y * aspect), std::min(size.y, size.x / aspect)};
      }
      at.lo = {origin.x + (size.x - picture.x) / 2, origin.y + (size.y - picture.y) / 2};
      at.hi = {at.lo.x + picture.x, at.lo.y + picture.y};
      return at;
    }

    // The overlay's own font is 10 pixels high and blurs at this size. The
    // atlas is built once, so there is a font for each range of window sizes.
    constexpr std::array kFontSizes{24.f, 48.f, 96.f};
    std::array<ImFont *, kFontSizes.size()> fonts{}; // Null without the font's file.

    ImFont *FontFor(float size)
    {
      for (size_t i = 0; i < fonts.size(); ++i)
        if (fonts[i] && (size <= kFontSizes[i] || i + 1 == fonts.size())) return fonts[i];
      return ImGui::GetFont();
    }

    void Text(const Layout &at, float center, float y, float room, ImU32 color, const std::string &text)
    {
      const float full = 23 * at.scale;
      const float width = std::max(1.f, FontFor(full)->CalcTextSizeA(full, FLT_MAX, 0, text.c_str()).x);
      const float fit = std::min(1.f, room * at.size.x / width), size = full * fit;
      ImGui::GetForegroundDrawList()->AddText(FontFor(size), size,
          {at.X(center) - width * fit / 2, y - size / 2}, color, text.c_str());
    }

    class Viewer final : public rex::ui::ImGuiDialog
    {
      enum class Phase { Start, Before, After, Ready, Failed };
      Phase phase = Phase::Start;
      rex::ui::ImmediateDrawer &immediate;
      rex::input::InputSystem *input = nullptr;
      std::function<bool()> other_overlay;
      uint32_t owner = 0;
      std::vector<Option> options;
      size_t current = 0;
      Picture left, right;
      // Guest swaps: where the frames of this picture start, and the last seen.
      uint64_t start_frame = 0, last_frame = 0;
      double start_time = 0, last_progress = 0, next_status = 0;
      Upscaler upscaler = Upscaler::kStarting;
      float split = 0.5f;
      bool drag = false, gamepad = false;
      unsigned held = 0, suppressed = 0;
      std::optional<std::string> preview; // The live value while it is ours.
      std::string message, status;

      const Option &Selected() const { return options[current]; }

      void Restore()
      {
        if (!preview) return;
        const auto &o = Selected();
        // A concurrent edit in another overlay takes precedence.
        if (rex::cvar::GetFlagByName(o.key) == *preview &&
            !rex::cvar::SetFlagByName(o.key, o.choices[o.before].value))
          REXLOG_ERROR("Compare graphics: couldn't restore {}", o.key);
        preview.reset();
      }

      // The picture before stays: another value can still be tried against it.
      void Fail(std::string reason)
      {
        Restore();
        phase = Phase::Failed;
        message = std::move(reason);
        right.reset();
        REXLOG_WARN("Compare graphics: {} ({})", message, Selected().key);
      }

      void Wait(Phase next)
      {
        Restore();
        const auto &o = Selected();
        if (rex::cvar::GetFlagByName(o.key) != o.choices[o.before].value)
          return Fail("Live settings changed. Reopen Compare graphics.");
        if (next == Phase::After)
        {
          const auto &value = o.choices[o.after].value;
          if (!rex::cvar::SetFlagByName(o.key, value)) return Fail("Setting unavailable");
          preview = rex::cvar::GetFlagByName(o.key);
          if (*preview != value) return Fail("Setting unavailable");
        }
        phase = next;
        start_frame = last_frame = swaps.load();
        start_time = last_progress = ImGui::GetTime();
        next_status = 0;
        upscaler = Upscaler::kStarting;
        status.clear();
      }

      // Whether the frames shown by now are drawn with the setting alone.
      bool Settled()
      {
        // The longest jitter sequence of FSR, XeSS and DLSS (72 phases at 3x):
        // after it, no history from the previous setting is left.
        constexpr uint64_t kHistoryFrames = 72, kFrames = 8;
        constexpr double kStartLimit = 60, kFrameLimit = 10, kStatusInterval = 0.1;
        // The indicator reports shaders only once making them has taken this long.
        constexpr double kShadersKnown =
            std::chrono::duration<double>(rex::ui::ShaderCompileFilter::kShowAfter).count() + 0.25;

        const auto &o = Selected();
        const auto provider = rex::cvar::GetFlagByName("native_temporal_upscaler");
        const bool history = UpscalerOn(provider);
        const double now = ImGui::GetTime();
        const auto frame = swaps.load();
        if (history && now >= next_status)
        {
          next_status = now + kStatusInterval;
          upscaler = ReadUpscaler(provider, status);
        }
        const bool starting = history && upscaler == Upscaler::kStarting;
        const bool compiling = rex::ui::IsShaderCompileIndicatorShown();
        if (starting || compiling)
        {
          // The renderer may still show the plain or the previous picture.
          message = fmt::format("{}... {} s", starting ? "Starting the upscaler" : "Compiling shaders",
                                int(now - start_time));
          start_frame = last_frame = frame;
          last_progress = now;
          if (now - start_time > kStartLimit)
            Fail(starting ? "The upscaler didn't start" : "Shaders are still compiling. Try again later.");
          return false;
        }
        // Without its upscaler the picture after isn't what its label says. The
        // one before still is what the game shows now.
        if (history && o.temporal && phase == Phase::After && upscaler == Upscaler::kFailed)
        {
          Fail(status);
          return false;
        }
        message = phase == Phase::Before ? "Rendering before..." : "Rendering after...";
        if (frame != last_frame)
        {
          last_frame = frame;
          last_progress = now;
        }
        // Real guest swaps, not UI repaints or generated frames.
        if (frame - start_frame >= (history ? kHistoryFrames : kFrames) &&
            (phase == Phase::Before || now - start_time >= kShadersKnown)) return true;
        if (now - last_progress > kFrameLimit) Fail("No new game frames");
        return false;
      }

      void Advance()
      {
        if (phase != Phase::Before && phase != Phase::After) return;
        const auto &o = Selected();
        if (rex::cvar::GetFlagByName(o.key) != o.choices[phase == Phase::Before ? o.before : o.after].value)
          return Fail("Live setting changed");
        if (!Settled()) return;
        Picture image;
        try { image = Capture(immediate); }
        catch (const std::exception &e) { REXLOG_WARN("Compare graphics: {}", e.what()); }
        if (!image) return Fail("Preview unavailable");
        if (phase == Phase::Before)
        {
          left = std::move(image);
          return Wait(Phase::After);
        }
        right = std::move(image);
        Restore();
        phase = Phase::Ready;
      }

      void Finish(std::optional<size_t> choice = {})
      {
        Restore();
        if (choice) result = Result{owner, Selected().entry, *choice, Selected().key};
        left.reset();
        right.reset();
        if (input) input->RemoveUIInputBlocker();
        input = nullptr;
        phase = Phase::Start;
        active = false; // Last: the guest thread may open the viewer again.
      }

      void Cycle(int direction)
      {
        Restore();
        current = (current + options.size() + direction) % options.size();
        left.reset();
        right.reset();
        Wait(Phase::Before);
      }

      void ChangeValue(int direction)
      {
        Restore();
        auto &o = options[current];
        const auto n = o.choices.size();
        do { o.after = (o.after + n + direction) % n; } while (o.after == o.before);
        right.reset();
        Wait(Phase::After);
      }

      bool ManyValues() const { return Selected().choices.size() > 2; }

      bool Enabled(Action action) const
      {
        if (action == kLower || action == kHigher) return left && ManyValues();
        if (action == kUseBefore || action == kKeepAfter) return phase == Phase::Ready;
        return true;
      }

      bool Hovered(const Layout &at, const Button &button) const
      {
        const auto mouse = ImGui::GetIO().MousePos;
        return !drag && mouse.y >= at.bottom && mouse.y < at.bottom + 40 * at.scale &&
               mouse.x >= at.X(button.from) && mouse.x < at.X(button.to);
      }

      // The pad through the SDK's UI path, while guest input is blocked.
      unsigned PadButtons() const
      {
        rex::input::X_INPUT_STATE state{};
        if (!input || !input->window() || !input->window()->HasFocus() || input->GetStateForUI(0, &state)) return 0;
        return state.gamepad.buttons;
      }

      void MoveDivider(const Layout &at, const ImGuiIO &io)
      {
        const auto mouse = io.MousePos;
        const bool picture = mouse.x >= at.lo.x && mouse.x <= at.hi.x && mouse.y > at.top && mouse.y < at.bottom;
        if (ImGui::IsMouseClicked(0)) drag = picture;
        if (!ImGui::IsMouseDown(0)) drag = false;
        if (drag) split = (mouse.x - at.lo.x) / (at.hi.x - at.lo.x);
        if (picture || drag) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        const int step = int(ImGui::IsKeyDown(ImGuiKey_RightArrow) || (held & rex::input::X_INPUT_GAMEPAD_DPAD_RIGHT))
                       - int(ImGui::IsKeyDown(ImGuiKey_LeftArrow) || (held & rex::input::X_INPUT_GAMEPAD_DPAD_LEFT));
        split = std::clamp(split + step * std::min(io.DeltaTime, 0.05f) * 0.65f, 0.f, 1.f);
      }

      Action ReadInput(const Layout &at, const ImGuiIO &io, unsigned buttons)
      {
        auto key = [](const Button &button) { return ImGui::IsKeyPressed(button.key, false); };
        // GetStateForUI merges keyboard bindings with a physical pad. On
        // the default map R is also LB, and Q is X. Handle those taps once.
        const bool click = ImGui::IsMouseClicked(0);
        const bool direct = click || std::ranges::any_of(kButtons, key);
        const unsigned pressed = direct ? 0 : buttons & ~held;
        held = buttons;
        if (pressed) gamepad = true;
        if (direct || io.MouseDelta.x || io.MouseDelta.y) gamepad = false;
        MoveDivider(at, io);
        if (ImGui::IsMouseClicked(1)) return kBack;
        for (size_t i = 0; i < kButtons.size(); ++i)
        {
          const auto &button = kButtons[i];
          if (Enabled(Action(i)) && (key(button) || (pressed & button.pad) || (click && Hovered(at, button))))
            return Action(i);
        }
        return kActions;
      }

      void DrawPictures(const Layout &at) const
      {
        auto *draw = ImGui::GetForegroundDrawList();
        const ImVec2 end{at.X(1), at.origin.y + at.size.y};
        draw->AddRectFilled(at.origin, end, IM_COL32(0, 3, 11, 255));
        // Same picture bounds on both sides. Dragging changes only the clips.
        auto image = [&](const Picture &texture, float from, float to)
        {
          if (!texture || from >= to) return;
          draw->PushClipRect({from, at.lo.y}, {to, at.hi.y}, true);
          draw->AddImage(reinterpret_cast<ImTextureID>(texture.get()), at.lo, at.hi);
          draw->PopClipRect();
        };
        if (phase != Phase::Ready)
        {
          image(left, at.lo.x, at.hi.x);
          const float middle = at.origin.y + at.size.y / 2;
          draw->AddRectFilled({at.origin.x, middle - 24 * at.scale}, {end.x, middle + 24 * at.scale}, kPanel);
          Text(at, .5f, middle, .95f, kGold, message);
          return;
        }
        const float edge = at.lo.x + (at.hi.x - at.lo.x) * split;
        image(left, at.lo.x, edge);
        image(right, edge, at.hi.x);
        draw->AddLine({edge, at.top}, {edge, at.bottom}, kCyan, std::max(1.f, 2 * at.scale));
        const float radius = 16 * at.scale, room = radius + at.scale;
        const ImVec2 grip{std::clamp(edge, at.lo.x + room, std::max(at.lo.x + room, at.hi.x - room)),
                          (at.top + at.bottom) / 2};
        draw->AddCircleFilled(grip, radius, kPanel);
        draw->AddCircle(grip, radius, kCyan, 32, at.scale);
        for (float sign : {-1.f, 1.f})
          draw->AddTriangleFilled({grip.x + sign * 10 * at.scale, grip.y},
                                  {grip.x + sign * 3 * at.scale, grip.y - 5 * at.scale},
                                  {grip.x + sign * 3 * at.scale, grip.y + 5 * at.scale}, kCyan);
      }

      void DrawBars(const Layout &at) const
      {
        const auto &o = Selected();
        auto *draw = ImGui::GetForegroundDrawList();
        const float header = at.origin.y + 19 * at.scale, row = at.bottom + 20 * at.scale;
        draw->AddRectFilled(at.origin, {at.X(1), at.top}, kPanel);
        draw->AddRectFilled({at.origin.x, at.bottom}, {at.X(1), at.origin.y + at.size.y}, kPanel);
        Text(at, .21f, header, .4f, kInk, "Before   " + o.choices[o.before].label);
        Text(at, .50f, header, .14f, kCyan, std::to_string(int(split * 100 + .5f)) + "%");
        // A note in the status: FSR 4 fell back to FSR 3, or the scale is too large to upscale to.
        const bool note = phase == Phase::Ready && o.temporal && status.find('(') != std::string::npos;
        Text(at, .79f, header, .4f, kGold, "After   " + o.choices[o.after].label + (note ? ": " + status : ""));
        for (size_t i = 0; i < kButtons.size(); ++i)
        {
          const bool value = i == kLower || i == kHigher;
          if (value && !ManyValues()) continue;
          const auto &button = kButtons[i];
          const bool enabled = Enabled(Action(i));
          draw->AddRectFilled({at.X(button.from) + at.scale, at.bottom + at.scale},
              {at.X(button.to) - at.scale, at.bottom + 39 * at.scale},
              enabled && Hovered(at, button) ? IM_COL32(20, 103, 163, 255) : IM_COL32(7, 49, 95, 240), 3 * at.scale);
          Text(at, (button.from + button.to) / 2, row, button.to - button.from - .01f,
               !enabled ? IM_COL32(120, 148, 168, 255) : value || i == kKeepAfter ? kGold :
               i == kUseBefore ? kInk : kCyan, button.label);
        }
        Text(at, .15f, row, .19f, kCyan, o.label);
        Text(at, .425f, row, ManyValues() ? .14f : .23f, kGold, o.choices[o.after].label);
        Text(at, .5f, at.bottom + 56 * at.scale, .96f, kInk, gamepad ?
            "Left/right slide    Up/down setting    LB/RB value    X before    A after    B back" :
            "Drag to slide    Up/down setting    Q/E value    R before    Enter after    Esc back");
      }

      void OnDraw(ImGuiIO &io) override
      {
        if (!Active()) return;
        const auto *viewport = ImGui::GetMainViewport();
        if (other_overlay() || viewport->Size.x <= 0 || viewport->Size.y <= 0) return Finish();
        unsigned buttons = PadButtons();
        if (phase == Phase::Start)
        {
          suppressed = buttons;
          return Wait(Phase::Before); // Don't interpret the click that opened the viewer.
        }
        suppressed &= buttons;
        buttons &= ~suppressed;

        // Actions come before the draw list gets the images: they may free them.
        const auto at = Arrange(viewport->Pos, viewport->Size);
        switch (ReadInput(at, io, buttons))
        {
        case kBack: return Finish();
        case kUseBefore: return Finish(Selected().before);
        case kKeepAfter: return Finish(Selected().after);
        case kPrevious: Cycle(-1); break;
        case kNext: Cycle(1); break;
        case kLower: ChangeValue(-1); break;
        case kHigher: ChangeValue(1); break;
        case kActions: break;
        }
        Advance();
        DrawPictures(at);
        DrawBars(at);
      }

    public:
      Viewer(rex::ui::ImGuiDrawer *drawer, rex::ui::ImmediateDrawer &textures, std::function<bool()> busy)
          : ImGuiDialog(drawer), immediate(textures), other_overlay(std::move(busy))
      {
        // AddDialog ran before the derived IsActive was available.
        drawer->RequestActivityUpdate();
      }
      ~Viewer() override { if (Active()) Finish(); }
      bool IsActive() const override { return Active(); }
      bool WantsContinuousRepaint() const override { return Active(); }

      void Begin(uint32_t scene, std::vector<Option> rows, size_t initial)
      {
        owner = scene;
        options = std::move(rows);
        current = initial;
        split = 0.5f;
        drag = gamepad = false;
        held = suppressed = 0;
        input = static_cast<rex::input::InputSystem *>(rex::Runtime::instance()->input_system());
        if (input) input->AddUIInputBlocker();
        active = true;
        imgui_drawer()->RequestActivityUpdate();
      }
    };

    std::unique_ptr<Viewer> viewer;
  }

  void AddFonts(ImFontAtlas *atlas)
  {
    const auto file = rex::filesystem::GetExecutableFolder() / "launcher" / "fonts" / "Rajdhani-Bold.ttf";
    const auto path = rex::path_to_utf8(file);
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error))
    {
      REXLOG_WARN("Compare graphics: no {}, the overlay's font is used", path);
      return;
    }
    for (size_t i = 0; i < fonts.size(); ++i)
      fonts[i] = atlas->AddFontFromFileTTF(path.c_str(), kFontSizes[i]);
  }

  void Init(rex::ui::ImGuiDrawer *drawer, rex::ui::ImmediateDrawer *immediate, std::function<bool()> busy)
  {
    if (drawer && immediate) viewer = std::make_unique<Viewer>(drawer, *immediate, std::move(busy));
  }

  void Shutdown()
  {
    viewer.reset();
    result.reset();
  }

  bool Active() { return active.load(); }

  void OnSwap()
  {
    if (Active()) swaps.fetch_add(1, std::memory_order_relaxed);
  }

  void Open(Session &session, uint32_t scene, std::optional<size_t> last_selection)
  {
    if (Active()) return;
    std::vector<Option> options;
    size_t initial = 0;
    // Native AA and Upscale draw the same picture without a scale to upscale to.
    const bool modes = UpscalerOn(rex::cvar::GetFlagByName("native_temporal_upscaler")) && ResolutionScale() > 1;
    for (const auto i : session.Page("Graphics"))
    {
      const auto &e = session.At(i);
      const auto &key = e.row.key;
      const bool mode = key == "native_scene_upscale";
      const bool temporal = mode || key == "native_temporal_upscaler";
      if (!temporal && key != "anisotropic_override" && key != "pdz_far_lighting" &&
          key != "pdz_light_draw_distance") continue;
      // Compare exactly one option against the live scene. A provider that
      // is only staged in the draft cannot render a mode comparison yet.
      if ((mode && !modes) || !session.Enabled(i) || e.Restart() || e.row.choices.size() < 2)
        continue;
      Option o{i, key, e.row.label, e.row.choices, 0, session.ValueIndex(i), temporal};
      for (auto &choice : o.choices) choice.value = Unquote(choice.value);
      const auto live = rex::cvar::GetFlagByName(key);
      const auto before = std::ranges::find(o.choices, live, &Choice::value);
      if (before == o.choices.end()) continue;
      o.before = size_t(before - o.choices.begin());
      if (o.before == o.after) o.after = Alternative(o);
      if (last_selection == i || (!last_selection && key == "anisotropic_override"))
        initial = options.size();
      options.push_back(std::move(o));
    }
    if (!viewer || options.empty())
    {
      session.Message("No graphics comparisons available.");
      return;
    }
    result.reset();
    viewer->Begin(scene, std::move(options), initial);
  }

  void Consume(Session &session, uint32_t scene)
  {
    if (Active() || !result) return;
    const auto selection = std::move(*result);
    result.reset();
    if (scene != selection.scene || selection.entry >= session.Entries().size() ||
        session.At(selection.entry).row.key != selection.key) return;
    if (session.ValueIndex(selection.entry) != selection.value)
      session.Select(selection.entry, selection.value);
    session.Message("Comparison finished.");
  }
}
