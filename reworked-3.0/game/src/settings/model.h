#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "launcher/launcher_settings.h"

namespace pc_settings
{
  using rex::launcher::Choice;
  using rex::launcher::Row;
  using rex::launcher::RowKind;

  struct Entry
  {
    Row row;
    std::string saved, current, running;
    bool present = false, saved_present = false;
    bool Changed() const;
    bool Restart() const;
  };

  struct Capabilities
  {
    bool native = false;
    bool fsr3 = false, fsr4 = false, xess = false, dlss = false;
    bool fg3 = false, fg4 = false, dlss_fg = false;
    std::vector<Choice> resolutions;
    bool Allows(const std::string &condition) const;
  };

  // All session edits live on the guest XUI thread. Capture events are queued
  // separately by the host window listener and consumed by that thread.
  class Session
  {
  public:
    bool Begin(const std::filesystem::path &settings, const std::filesystem::path &schema,
               const Capabilities &caps);
    const std::vector<Entry> &Entries() const { return entries_; }
    const Entry &At(size_t index) const { return entries_.at(index); }
    bool Dirty() const;
    bool PendingRestart() const;
    bool Enabled(size_t index) const;
    std::string Reason(size_t index) const;
    std::string Help(size_t index) const;
    std::vector<size_t> Page(const std::string &name) const;
    size_t ValueIndex(size_t index) const;
    void Select(size_t index, size_t value);
    void SetBinding(size_t index, const std::string &value);
    bool Apply();
    bool Profile(int slot, bool store);
    bool HasProfile(int slot) const;
    bool FlushAutoApply(bool force = false);
    void Discard();
    bool Reset();
    const std::string &Message() const { return message_; }
    void Message(std::string text) { message_ = std::move(text); }

  private:
    void UpdateChoices();
    std::string Value(const std::string &key) const;
    bool Matches(const rex::launcher::Condition &condition) const;
    bool Save();
    // Only preset-owned values are previewed. Preserve unrelated edits.
    struct DraftValue { size_t index; std::string value; bool present; };
    std::vector<DraftValue> before_preset_;
    std::vector<Entry> entries_;
    rex::launcher::Settings files_;
    std::filesystem::path defaults_directory_;
    Capabilities caps_;
    void ScheduleApply();
    std::optional<std::chrono::steady_clock::time_point> save_due_;
    mutable int profile_state_[3]{-1,-1,-1};
    bool reset_draft_ = false;
    std::string message_;
  };

  std::vector<Row> Catalog(const std::filesystem::path &schema, const Capabilities &caps,
                           std::string &error);
  Capabilities ProbeCapabilities();
  std::filesystem::path SchemaDirectory();
  std::string Unquote(const std::string &value);
  // RegisterBind hotkeys match one key name, unlike keybind_* lists.
  bool SingleKeyBinding(const Row &row);
}
