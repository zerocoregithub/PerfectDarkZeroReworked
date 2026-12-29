// Lazily attached input-only dialog. No permanent overlay/HUD or guest-memory
// polling on the presentation loop while this dialog is closed.
#include "pdz_input_dialog.h"
#include "pdz_input.h"
#include "pdz_slider.h"
#include "pdz_fov_math.h"
#include "game_constants.h"
#include "pdz_settings_layout.h"
#include "pdz_profile_snapshot.h"
#include "pdz_menu_pages.h"
#include "utils.h"
#include <rex/cvar.h>
#include <rex/runtime.h>
#include <rex/input/input_system.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/window.h>
#include <fstream>
#include <memory>
#include <string>
#if defined(_WIN32)
#include <windows.h>
#include "pdz_restart.h"
#endif

namespace pdz::input_ui {
namespace {
rex::ui::ImGuiDrawer* drawer=nullptr;
rex::input::InputSystem* Input() {
 auto* rt=rex::Runtime::instance();
 return rt?dynamic_cast<rex::input::InputSystem*>(rt->input_system()):nullptr;
}
toml::table Snapshot() {
 toml::table values;
 PDZ_SaveInputSettings(values);
 if(rex::cvar::GetFlagInfo("pdz_fov"))values.insert_or_assign("pdz_fov",rex::cvar::Query<double>("pdz_fov"));
 values.insert_or_assign("pdz_skip_intro",rex::cvar::Query<bool>("pdz_skip_intro"));
 for(const auto* flag:{"fullscreen","fullscreen_exclusive","pdz_dodge_roll","pdz_direct_mouse","pdz_reload_interact","pdz_hold_y_holster","pdz_modern_movement","pdz_fps60_unlock","vsync","pdz_classic_movement","pdz_unarmed_run_boost","pdz_classic_npc_durability","pdz_disable_warehouse_door_autoclose","pdz_weapon_accuracy","pdz_weapon_sway","pdz_free_aim","pdz_classic_aim_assist","pdz_custom_hud","pdz_custom_reticle","pdz_custom_scope"})
   if(rex::cvar::GetFlagInfo(flag))values.insert_or_assign(flag,rex::cvar::Query<bool>(flag));
 for(const auto* flag:{"pdz_weapon_bob_amount","pdz_viewmodel_horizontal_shift","pdz_viewmodel_vertical_shift","pdz_mouse_sensitivity","pdz_mouse_zoom_sensitivity_scale","pdz_mouse_zoom_compensation","pdz_movement_response","pdz_weapon_action_speed","pdz_npc_health_scale","pdz_free_aim_width","pdz_weapon_sway_strength"})
   if(rex::cvar::GetFlagInfo(flag))values.insert_or_assign(flag,rex::cvar::Query<double>(flag));
 values.insert_or_assign("swap_post_effect",rex::cvar::Query<std::string>("swap_post_effect"));
 values.insert_or_assign("resolution",rex::cvar::Query<std::string>("resolution"));
 values.insert_or_assign("resolution_scale",rex::cvar::Query<int32_t>("resolution_scale"));
 return values;
}
bool Store(const toml::table& values,const std::filesystem::path& path){
 auto temporary=path;temporary+=".tmp";
 std::error_code error;
 std::filesystem::create_directories(path.parent_path(),error);
 if(error)return false;
 {
   std::ofstream output(temporary,std::ios::binary|std::ios::trunc);
   if(!output)return false;
   output<<values;
   output.flush();
   if(!output)return false;
 }
#if defined(_WIN32)
 return MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
#else
 std::filesystem::rename(temporary,path,error);
 return !error;
#endif
}
bool Save(){
 const auto path=utils::SettingsDir()/"input.toml";
 toml::table saved;std::error_code error;
 const bool exists=std::filesystem::exists(path,error);if(error)return false;
 if(exists){try{saved=toml::parse_file(path.string());}catch(const toml::parse_error&){return false;}}
 // Editing supported controls must not erase settings belonging to deferred ports.
 return Store(pdz::profiles::MergeKnown(saved,Snapshot()),path);
}
std::filesystem::path UserSlot(int slot){return utils::SettingsDir()/("reworked-1.7-user-"+std::to_string(slot)+".toml");}
bool LoadSlot(int slot){
 try{return pdz::profiles::Apply(toml::parse_file(UserSlot(slot).string()),Snapshot(),[](const auto& key,const auto& value){return rex::cvar::SetFlagByName(key,value);});}
 catch(const toml::parse_error&){return false;}
}
void DeferredToggle() {
 if(auto* rt=rex::Runtime::instance();rt&&rt->display_window())
   rt->display_window()->app_context().CallInUIThreadDeferred([]{Toggle();});
}
class Dialog final:public rex::ui::ImGuiDialog {
 public:
 explicit Dialog(rex::ui::ImGuiDrawer* drawer):ImGuiDialog(drawer) {
   if(auto* input=Input())input->AddUIInputBlocker();
   PDZ_SetOverlayControllerCapture(true);
 }
 ~Dialog() override {
   PDZ_SetOverlayControllerCapture(false);
   if(auto* input=Input())input->RemoveUIInputBlocker();
 }
 void OnDraw(ImGuiIO& io)override {
   if(auto* input=Input()){
     rex::input::X_INPUT_STATE state{};
     input->GetStateForUI(0,&state);
   }
   // Events feed the next ImGui frame. Poll the physical pad, not the guest's
   // neutral state while the SDK UI blocker is held.
   io.ConfigFlags|=ImGuiConfigFlags_NavEnableGamepad|ImGuiConfigFlags_NavEnableKeyboard;
   pdz::ui::FeedOverlayPad(io,PDZ_OverlayController(),true);
   ImGui::SetNextWindowSize({800,640},ImGuiCond_FirstUseEver);
   bool open=true,changed=false;
   if(ImGui::Begin("Perfect Dark Zero settings",&open)){
     ImGui::TextWrapped("F8 or View + Menu closes settings. LB/RB changes pages. A edits; B cancels an edit. F4 retains all native graphics settings.");
     bool arrive=first_draw;
     first_draw=false;
     if(!PDZ_BindingCaptureActive()&&!ImGui::IsPopupOpen(nullptr,ImGuiPopupFlags_AnyPopupId)&&ImGui::GetCurrentContext()->ActiveId==0){
       const int direction=ImGui::IsKeyPressed(ImGuiKey_GamepadR1,false)?1:ImGui::IsKeyPressed(ImGuiKey_GamepadL1,false)?-1:0;
       if(direction){selected=pdz::ui::NextSettingsPage(selected,direction);select_page=true;arrive=true;}
     }
     if(ImGui::BeginTabBar("input-pages",ImGuiTabBarFlags_FittingPolicyScroll)){
       const int requested=select_page?selected:-1;
       const struct {const char* name;PDZ_InputPage page;} pages[]={
         {"Presets",PDZ_InputPage::Menus},{"Movement",PDZ_InputPage::Menus},
         {"Weapons",PDZ_InputPage::Menus},{"Aiming",PDZ_InputPage::Menus},
         {"HUD",PDZ_InputPage::Menus},{"Display",PDZ_InputPage::Menus},
         {"Mouse/keys",PDZ_InputPage::KeyboardMouse},{"Controller",PDZ_InputPage::Controller},
         {"Gyro",PDZ_InputPage::Gyro},{"Menus",PDZ_InputPage::Menus},
         {"Experimental",PDZ_InputPage::Menus},{"System",PDZ_InputPage::Menus}};
       static_assert(std::size(pages)==pdz::ui::SettingsPages.size());
       for(int index=0;index<pdz::ui::SettingsPageCount;++index){const auto& page=pages[index];if(ImGui::BeginTabItem(pdz::ui::SettingsPages[index],nullptr,requested==index?ImGuiTabItemFlags_SetSelected:0)){
         if(selected!=index){selected=index;arrive=true;}
         pdz::ui::BeginSettingsPage(page.name);
         if(arrive)pdz::ui::FocusNavigationHere();
         if(index==0){
           ImGui::SeparatorText("User presets");
           for(int slot=1;slot<=3;++slot){ImGui::PushID(slot);
             ImGui::Text("Slot %d",slot);ImGui::SameLine();
             if(ImGui::Button("Save preset")){
               if(!Store(Snapshot(),UserSlot(slot)))action_error="Could not save this user preset.";
               else action_error="User preset saved.";
             }
             ImGui::SameLine();if(ImGui::Button("Load preset")){
               if(LoadSlot(slot)){changed=true;action_error="User preset loaded.";}
               else action_error="Preset missing or invalid; previous settings retained.";
             }
             ImGui::PopID();
           }
           for(const auto& preset : {std::pair{"Vanilla controls",0},std::pair{"Classic Rare controls",1},std::pair{"Modernized controls",2}}){
             if(!ImGui::Button(preset.first))continue;
             toml::table values;
             PDZ_DefaultPresetBindings(values);
             const bool modern=preset.second!=0;
             values.insert_or_assign("pdz_classic_movement",preset.second==1);
             values.insert_or_assign("pdz_modern_movement",preset.second==2);
             for(const auto* key : {"pdz_dodge_roll","pdz_hold_y_holster","pdz_reload_interact","pdz_direct_mouse"})
               values.insert_or_assign(key,modern);
             values.insert_or_assign("pdz_stick_curve",modern?"relaxed":"original");
             values.insert_or_assign("pdz_weapon_action_speed",modern?1.5:1.0);
             values.insert_or_assign("pdz_weapon_accuracy",modern);
             if(!modern)values.insert_or_assign("pdz_gyro_mode","off");
             if(pdz::profiles::Apply(values,Snapshot(),[](const auto& key,const auto& value){return rex::cvar::SetFlagByName(key,value);}))changed=true;
             else action_error="Preset could not be applied.";
           }
           if(ImGui::Button("Restore default keyboard / controller bindings")){
             toml::table defaults;PDZ_DefaultPresetBindings(defaults);
             if(pdz::profiles::Apply(defaults,Snapshot(),[](const auto& key,const auto& value){return rex::cvar::SetFlagByName(key,value);}))changed=true;
             else action_error="Default bindings could not be applied; previous settings retained.";
           }
           bool skip=rex::cvar::Query<bool>("pdz_skip_intro");
           if(ImGui::Checkbox("Skip startup intros (next launch)",&skip))changed|=rex::cvar::SetFlagByName("pdz_skip_intro",skip?"true":"false");
         }
         if(index==5){
           using namespace GameConstants::PatchConstants;
           float fov=float(pdz::fov::Horizontal(rex::cvar::Query<double>("pdz_fov")));
           if(pdz::ui::SliderFloat("Horizontal FOV (16:9)",&fov,
                                   float(pdz::fov::Horizontal(kFovMin)),
                                   float(pdz::fov::Horizontal(kFovMax)),"%.0f degrees"))
             changed|=rex::cvar::SetFlagByName("pdz_fov",std::to_string(
                 std::clamp(pdz::fov::Vertical(fov),double(kFovMin),double(kFovMax))));
         }
         if(index==3){
           for(const auto& [label,key]:{std::pair{"First-person weapon sway","pdz_weapon_sway"},
                                        std::pair{"Hip-fire free aim","pdz_free_aim"},
                                        std::pair{"Classic aim assist","pdz_classic_aim_assist"}}){
             bool value=rex::cvar::Query<bool>(key);
             if(ImGui::Checkbox(label,&value))changed|=rex::cvar::SetFlagByName(key,value?"true":"false");
           }
           ImGui::TextWrapped("Free aim uses direct mouse, modern stick or gyro input.");
           float strength=float(rex::cvar::Query<double>("pdz_weapon_sway_strength"));
           if(pdz::ui::SliderFloat("Weapon sway strength",&strength,0.f,2.f,"%.2f"))
             changed|=rex::cvar::SetFlagByName("pdz_weapon_sway_strength",std::to_string(strength));
           float width=float(rex::cvar::Query<double>("pdz_free_aim_width"));
           if(pdz::ui::SliderFloat("Free aim width",&width,.12f,.50f,"%.2f"))
             changed|=rex::cvar::SetFlagByName("pdz_free_aim_width",std::to_string(width));
         }
         if(index==4){
           for(const auto& [label,key]:{std::pair{"Custom health and ammo","pdz_custom_hud"},
                                        std::pair{"Custom reticle","pdz_custom_reticle"},
                                        std::pair{"Custom scope markings","pdz_custom_scope"}}){
             bool value=rex::cvar::Query<bool>(key);
             if(ImGui::Checkbox(label,&value))changed|=rex::cvar::SetFlagByName(key,value?"true":"false");
           }
         }
         if(index==1||index==2||index==5){
           for(const auto& entry:{std::pair{"Unlock gameplay frame rate (60 FPS and above)","pdz_fps60_unlock"},
               std::pair{"X: reload first, then interact","pdz_reload_interact"},
               std::pair{"Hold Y to holster","pdz_hold_y_holster"},
               std::pair{"Reduced spread (supported weapons)","pdz_weapon_accuracy"},
               std::pair{"Modern walking response","pdz_modern_movement"},
               std::pair{"Classic movement (overrides Modern)","pdz_classic_movement"},
               std::pair{"Classic: extra holstered run boost","pdz_unarmed_run_boost"},
               std::pair{"Classic humanoid NPC durability","pdz_classic_npc_durability"},
               std::pair{"Keep identified warehouse doors open","pdz_disable_warehouse_door_autoclose"}}){
             const std::string_view key=entry.second;
             const int home=(key=="pdz_fps60_unlock"||key=="vsync")?5:(key=="pdz_reload_interact"||key=="pdz_hold_y_holster"||key=="pdz_weapon_accuracy")?2:1;
             if(index!=home)continue;
             bool value=rex::cvar::Query<bool>(entry.second);
             if(ImGui::Checkbox(entry.first,&value))changed|=rex::cvar::SetFlagByName(entry.second,value?"true":"false");
           }
         }
         if(index==1){
           float response=float(rex::cvar::Query<double>("pdz_movement_response"));
           if(pdz::ui::SliderFloat("Walking response",&response,1.f,8.f))changed|=rex::cvar::SetFlagByName("pdz_movement_response",std::to_string(response));
           ImGui::TextWrapped("Classic movement restores the forward run ramp and normalizes weapon-weight walking. NPC scaling affects only identified humanoid health loss, not armor or Joanna.");
         }
         if(index==1||index==2){
           for(const auto& entry:{std::pair{"Reload / draw / holster speed","pdz_weapon_action_speed"},std::pair{"NPC health fraction","pdz_npc_health_scale"}}){
             float value=float(rex::cvar::Query<double>(entry.second));const bool health=std::string_view(entry.second)=="pdz_npc_health_scale";
             if(index!=(health?1:2))continue;
             if(pdz::ui::SliderFloat(entry.first,&value,health?.25f:1.f,health?1.f:3.f))changed|=rex::cvar::SetFlagByName(entry.second,std::to_string(value));
           }
         }
         if(index==5){
           if(ImGui::BeginCombo("Anti-aliasing (next launch)",rex::cvar::Query<std::string>("swap_post_effect").c_str())){
             for(const auto* value:{"none","fxaa","fxaa_extreme","smaa"})if(ImGui::Selectable(value,rex::cvar::Query<std::string>("swap_post_effect")==value))changed|=rex::cvar::SetFlagByName("swap_post_effect",value);
             ImGui::EndCombo();
           }
           ImGui::TextWrapped("Anti-aliasing changes apply after restart. SMAA has an additional GPU cost.");
           const bool paced=rex::cvar::Query<bool>("vsync");int pacing=paced?0:1;
           if(ImGui::Combo("Gameplay pacing",&pacing,"Paced to guest refresh\0Uncapped (allows above 60 FPS)\0"))
             changed|=rex::cvar::SetFlagByName("vsync",pacing==0?"true":"false");
         }
#if PDZ_ENABLE_NATIVE_OPTIONS
         if(index==1){
           bool dodge=rex::cvar::Query<bool>("pdz_dodge_roll");
           if(ImGui::Checkbox("Dodge fatigue (1.6 / 1.3 / 1.0)",&dodge))changed|=rex::cvar::SetFlagByName("pdz_dodge_roll",dodge?"true":"false");
           ImGui::TextWrapped("Repeated rolls within two seconds step down the boost; 3.5 seconds restores it.");
         }
#endif
         if(index==2&&rex::cvar::GetFlagInfo("pdz_weapon_bob_amount")){
           for(const auto& entry:{std::pair{"Weapon bob amount","pdz_weapon_bob_amount"},std::pair{"Weapon horizontal angle","pdz_viewmodel_horizontal_shift"},std::pair{"Weapon vertical angle","pdz_viewmodel_vertical_shift"}}){
             float value=float(rex::cvar::Query<double>(entry.second));const bool bob=entry.second==std::string_view("pdz_weapon_bob_amount");
             if(pdz::ui::SliderFloat(entry.first,&value,bob?0.f:-.5f,bob?1.f:.5f))changed|=rex::cvar::SetFlagByName(entry.second,std::to_string(value));
           }
           ImGui::TextWrapped("Handling speed changes reload/draw/holster actions, not firing rate. These angle controls do not translate the weapon. Camera-relative XYZ position is under investigation.");
         }
         if(index==5){
           ImGui::SeparatorText("Display");
           int mode=rex::cvar::Query<bool>("fullscreen")?(rex::cvar::Query<bool>("fullscreen_exclusive")?2:1):0;
           if(ImGui::Combo("Window mode",&mode,"Windowed\0Borderless\0Fullscreen\0")){
             changed|=rex::cvar::SetFlagByName("fullscreen_exclusive",mode==2?"true":"false");
             changed|=rex::cvar::SetFlagByName("fullscreen",mode?"true":"false");
           }
           if(ImGui::BeginCombo("Output resolution (live)",rex::cvar::Query<std::string>("resolution").c_str())){
             for(const auto* value:{"720p","1080p","1440p","4k"})if(ImGui::Selectable(value,rex::cvar::Query<std::string>("resolution")==value))changed|=rex::cvar::SetFlagByName("resolution",value);
             ImGui::EndCombo();
           }
           int render_scale=rex::cvar::Query<int32_t>("resolution_scale");
           if(ImGui::SliderInt("Internal resolution scale (live)",&render_scale,1,4))changed|=rex::cvar::SetFlagByName("resolution_scale",std::to_string(render_scale));
             ImGui::TextWrapped("Live resolution changes can briefly disrupt rendering while resources update. Anti-aliasing still requires a restart; guest video-mode settings remain separate in F4.");
         }
         if(index==10)ImGui::TextWrapped("No GameCube renderer or parked experiments are enabled in this candidate.");
         if(index==6){
           bool direct=rex::cvar::Query<bool>("pdz_direct_mouse");
           if(ImGui::Checkbox("Direct mouse camera input",&direct))
             changed|=rex::cvar::SetFlagByName("pdz_direct_mouse",direct?"true":"false");
           ImGui::TextWrapped("Locktopus: move the mouse to position the probe; stop to hold it. Move back towards centre to reduce distance. A non-neutral controller stick or keyboard deflection takes priority.");
           for(const auto& entry:{std::pair{"Sensitivity","pdz_mouse_sensitivity"},
                                 std::pair{"ADS multiplier","pdz_mouse_zoom_sensitivity_scale"},
                                 std::pair{"Zoom compensation","pdz_mouse_zoom_compensation"}}){
             float value=float(rex::cvar::Query<double>(entry.second));
             if(pdz::ui::SliderFloat(entry.first,&value,entry.second==std::string_view("pdz_mouse_zoom_compensation")?0.f:.05f,
                 entry.second==std::string_view("pdz_mouse_sensitivity")?10.f:entry.second==std::string_view("pdz_mouse_zoom_compensation")?1.f:2.f))
               changed|=rex::cvar::SetFlagByName(entry.second,std::to_string(value));
           }
         }
         if(index>=6&&index<=9)PDZ_DrawInputTab(changed,page.page);
         ImGui::EndChild();ImGui::EndTabItem();
       }}
       select_page=false;
       ImGui::EndTabBar();
     }
     if(ImGui::Button("Close settings"))open=false;
     ImGui::SameLine();
     if(ImGui::Button("Exit game"))ImGui::OpenPopup("Exit game?");
     if(ImGui::BeginPopupModal("Exit game?",nullptr,ImGuiWindowFlags_AlwaysAutoResize)){
       ImGui::TextUnformatted("Exit Perfect Dark Zero?");
       if(ImGui::Button("Cancel"))ImGui::CloseCurrentPopup();
       ImGui::SetItemDefaultFocus();ImGui::SameLine();
       if(ImGui::Button("Exit")){
         ImGui::CloseCurrentPopup();
         if(auto* rt=rex::Runtime::instance();rt&&rt->display_window())
           rt->display_window()->app_context().CallInUIThreadDeferred([]{
             // Same listener/OnClosing path as taskbar close. Quitting the
             // message loop directly skips title termination and can deadlock.
             if(auto* current=rex::Runtime::instance();current&&current->display_window())current->display_window()->RequestClose();
           });
       }
       ImGui::EndPopup();
     }
#if defined(_WIN32)
     ImGui::SameLine();
     if(ImGui::Button("Restart game"))ImGui::OpenPopup("Restart game?");
     if(ImGui::BeginPopupModal("Restart game?",nullptr,ImGuiWindowFlags_AlwaysAutoResize)){
       ImGui::TextUnformatted("Restart Perfect Dark Zero? Unsaved mission progress will be lost.");
       if(ImGui::Button("Cancel"))ImGui::CloseCurrentPopup();
       ImGui::SetItemDefaultFocus();ImGui::SameLine();
       if(ImGui::Button("Restart")){
         if(pdz::lifecycle::Relaunch()){
           ImGui::CloseCurrentPopup();
           if(auto* rt=rex::Runtime::instance();rt&&rt->display_window())
             rt->display_window()->app_context().CallInUIThreadDeferred([]{
               if(auto* current=rex::Runtime::instance();current&&current->display_window())current->display_window()->RequestClose();
             });
         }else action_error="Could not launch the game again. The current game remains open.";
       }
       ImGui::EndPopup();
     }
#endif
     if(!action_error.empty())ImGui::TextWrapped("%s",action_error.c_str());
     if(!save_error.empty()){ImGui::SameLine();if(ImGui::Button("Retry save"))changed=true;}
     if(!save_error.empty())ImGui::TextWrapped("%s",save_error.c_str());
   }
   ImGui::End();
   if(changed)save_error=Save()?"":"Save failed: input.toml was not replaced. Settings are active for this session; retry after checking folder access.";
   if(!open)DeferredToggle();
 }
 private:std::string save_error,action_error;int selected=0;bool select_page=true,first_draw=true;
};
std::unique_ptr<Dialog> dialog;
}
void Init(rex::ui::ImGuiDrawer* value) {
 drawer=value;
 rex::ui::RegisterBind("bind_pdz_input","F8","Toggle Reworked input settings",[]{Toggle();});
 rex::ui::RegisterBind("bind_pdz_input_f11","F11","Toggle Reworked settings",[]{Toggle();});

}
bool IsOpen() { return dialog != nullptr; }
void Toggle() {
 if(!drawer)return;
 if(dialog)dialog.reset();else dialog=std::make_unique<Dialog>(drawer);
}
void Shutdown() {
 rex::ui::UnregisterBind("bind_pdz_input");
 rex::ui::UnregisterBind("bind_pdz_input_f11");
 dialog.reset();drawer=nullptr;
}
}
