#pragma once
#include <rex/memory/utils.h>
#include <bit>
#include <cstdint>
#if defined(_WIN32)
#include <windows.h>
#endif
namespace pdz {
struct Guest {
 uint8_t* base;
 // Opt-in only for leaf callbacks which do not invoke guest code, allocate,
 // change protections or yield ownership. Never retain this object across calls.
 struct ReadRegion {uintptr_t begin,end;};
 struct ReadCache {
   ReadRegion local[8];ReadRegion* regions=local;unsigned count=0,capacity=8;
   ReadCache() noexcept {} // unused slots are never read; don't clear them
   template<size_t N> explicit ReadCache(ReadRegion (&storage)[N]) noexcept:regions(storage),capacity(N){}
   ReadCache(const ReadCache&)=delete;ReadCache& operator=(const ReadCache&)=delete;
 };
 // Storage belongs only to the opted-in leaf callback. Baseline callers do
 // not construct/clear eight regions merely to keep reuse disabled.
 ReadCache* reads=nullptr;
 class ReadSpan {
  friend struct Guest;
  uint8_t* base_=nullptr;uint32_t address_=0;size_t bytes_=0;
  const Guest* owner_=nullptr;
  ReadSpan(const Guest* owner,uint32_t address,size_t bytes):base_(owner->base),address_(address),bytes_(bytes),owner_(owner){}
 public:
  ReadSpan()=default;
  explicit operator bool()const{return base_&&address_;}
  uint32_t Address()const{return address_;}
  bool IsFrom(uint8_t* base)const{return bool(*this)&&base_==base;}
  bool Contains(size_t offset,size_t bytes)const{return bool(*this)&&offset<=bytes_&&bytes<=bytes_-offset;}
  ReadSpan Follow(size_t offset,size_t bytes)const;
 };
 // Local to one native callback. This is a validated requested span, not a
 // persistent page cache or a promise of concurrent allocation lifetime.
 ReadSpan Read(uint32_t address,size_t bytes)const & {return Access(address,bytes)?ReadSpan(this,address,bytes):ReadSpan{};}
 ReadSpan Read(uint32_t,size_t)const && =delete;
 ReadSpan ReadPointer(uint32_t address,size_t bytes)const & {return Read(address,4).Follow(0,bytes);}
 ReadSpan ReadPointer(uint32_t,size_t)const && =delete;
 bool Access(uint32_t address,size_t bytes,bool write=false) const {
   if(!base||address<0x10000u||!bytes||bytes>UINT32_MAX-address)return false;
   const auto end=uintptr_t(base+address)+bytes;
   auto cursor=uintptr_t(base+address);
   while(cursor<end){
#if defined(_WIN32)
     // Same lifetime assumption as ReadSpan: a protection snapshot is not a
     // concurrent allocation lease. Writes always query Windows afresh.
     if(reads&&!write){
       bool reused=false;
       for(unsigned i=0;i<reads->count;++i){const auto& r=reads->regions[i];
         if(cursor>=r.begin&&cursor<r.end){cursor=r.end;reused=true;break;}}
       if(reused)continue;
     }
     // SDK QueryProtect returns the containing RegionSize, not the remaining
     // bytes from the query pointer. Inspect region bounds explicitly.
     MEMORY_BASIC_INFORMATION info{};
     if(!VirtualQuery(reinterpret_cast<void*>(cursor),&info,sizeof(info))||
        info.State!=MEM_COMMIT||(info.Protect&PAGE_GUARD))return false;
     const DWORD protection=info.Protect&0xFF;
     const bool writable=protection==PAGE_READWRITE||protection==PAGE_WRITECOPY||
         protection==PAGE_EXECUTE_READWRITE||protection==PAGE_EXECUTE_WRITECOPY;
     const bool readable=writable||protection==PAGE_READONLY||protection==PAGE_EXECUTE_READ;
     if(write?!writable:!readable)return false;
     const auto next=uintptr_t(info.BaseAddress)+info.RegionSize;
     if(reads&&!write&&next>cursor&&reads->count<reads->capacity)
       reads->regions[reads->count++]={uintptr_t(info.BaseAddress),next};
#else
     auto access=rex::memory::PageAccess::kNoAccess;
     size_t queried=1;
     if(!rex::memory::QueryProtect(reinterpret_cast<void*>(cursor),queried,access)||
        (int(access)&(write?2:1))==0)return false;
     const auto page=rex::memory::page_size();
     const auto next=cursor+(page-cursor%page);
#endif
     if(next<=cursor)return false;
     cursor=next;
   }
   return true;
 }
 uint32_t Word(uint32_t address) const {return rex::memory::load_and_swap<uint32_t>(base+address);}
 uint32_t Pointer(uint32_t address,size_t bytes=4) const {
   if(!Access(address,4))return 0;
   const auto p=Word(address);return Access(p,bytes)?p:0;
 }
 float Float(uint32_t address)const{return std::bit_cast<float>(Word(address));}
 void Store(uint32_t address,uint32_t value)const {rex::memory::store_and_swap<uint32_t>(base+address,value);}
 void StoreFloat(uint32_t address,float value)const{Store(address,std::bit_cast<uint32_t>(value));}
};
inline Guest::ReadSpan Guest::ReadSpan::Follow(size_t offset,size_t bytes)const{
 if(!Contains(offset,4))return {};
 // Span must not outlive its Guest owner. Every target still passes Access;
 // opt-in leaf callbacks may reuse its local readable-region snapshot.
 return owner_->Read(owner_->Word(address_+uint32_t(offset)),bytes);
}
}
