#pragma once
#include <atomic>
#include <cstdint>
namespace pdz::cover {
inline std::atomic<bool> enabled{};
inline bool Enabled(){return enabled.load(std::memory_order_relaxed);}
void Branch(uint32_t,uint32_t);
void Compose(uint8_t*,uint32_t,uint32_t);
void Ray(uint8_t*,uint32_t,uint32_t,uint32_t,double&,double&,double&);
void Resolve(uint8_t*,uint32_t,uint32_t);
void Cursor(uint32_t,uint32_t,double&,double&);
}
