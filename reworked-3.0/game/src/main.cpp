// perfectdarkzerorecomp - ReXGlue Recompiled Project

#include "generated/default/perfectdarkzerorecomp_init.h"

#include "perfectdarkzerorecomp_app.h"

REX_DEFINE_APP(perfectdarkzerorecomp, PerfectdarkzerorecompApp::Create)

#ifdef _WIN32
#include <windows.h>
namespace {
  // The replacement waits before the app can open the same settings or saves.
  const bool wait_for_restart = [] {
    wchar_t pid[24]{};
    auto n=GetEnvironmentVariableW(L"PDZR_RESTART_PARENT",pid,24);
    if(!n || n>=24)return false;
    SetEnvironmentVariableW(L"PDZR_RESTART_PARENT",nullptr);
    auto parent=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,wcstoul(pid,nullptr,10));
    if(!parent)return false;
    wchar_t path[32768]{},self[32768]{};
    DWORD len=32768,code=1;
    bool same=QueryFullProcessImageNameW(parent,0,path,&len) && GetModuleFileNameW(nullptr,self,32768) && !_wcsicmp(self,path);
    if(same && (WaitForSingleObject(parent,60000)!=WAIT_OBJECT_0 || !GetExitCodeProcess(parent,&code) || code))ExitProcess(1);
    CloseHandle(parent);
    return same;
  }();
}
#endif
bool QueueReworkedRestart(){
#ifdef _WIN32
  static bool pending=false;
  if(pending)return false;
  std::wstring exe(32768,0),args=GetCommandLineW();
  auto n=GetModuleFileNameW(nullptr,exe.data(),32768);
  if(!n || n>=32768)return false;
  auto env=GetEnvironmentStringsW();
  if(!env)return false;
  std::wstring child;
  for(auto p=env;*p;p+=wcslen(p)+1)child.append(p,wcslen(p)+1);
  FreeEnvironmentStringsW(env);
  child+=L"PDZR_RESTART_PARENT="+std::to_wstring(GetCurrentProcessId());
  child.push_back(0);
  STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
  if(!CreateProcessW(exe.data(),args.data(),nullptr,nullptr,FALSE,CREATE_UNICODE_ENVIRONMENT,
                     child.data(),nullptr,&si,&pi))return false;
  CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
  return pending=true;
#else
  return false;
#endif
}
