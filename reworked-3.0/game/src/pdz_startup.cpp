// Optional TU0 intro skip. Hooks only identified startup call sites, never
// blanket-disable movies or replace the frontend initialization function.
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/memory/utils.h>
#include <cstdint>

REXCVAR_DEFINE_BOOL(pdz_skip_intro,true,"Gameplay","Skip startup intro videos (next launch)");

namespace {
constexpr uint32_t kVideo=0x82E2E794u;
constexpr uint32_t kFrontend=0x82D6B2B0u;
bool WordAccess(uint8_t* base,uint32_t address,bool writable=false) {
 if(!base||address<0x10000||address>UINT32_MAX-4||(address&3))return false;
 size_t length=4;
 auto access=rex::memory::PageAccess::kNoAccess;
 return rex::memory::QueryProtect(base+address,length,access)&&
     (int(access)&(writable?2:1))!=0;
}
uint32_t Read(uint8_t* base,uint32_t address){
 return rex::memory::load_and_swap<uint32_t>(base+address);
}
bool SkipOptionalStartup(PPCContext& ctx,uint8_t* base) {
 // Startup's optional video handle is a caller stack output, read into r31.
 // Returning a null handle preserves its existing cleanup/flag/state path.
 if(ctx.lr!=0x826173BCu||!rex::cvar::Query<bool>("pdz_skip_intro")||
    !WordAccess(base,ctx.r4.u32,true))return false;
 rex::memory::store_and_swap<uint32_t>(base+ctx.r4.u32,0);
 ctx.r3.u64=0;return true;
}
bool SkipMainStartup(PPCContext& ctx,uint8_t* base) {
 if(!rex::cvar::Query<bool>("pdz_skip_intro")||
    !WordAccess(base,kVideo)||Read(base,kVideo)!=0)return false;
 const bool boot=ctx.lr==0x826173CCu&&ctx.r3.u32==0x820CD6D4u;
 const bool frontend=ctx.lr==0x822262B4u&&ctx.r3.u32==0x82098800u;
 if(!boot&&!frontend)return false;
 if(frontend){
   // Verify the caller's state pointer against its actual frontend owner.
   // State 3's native null-video branch initializes the title/frontend next.
   if(!WordAccess(base,kFrontend))return false;
   const auto owner=Read(base,kFrontend);
   if(owner<0x10000u||owner>UINT32_MAX-12||ctx.r27.u32!=owner+8||
      !WordAccess(base,owner+8,true)||Read(base,owner+8)!=2)return false;
   rex::memory::store_and_swap<uint32_t>(base+owner+8,3);
 }
 // Global is already null. The native video presentation and completion
 // routines explicitly handle it; retain both calls and all notifications.
 ctx.r3.u64=0;return true;
}
}

#if !defined(PDZ_STARTUP_TEST)
REX_EXTERN(__imp__sub_821ED078);
REX_HOOK_RAW(sub_821ED078){
 if(!SkipOptionalStartup(ctx,base))__imp__sub_821ED078(ctx,base);
}
REX_EXTERN(__imp__sub_823975C0);
REX_HOOK_RAW(sub_823975C0){
 if(!SkipMainStartup(ctx,base))__imp__sub_823975C0(ctx,base);
}
#endif
