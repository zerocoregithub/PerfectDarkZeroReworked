#include "api.h"

#include <cstring>
#include <rex/ppc/stack.h>
#include <rex/string/utf8.h>
#include "../../guest_memory.h"

REX_EXTERN(sub_8276BA98); // property id
REX_EXTERN(sub_8276FBC8); // get property
REX_EXTERN(sub_8276FCC8); // set property
REX_EXTERN(sub_82785380); // propval set string
REX_EXTERN(sub_82785160); // propval clear

namespace pc_settings::xui
{
  Api::Api(PPCContext &ctx, uint8_t *b) : frame(ctx), base(b)
  {
    const uint8_t zero[24]{};
    value_ = rex::ppc::stack_push(frame.ctx, base, zero, sizeof(zero));
    out_ = rex::ppc::stack_push<uint32_t>(frame.ctx, base, 0);
    stack_ = frame.ctx.r1.u32;
  }
  Api::~Api() { Clear(); }

  void Api::Call(PPCFunc &function)
  {
    // Guest callees own the PPC linkage/argument spill area at r1. Keep it
    // below our strings/propvals, including for leaf functions using r1+20.
    const uint32_t saved = frame.ctx.r1.u32;
    rex::ppc::stack_bounds_check(frame.ctx, base, saved - 128);
    frame.ctx.r1.u32 = saved - 128;
    function(frame.ctx, base);
    frame.ctx.r1.u32 = saved;
  }

  uint32_t Api::Wide(const std::string &text)
  {
    const auto wide = rex::string::to_utf16(text);
    std::vector<uint8_t> bytes((wide.size() + 1) * 2, 0);
    for (size_t i = 0; i < wide.size(); ++i)
    {
      bytes[i * 2] = uint8_t(wide[i] >> 8);
      bytes[i * 2 + 1] = uint8_t(wide[i]);
    }
    return rex::ppc::stack_push(frame.ctx, base, bytes.data(), uint32_t(bytes.size()));
  }

  std::string Api::Text(uint32_t address, size_t limit) const
  {
    return ReadText(base, address, limit);
  }

  std::string ReadText(const uint8_t *base, uint32_t address, size_t limit)
  {
    std::u16string result;
    for (size_t i = 0; address && i < limit && guest::Readable(address + uint32_t(i * 2), 2); ++i)
    {
      const auto c = guest::Load16(base, address + uint32_t(i * 2));
      if (!c) break;
      result += char16_t(c);
    }
    return rex::string::to_utf8(result);
  }

  uint32_t Api::Property(uint32_t handle, const std::string &name)
  {
    frame.ctx.r1.u32 = stack_;
    guest::Store32(base, out_, UINT32_MAX);
    frame.ctx.r3.u64 = handle;
    frame.ctx.r4.u64 = Wide(name);
    frame.ctx.r5.u64 = out_;
    Call(sub_8276BA98);
    frame.ctx.r1.u32 = stack_;
    return int32_t(frame.ctx.r3.u32) < 0 ? UINT32_MAX : guest::Load32(base, out_);
  }

  void Api::Clear()
  {
    frame.ctx.r1.u32 = stack_;
    frame.ctx.r3.u64 = value_;
    Call(sub_82785160);
    std::memset(base + value_, 0, 20);
  }

  bool Api::Get(uint32_t handle, const std::string &name)
  {
    Clear();
    auto id = Property(handle, name);
    if (id == UINT32_MAX) return false;
    frame.ctx.r3.u64 = handle;
    frame.ctx.r4.u64 = id;
    frame.ctx.r5.u64 = 0;
    frame.ctx.r6.u64 = value_;
    Call(sub_8276FBC8);
    return int32_t(frame.ctx.r3.u32) >= 0;
  }

  bool Api::Set(uint32_t handle, const std::string &name)
  {
    auto id = Property(handle, name);
    if (id == UINT32_MAX) return false;
    frame.ctx.r3.u64 = handle;
    frame.ctx.r4.u64 = id;
    frame.ctx.r5.u64 = 0;
    frame.ctx.r6.u64 = value_;
    Call(sub_8276FCC8);
    return int32_t(frame.ctx.r3.u32) >= 0;
  }

  std::string Api::String(uint32_t handle, const std::string &name)
  {
    std::string text;
    if (Get(handle, name) && guest::Load32(base, value_) == 5)
      text = Text(guest::Load32(base, value_ + 4));
    Clear();
    return text;
  }

  bool Api::String(uint32_t handle, const std::string &name, const std::string &text)
  {
    Clear();
    frame.ctx.r3.u64 = value_;
    frame.ctx.r4.u64 = Wide(text);
    Call(sub_82785380);
    frame.ctx.r1.u32 = stack_;
    const bool ok = Set(handle, name);
    Clear();
    return ok;
  }

  bool Api::Number(uint32_t handle, const std::string &name, float number)
  {
    if (!Get(handle, name)) return false;
    const auto type = guest::Load32(base, value_);
    if (type == 4) guest::StoreF(base, value_ + 4, number);
    else if (type == 2 || type == 3) guest::Store32(base, value_ + 4, uint32_t(number));
    else { Clear(); return false; }
    const bool ok = Set(handle, name);
    Clear();
    return ok;
  }

  bool Api::ReadNumber(uint32_t handle, const std::string &name, float &number)
  {
    if (!Get(handle, name)) return false;
    const auto type = guest::Load32(base, value_);
    const bool ok = type == 2 || type == 3 || type == 4;
    if (type == 4) number = guest::LoadF(base, value_ + 4);
    else if (ok) number = float(int32_t(guest::Load32(base, value_ + 4)));
    Clear();
    return ok;
  }

  bool Api::Boolean(uint32_t handle, const std::string &name, bool value)
  {
    if (!Get(handle, name)) return false;
    guest::Store32(base, value_ + 4, value ? 1 : 0);
    const bool ok = Set(handle, name);
    Clear();
    return ok;
  }

  bool Api::ReadPosition(uint32_t handle, std::array<float, 3> &position)
  {
    const bool ok = Get(handle, "Position") && guest::Load32(base, value_) == 7;
    if (ok)
      for (uint32_t i = 0; i < 3; ++i) position[i] = guest::LoadF(base, value_ + 4 + i * 4);
    Clear();
    return ok;
  }

  void Api::Enlarge(uint32_t handle)
  {
    if(Get(handle,"Scale") && guest::Load32(base,value_)==7){
      for(auto offset:{4,8})guest::StoreF(base,value_+offset,1.10f*guest::LoadF(base,value_+offset));
      Set(handle,"Scale");
    }
    Clear();
  }

  bool Api::Position(uint32_t handle, const std::array<float, 3> &position)
  {
    Clear();
    guest::Store32(base, value_, 7);
    for (uint32_t i = 0; i < 3; ++i) guest::StoreF(base, value_ + 4 + i * 4, position[i]);
    return Set(handle, "Position");
  }

  void Api::Copy(uint32_t from, uint32_t to, const std::string &property)
  {
    if (Get(from, property)) Set(to, property);
    Clear();
  }
}
