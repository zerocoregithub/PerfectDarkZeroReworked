#pragma once
#if defined(_WIN32)
#include <windows.h>
#include <algorithm>
#include <string>
#include <vector>
namespace pdz::lifecycle {
inline constexpr wchar_t wait_key[]=L"PDZ_REWORKED_RESTART_PARENT";
// Only the child's environment receives the one-shot wait marker. No settings,
// machine environment or command-line overrides are changed.
inline bool Relaunch(){
 wchar_t exe[32768]{};const auto length=GetModuleFileNameW(nullptr,exe,32768);
 if(!length||length>=32768)return false;
 auto* inherited=GetEnvironmentStringsW();if(!inherited)return false;
 std::vector<std::wstring> entries;
 for(auto* p=inherited;*p;p+=wcslen(p)+1)
   if(_wcsnicmp(p,wait_key,wcslen(wait_key))||p[wcslen(wait_key)]!=L'=')entries.emplace_back(p);
 FreeEnvironmentStringsW(inherited);
 entries.emplace_back(std::wstring(wait_key)+L"="+std::to_wstring(GetCurrentProcessId()));
 std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){return _wcsicmp(a.c_str(),b.c_str())<0;});
 std::vector<wchar_t> environment;
 for(const auto& e:entries){environment.insert(environment.end(),e.begin(),e.end());environment.push_back(0);}
 environment.push_back(0);
 std::wstring command=GetCommandLineW();
 STARTUPINFOW start{};start.cb=sizeof start;PROCESS_INFORMATION process{};
 if(!CreateProcessW(exe,command.data(),nullptr,nullptr,FALSE,CREATE_UNICODE_ENVIRONMENT,
     environment.data(),nullptr,&start,&process))return false;
 CloseHandle(process.hThread);CloseHandle(process.hProcess);return true;
}
inline bool WaitForRestartParent(){
 wchar_t text[32]{};const auto n=GetEnvironmentVariableW(wait_key,text,32);
 SetEnvironmentVariableW(wait_key,nullptr); // cannot leak into another restart
 if(!n)return true;
 if(n>=32)return false;
 wchar_t* end=nullptr;const auto value=wcstoul(text,&end,10);
 if(!value||*end||value==GetCurrentProcessId())return false;
 HANDLE parent=OpenProcess(SYNCHRONIZE,FALSE,DWORD(value));
 if(!parent)return GetLastError()==ERROR_INVALID_PARAMETER; // already exited
 const auto result=WaitForSingleObject(parent,30000);CloseHandle(parent);
 return result==WAIT_OBJECT_0;
}
}
#endif
