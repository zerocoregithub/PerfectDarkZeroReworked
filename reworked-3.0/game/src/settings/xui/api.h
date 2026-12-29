#pragma once

#include <array>
#include <string>
#include <vector>
#include <rex/hook.h>

namespace pc_settings::xui
{
  std::string ReadText(const uint8_t *base, uint32_t address, size_t limit = 512);
  class Api
  {
  public:
    Api(PPCContext &ctx, uint8_t *base);
    ~Api();
    void Call(PPCFunc &function);
    uint32_t Wide(const std::string &text);
    std::string Text(uint32_t address, size_t limit = 512) const;
    std::string String(uint32_t handle, const std::string &property);
    bool String(uint32_t handle, const std::string &property, const std::string &text);
    bool Number(uint32_t handle, const std::string &property, float number);
    bool ReadNumber(uint32_t handle, const std::string &property, float &number);
    bool Boolean(uint32_t handle, const std::string &property, bool value);
    void Enlarge(uint32_t handle);
    bool ReadPosition(uint32_t handle, std::array<float, 3> &position);
    bool Position(uint32_t handle, const std::array<float, 3> &position);
    void Copy(uint32_t from, uint32_t to, const std::string &property);
    uint32_t Create(const std::string &class_name);
    void Destroy(uint32_t handle);
    bool Add(uint32_t parent, uint32_t child);
    uint32_t Object(uint32_t handle);
    uint32_t Parent(uint32_t handle);
    uint32_t Handle(uint32_t object);
    uint32_t Focus(uint32_t user);
    bool Focus(uint32_t handle, uint32_t user);
    std::vector<uint32_t> Children(uint32_t parent);
    std::vector<uint32_t> Tree(uint32_t root);
    void Style(uint32_t from, uint32_t to);
    rex::CallFrame frame;
    uint8_t *base;

  private:
    uint32_t Property(uint32_t handle, const std::string &property);
    bool Get(uint32_t handle, const std::string &property);
    bool Set(uint32_t handle, const std::string &property);
    void Clear();
    uint32_t value_, out_, stack_;
  };
}
