#ifdef _WIN32
#include <windows.h>
#endif
#include "../pdz_fov_math.h"
#include <fmt/format.h>
#include "model.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <rex/cvar.h>
#include <rex/ui/keybinds.h>

namespace pc_settings
{
  bool Entry::Changed() const
  {
    return present != saved_present || !rex::launcher::SameValue(current, saved);
  }
  bool Entry::Restart() const
  {
    const auto *flag = rex::cvar::GetFlagInfo(row.key);
    return row.restart || (flag && flag->lifecycle != rex::cvar::Lifecycle::kHotReload);
  }

  bool SingleKeyBinding(const Row &row)
  {
    return row.kind == RowKind::kKeybind && !row.key.starts_with("keybind_");
  }

  bool Session::Begin(const std::filesystem::path &settings, const std::filesystem::path &schema,
                       const Capabilities &caps)
  {
    before_preset_.clear();
    entries_.clear();
    save_due_.reset();
    reset_draft_ = false;
    message_.clear();
    caps_ = caps;
    for(auto& slot:profile_state_)slot=-1;
    defaults_directory_ = schema / "defaults";
    if (!caps.native) { message_ = "PC Settings requires Native renderer."; return false; }
    files_.Load(settings, {"hardware", "mapping"}, true);
    if (!files_.Validate({"hardware", "mapping"}, message_)) return false;
    auto rows = Catalog(schema, caps, message_);
    if (rows.empty()) return false;
    for (auto &row : rows)
    {
      const auto *flag = rex::cvar::GetFlagInfo(row.key);
      const auto value = files_.Get(row.file, row.key);
      std::string running;
      if (flag)
        running = flag->type == rex::cvar::FlagType::String
                    ? rex::launcher::QuoteString(flag->getter()) : flag->getter();
      else running = row.display_default.value_or("false");
      Entry entry{std::move(row), value.value_or(running), {}, running,
                  value.has_value(), value.has_value()};
      // Live settings show what the game is actually using (including F4 edits).
      entry.current = entry.Restart() ? entry.saved : running;
      entries_.push_back(std::move(entry));
    }
    UpdateChoices();
    return true;
  }

  void Session::UpdateChoices()
  {
    // Keep custom values selectable after Begin and Reset. In particular,
    // scale 0 means automatic, outside the slider's authored 1x..4x range.
    for (auto &entry : entries_)
      if (!entry.row.choices.empty() && std::ranges::none_of(entry.row.choices, [&](const Choice &choice)
          { return rex::launcher::SameValue(choice.value, entry.current); }))
      {
        auto fov=entry.row.key=="pdz_fov"?rex::launcher::ValueNumber(entry.current):std::optional<double>{};
        entry.row.choices.push_back({entry.current,
            fov ? fmt::format("{:.1f}",pdz::fov::Horizontal(*fov)) :
            entry.row.key == "native_resolution_scale" && rex::launcher::SameValue(entry.current, "0")
                ? "Auto" : Unquote(entry.current), ""});
        if (entry.row.kind == RowKind::kSlider)
          std::ranges::sort(entry.row.choices, {}, [](const Choice &choice)
          {
            const auto number = rex::launcher::ValueNumber(choice.value);
            return number && std::isfinite(*number) ? *number : std::numeric_limits<double>::infinity();
          });
      }
  }

  bool Session::Dirty() const
  {
    return std::ranges::any_of(entries_, [](const Entry &e) { return e.Changed(); });
  }

  bool Session::PendingRestart() const
  {
    return std::ranges::any_of(entries_, [](const Entry &e)
        { return e.Restart() && !rex::launcher::SameValue(e.running, e.current); });
  }

  std::string Session::Value(const std::string &key) const
  {
    auto it = std::ranges::find_if(entries_, [&](const Entry &e) { return e.row.key == key; });
    return it == entries_.end() ? rex::cvar::GetFlagByName(key) : Unquote(it->current);
  }

  bool Session::Matches(const rex::launcher::Condition &condition) const
  {
    if (!condition.any.empty())
      return std::ranges::any_of(condition.any, [&](const auto &c) { return Matches(c); });
    return condition.key.empty() || Value(condition.key) == Unquote(condition.value);
  }

  std::string Session::Reason(size_t index) const
  {
    const auto &e = At(index);
    if (!rex::cvar::GetFlagInfo(e.row.key)) return "Unavailable in this build.";
    if (e.row.disabled) return "This shortcut is fixed, as in Launcher.";
    if (!caps_.Allows(e.row.only)) return "The required upscaler component is unavailable.";
    if (!Matches(e.row.enable_if)) return "Enable the corresponding option first.";
    if (e.row.lock_if.set() && Matches(e.row.lock_if)) return "Locked by the current mode.";
    return {};
  }

  bool Session::Enabled(size_t index) const { return Reason(index).empty(); }

  std::string Session::Help(size_t index) const
  {
    const auto &e = At(index);
    auto text = e.row.help;
#ifdef _WIN32
    if(e.row.key=="pdz_hdr_output"){
      auto status=reinterpret_cast<int(*)()>(GetProcAddress(GetModuleHandleW(L"rexruntime.dll"),"PDZROutputStatus"));
      if(status)switch(status()){
        case 1:text="Active scRGB. "+text;break;
        case 2:text="SDR. Frame generation selected.";break;
        case 3:text="SDR. Requires one active Windows HDR screen.";break;
        case 4:text="SDR. scRGB unavailable.";break;
        default:text="SDR. "+text;
      }
    }
#endif
    if (e.Restart()) text += " Takes effect after restarting the game.";
    if (const auto why = Reason(index); !why.empty()) text += " " + why;
    return text;
  }

  std::vector<size_t> Session::Page(const std::string &name) const
  {
    std::vector<size_t> result;
    for (size_t i = 0; i < entries_.size(); ++i)
    {
      const auto &row = entries_[i].row;
      if (row.page != name || !Matches(row.visible_if) ||
          (row.hide_if.set() && Matches(row.hide_if))) continue;
      result.push_back(i);
    }
    return result;
  }

  size_t Session::ValueIndex(size_t index) const
  {
    const auto &entry = At(index);
    for (size_t i = 0; i < entry.row.choices.size(); ++i)
      if (rex::launcher::SameValue(entry.row.choices[i].value, entry.current)) return i;
    return 0;
  }

  namespace
  {
    std::optional<std::string> PresetValue(const std::string &key, const std::string &preset)
    {
      const bool enhanced = preset != "vanilla";
      // Published Classic and Modernized cursor. Vanilla keeps native art.
      if (enhanced && key == "pdz_crosshair_style") return rex::launcher::QuoteString("cross");
      if (enhanced && key == "pdz_crosshair_size") return "6.0";
      if (enhanced && key == "pdz_crosshair_gap") return "0.0";
      if (enhanced && key == "pdz_crosshair_thickness") return "3.0";
      if (enhanced && key == "pdz_crosshair_outline") return "0.0";
      if (enhanced && key == "pdz_crosshair_red") return "0";
      if (enhanced && key == "pdz_crosshair_green") return "255";
      if (enhanced && key == "pdz_crosshair_blue") return "0";
      if (enhanced && key == "pdz_crosshair_opacity") return "135";
      if (key == "pdz_stick_curve")
        return rex::launcher::QuoteString(enhanced ? "relaxed" : "original");
      if (key == "pdz_ads_sway") return preset=="classic"?"true":"false";
      if (key == "pdz_ads_free_aim") return "false";
      if (key == "pdz_native_aim_assist") return preset=="modern"?"true":"false";
      if (key == "pdz_close_gain") return preset=="classic"?"2.0":"1.0";
      if (key == "pdz_hide_unarmed_hands" || key=="pdz_wheel_zoom" || key == "pdz_dpad_zoom") return enhanced ? "true" : "false";
      if (key == "pdz_free_aim") return "false";
      if (key == "pdz_weapon_sway" || key == "pdz_classic_aim_assist")
        return preset == "classic" ? "true" : "false";
      if (key == "pdz_weapon_action_speed") return enhanced ? "2.0" : "1.0";
      if (key == "pdz_weapon_bob_amount") return enhanced ? "0.5" : "1.0";
      if (key == "pdz_hide_stock_meters") return enhanced ? "true" : "false";
      if (key == "pdz_hide_stock_hud") return preset == "classic" ? "true" : "false";
      if (key == "pdz_auto_hide_updates") return enhanced ? "true" : "false";
      if (key == "pdz_hide_interaction_prompts" || key == "pdz_classic_hud_hide_objective") return "false";
      if (key == "pdz_ammo_auto_hide" && preset == "classic") return "true";
      if (key == "pdz_health_auto_hide") return preset == "classic" ? "true" : "false";
      if (key == "pdz_hide_original_crosshair" || key == "pdz_modern_movement") return "false";
      if (key == "pdz_custom_hud" || key == "pdz_custom_reticle" || key == "pdz_custom_scope" ||
          key == "pdz_custom_ads_reticle" || key == "pdz_reload_interact" || key == "pdz_dodge_roll" ||
          key == "pdz_classic_movement" || key == "pdz_hold_y_holster" || key == "pdz_disable_motion_blur" ||
          key == "pdz_weapon_accuracy" || key == "pdz_unarmed_run_boost" ||
          key == "pdz_classic_npc_durability" || key == "pdz_disable_warehouse_door_autoclose")
        return enhanced ? "true" : "false";
      return {};
    }
  }

  void Session::Select(size_t index, size_t value)
  {
    if (!Enabled(index) || value >= At(index).row.choices.size()) return;
    auto &selected = entries_[index];
    const auto &next = selected.row.choices[value].value;
    if (rex::launcher::SameValue(next, selected.current)) return;

    const auto preset = std::ranges::find_if(entries_, [](const Entry &e)
        { return e.row.key == "pdz_reworked_preset"; });
    if (preset != entries_.end() && &selected == &*preset)
    {
      const auto mode = Unquote(next);
      if (mode == "custom")
      {
        for (const auto &prior : before_preset_)
        {
          entries_[prior.index].current = prior.value;
          entries_[prior.index].present = prior.present;
        }
        before_preset_.clear();
      }
      else
      {
        const bool snapshot = before_preset_.empty();
        for (size_t i = 0; i < entries_.size(); ++i)
        {
          auto &entry = entries_[i];
          const auto setting = PresetValue(entry.row.key, mode);
          if (!setting) continue;
          if (snapshot) before_preset_.push_back({i, entry.current, entry.present});
          entry.current = *setting;
          entry.present = true;
        }
      }
    }
    else if (preset != entries_.end() && PresetValue(selected.row.key, "classic"))
    {
      // A manual change owns the draft from here on.
      preset->current = rex::launcher::QuoteString("custom");
      preset->present = true;
      before_preset_.clear();
    }
    ScheduleApply();
    selected.current = next;
    selected.present = selected.saved_present || !rex::launcher::SameValue(next, selected.saved);
    if (next=="true" && (selected.row.key=="pdz_classic_aim_assist" || selected.row.key=="pdz_native_aim_assist")){
      for(auto& e:entries_)if(&e!=&selected&&(e.row.key=="pdz_classic_aim_assist"||e.row.key=="pdz_native_aim_assist")){
        e.current="false";e.present=true;
      }
    }
    if (selected.row.key == "pdz_classic_movement" || selected.row.key == "pdz_modern_movement")
    {
      const auto other = selected.row.key == "pdz_classic_movement" ? "pdz_modern_movement" : "pdz_classic_movement";
      if (next == "true")
        for (auto &entry : entries_)
          if (entry.row.key == other) { entry.current = "false"; entry.present = true; }
    }
  }

  void Session::SetBinding(size_t index, const std::string &value)
  {
    if (Enabled(index))
    {
      entries_[index].current = rex::launcher::QuoteString(value);
      entries_[index].present = true;
      ScheduleApply();
    }
  }

  void Session::ScheduleApply()
  {
    // Coalesce slider repeats. A bulk reset still needs explicit confirmation.
    if (!reset_draft_) save_due_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  }

  bool Session::FlushAutoApply(bool force)
  {
    if (!save_due_ || (!force && std::chrono::steady_clock::now() < *save_due_)) return true;
    save_due_.reset();
    return !Dirty() || Apply();
  }

  void Session::Discard()
  {
    save_due_.reset();
    reset_draft_ = false;
    before_preset_.clear();
    for (auto &entry : entries_)
    {
      entry.current = entry.saved;
      entry.present = entry.saved_present;
    }
    message_ = "Changes discarded.";
  }
}

namespace pc_settings
{
  namespace {
    bool ProfileKey(const Entry& e) {
      auto& k=e.row.key;
      if (e.row.disabled || !rex::cvar::GetFlagInfo(k) || k=="pdz_reworked_preset" || k=="pdz_large_menu" ||
          k=="pdz_gyro_steam_driver" || k.starts_with("pdz_hdr_")) return false;
      for(auto p:{"Controller","Gyro","Gamepad","MenuPad","Extras","Camera","Visuals","Aiming","Gameplay","HUD","Cursor"})
        if(e.row.page==p) return k.starts_with("pdz_");
      return k=="pdz_fov" || k.starts_with("pdz_mouse_") || k.starts_with("keybind_");
    }
    bool ValidProfileValue(const Entry& e,const std::string& value) {
      if(e.row.kind==RowKind::kKeybind) {
        auto v=Unquote(value);
        if(v.size()>256 || rex::launcher::QuoteString(v)!=value)return false;
        if(v.empty())return true;
        std::string_view rest=v;
        for(int count=0;count<4;count++){
          auto comma=rest.find(',');
          auto key=rest.substr(0,comma);
          while(key.starts_with(" "))key.remove_prefix(1);
          while(key.ends_with(" "))key.remove_suffix(1);
          while(key.find('+')!=key.npos){
            auto mod=key.substr(0,key.find('+'));
            if(mod!="Ctrl"&&mod!="Control"&&mod!="Shift"&&mod!="Alt")return false;
            key.remove_prefix(mod.size()+1);
          }
          if(key.empty()||rex::ui::ParseVirtualKey(key)==rex::ui::VirtualKey::kNone)return false;
          if(comma==rest.npos)return true;
          rest.remove_prefix(comma+1);
        }
        return false;
      }
      if(std::ranges::any_of(e.row.choices,[&](auto& c){return rex::launcher::SameValue(c.value,value);}))return true;
      if(e.row.kind!=RowKind::kSlider)return false;
      auto v=rex::launcher::ValueNumber(value);
      return v && std::isfinite(*v) && *v>=e.row.min && *v<=e.row.max;
    }
  }
  bool Session::HasProfile(int slot) const {
    auto hardware=files_.File("hardware");
    std::error_code ec;
    if(!hardware || slot<1 || slot>3)return false;
    auto& available=profile_state_[slot-1];
    if(available<0)available=std::filesystem::is_regular_file(
        hardware->path.parent_path()/("reworked"+std::to_string(slot)+".toml"),ec);
    return available!=0;
  }
  bool Session::Profile(int slot,bool store) {
    if(slot<1 || slot>3 || !FlushAutoApply(true))return false;
    if(Dirty()){Message("Apply or discard pending changes first.");return false;}
    auto dir=files_.File("hardware")->path.parent_path();
    const auto name="reworked"+std::to_string(slot);
    rex::launcher::Settings profiles;
    profiles.Load(dir,{name});
    auto file=profiles.File(name);
    if(!file || !file->error.empty()){Message("Cannot read this preset.");return false;}
    if(!store && profiles.Get(name,"schema")!="1"){Message("Missing or incompatible preset.");return false;}
    auto draft=entries_;
    std::vector<rex::cvar::ConfigEdit> edits{{"schema","1"}};
    for(auto& e:draft){
      if(e.row.key=="pdz_reworked_preset"){e.current="\"custom\"";e.present=true;}
      if(!ProfileKey(e))continue;
      auto v=store?std::optional(e.current):profiles.Get(name,e.row.key);
      if(!v || !ValidProfileValue(e,*v)){Message("Check preset value for "+e.row.label);return false;}
      edits.push_back({e.row.key,*v});
      e.current=*v;e.present=true;
    }
    if(store){
      if(file->exists){
        std::error_code ec;
        std::filesystem::copy_file(file->path,dir/(name+".bak"),std::filesystem::copy_options::overwrite_existing,ec);
        if(ec){Message("Cannot back up the previous preset.");return false;}
      }
      const std::string blank;
      if(!profiles.Write(name,edits,message_,{},&blank))return false;
      profile_state_[slot-1]=1;
    }else{
      auto on=[&](const char* key){return profiles.Get(name,key)=="true";};
      if(file->values.size()!=edits.size() || (on("pdz_native_aim_assist")&&on("pdz_classic_aim_assist")) ||
         (on("pdz_classic_movement")&&on("pdz_modern_movement"))){Message("Conflicting or unknown preset values.");return false;}
      entries_.swap(draft);
      if(!Apply()){entries_.swap(draft);return false;}
      before_preset_.clear();
      UpdateChoices();
    }
    Message(std::string(store?"Saved preset ":"Loaded preset ")+std::to_string(slot)+(PendingRestart()?". Restart required.":""));
    return true;
  }
}
