#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "../model.h"

namespace pc_settings::xui
{
  constexpr size_t kPageSize = 6;
  constexpr size_t kMaxRows = 10;
  inline constexpr std::array kSections = {"Display", "Graphics", "Controls", "Game", "Reworked", "Controller", "Gyro"};
  constexpr size_t kRootActions = 3;
  // Owner zero selects descriptions for standalone menu entries.
  constexpr size_t kExitGameInfo = 1;
  enum class PageKind { kRoot, kSection, kSlider, kBinding, kConfirm };
  struct Page
  {
    PageKind kind = PageKind::kRoot;
    std::string section;
    size_t entry = 0, offset = 0;
  };
  struct Item
  {
    std::string label, route, help;
    bool enabled = true;
    std::string value;
    std::optional<size_t> selection;
    bool operator==(const Item &) const = default;
  };
  struct PageContent
  {
    std::string title, help;
    std::vector<Item> items;
  };
  std::string Route(const std::string &name);
  PageContent Describe(const Page &page, const Session &session, bool paused);
  bool ParsePage(const std::string &route, Page &page);
  std::string ValueLabel(const Entry &entry);
  std::string Upper(std::string text);
  std::string ActionRoute(uint32_t scene, const std::string &action);
  bool ParseAction(const std::string &route, uint32_t &scene, std::string &action);
  std::string InfoRoute(uint32_t scene, size_t slot);
  bool ParseInfo(const std::string &route, uint32_t &scene, size_t &slot);
  void StepPage(Page &page, size_t count, bool next);
}
