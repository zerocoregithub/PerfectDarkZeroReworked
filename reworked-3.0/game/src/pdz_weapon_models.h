#pragma once
#include <cstdint>
#include <cstring>
#include <span>

namespace pdz::models {
struct Strip {
  uint32_t offset, indices, fingerprint;
};

// Relative to the expanded .gpu section. Identify a whole FP mesh by all
// selected strips together. Adjacent strips share buffers with the attachments.
inline constexpr Strip kP9p[] = {
    {0x1fce0, 1557, 0x4e9f71dau}, {0x31a80, 1465, 0xac39cae5u},
    {0x32600, 875, 0x890fabe6u}, {0x32ce0, 717, 0x8b960475u},
    {0x33c20, 8, 0xf4c069ddu}, {0x33c40, 61, 0x7c06ac39u},
    {0x33cc0, 28, 0xcc006149u}, {0x33f40, 33, 0x6d76c53cu},
    {0x342c0, 33, 0x825b73c2u}, {0x39000, 779, 0x755013cdu},
    {0x39b60, 90, 0xc86cb48cu},
};
inline constexpr Strip kRcp[] = {{0x25800, 964, 0xe39e9f73u}};

inline uint32_t Word(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// TU0 sub_826CAE38 calls sub_826CB850 after successful section reads.
// The latter restores the leading bytes split across aligned I/O buffers.
// Only use the finalized, uncompressed section before ownership passes on.
template <class Map>
bool Simplify(uint32_t loader, Map map) {
  auto* state = map(loader, 4u, false);
  if (!state) return false;
  auto* h = map(Word(state), 0xb8u, false);
  if (!h || std::memcmp(h, "CAFF28.01.05.0031", 17) || h[61] != 3 ||
      Word(h + 56) != 384 || std::memcmp(h + 104, ".gpu", 4)) return false;
  const auto* section = h + 104;
  const uint32_t size = Word(section + 16);
  if (Word(section + 36) != size) return false;
  std::span<const Strip> strips;
  // Some missions bundle the same first-person mesh inside their own GPU
  // section. Never scan those large sections or relax the per-strip checks.
  struct Package { uint32_t data, gpu, tail, mesh; };
  static constexpr Package pistols[] = {
    {0x97814,0x154000,0x4b80,0},
    {0x1c25b80,0xadd5000,0x9a3b4,0x880c000},
    {0x1b1e8d4,0xa699000,0x83b08,0x7654000},
    {0x18fe2a8,0xb8e5000,0xf8950,0x7a2c000},
    {0xfa6488,0x7f5f000,0x57700,0x5fbb000},
    {0x1b58c78,0xa676000,0xa8ef8,0x80ce000},
    {0x171fedc,0xa50f000,0xdff14,0x78bc000},
  };
  uint32_t mesh = 0;
  if (size == 0x144000 && Word(h + 80) == 0x8280c && Word(h + 160) == 0x2e38) {
    strips = kRcp;
  } else {
    for (const auto& pkg : pistols) {
      if (size == pkg.gpu && Word(h + 80) == pkg.data && Word(h + 160) == pkg.tail) {
        mesh = pkg.mesh;
        strips = kP9p;
        break;
      }
    }
    if (strips.empty()) return false;
  }

  const uint64_t address = uint64_t(Word(section + 20)) + Word(section + 24);
  if (!Word(section + 20) || address + size > 0x100000000ull) return false;
  const auto& last = strips.back();
  const auto first = strips.front().offset;
  if (uint64_t(mesh) + last.offset + 2 * last.indices > size) return false;
  auto* gpu = map(uint32_t(address + mesh + first), last.offset + 2 * last.indices - first, true);
  if (!gpu) return false;
  for (const auto& s : strips) {
    const auto* p = gpu + (s.offset - first);
    uint32_t hash = 2166136261u;
    for (uint32_t j = 0; j < 2 * s.indices; ++j) hash = (hash ^ p[j]) * 16777619u;
    if (hash != s.fingerprint) return false;
  }
  // Repeating a valid index collapses the strip without changing the draw,
  // vertex buffers, shader state, animation, or neighboring geometry.
  for (const auto& s : strips) {
    auto* p = gpu + (s.offset - first);
    for (uint32_t j = 2; j < 2 * s.indices; j += 2) {
      p[j] = p[0];
      p[j + 1] = p[1];
    }
  }
  return true;
}
}  // namespace pdz::models
