#include "model.h"

#include <map>
#include <rex/cvar.h>

namespace pc_settings
{
  bool Session::Save()
  {
    // Revalidate both files at Apply: don't recreate a config removed while
    // the menu was open, or overwrite a malformed external edit.
    const auto directory = files_.File("hardware")->path.parent_path();
    files_.Load(directory, {"hardware", "mapping"}, true);
    if (!files_.Validate({"hardware", "mapping"}, message_)) return false;
    using rex::cvar::ConfigEdit;
    std::map<std::string, std::vector<ConfigEdit>> edits;
    std::map<std::string, std::vector<std::string>> removals;
    std::map<std::string, std::string> snapshots;
    std::map<std::string, std::vector<ConfigEdit>> undo_edits;
    std::map<std::string, std::vector<std::string>> undo_removals;
    for (const auto &e : entries_)
    {
      if (!e.Changed()) continue;
      if (!rex::cvar::GetFlagInfo(e.row.key))
      {
        message_ = "Setting is unavailable: " + e.row.key;
        return false;
      }
      auto &changes = edits[e.row.file];
      if (e.present) changes.push_back({e.row.key, e.current});
      else removals[e.row.file].push_back(e.row.key);
      if (const auto previous = files_.Get(e.row.file, e.row.key))
        undo_edits[e.row.file].push_back({e.row.key, *previous});
      else
        undo_removals[e.row.file].push_back(e.row.key);
      // Reset can remove lines. Preserve the complete pre-Apply file so a
      // rollback also restores their comments, positions and line endings.
      snapshots.try_emplace(e.row.file, files_.File(e.row.file)->text);
    }
    std::map<std::string, std::string> written;
    auto rollback = [&]
    {
      for (const auto &[file, ours] : written)
      {
        rex::launcher::Settings disk;
        disk.Load(directory, {file}, true);
        const auto *current = disk.File(file);
        std::string error;
        // The whole snapshot only while the file is still exactly what Apply
        // wrote; otherwise undo just our keys and keep the external edit.
        const bool ok = current && current->error.empty() && current->text == ours
            ? disk.Write(file, {}, error, {}, &snapshots.at(file))
            : disk.Write(file, undo_edits[file], error, undo_removals[file]);
        if (!ok) message_ += " Rollback failed: " + error;
      }
    };
    for (const auto &[file, changes] : edits)
    {
      if (!files_.Write(file, changes, message_, removals[file])) { rollback(); return false; }
      written.emplace(file, files_.File(file)->text);
    }
    struct Applied { std::string key, previous, value; };
    std::vector<Applied> applied;
    for (const auto &e : entries_)
    {
      if (!e.Changed() || e.Restart()) continue;
      const auto previous = rex::cvar::GetFlagByName(e.row.key);
      // A file edit (e.g. making a default explicit) can leave the live
      // value unchanged. Avoid invoking its change callbacks in that case.
      const auto next = Unquote(e.current);
      if (previous == next) continue;
      if (!rex::cvar::SetFlagByName(e.row.key, next))
      {
        message_ = "Couldn't apply " + e.row.label + ". Changes were rolled back.";
        for (auto it = applied.rbegin(); it != applied.rend(); ++it)
        {
          // Leave values changed elsewhere (F4) since this Apply.
          if (rex::cvar::GetFlagByName(it->key) != it->value) continue;
          if (!rex::cvar::SetFlagByName(it->key, it->previous))
            message_ += " Couldn't restore " + it->key + ".";
        }
        rollback();
        return false;
      }
      applied.push_back({e.row.key, previous, rex::cvar::GetFlagByName(e.row.key)});
    }
    return true;
  }

  bool Session::Apply()
  {
    save_due_.reset();
    if (!Dirty()) { reset_draft_ = false; message_ = "No changes to apply."; return true; }
    if (!Save()) return false;
    reset_draft_ = false;
    before_preset_.clear();
    for (auto &entry : entries_)
    {
      if (!entry.Changed()) continue;
      entry.saved = entry.current;
      entry.saved_present = entry.present;
      if (!entry.Restart()) entry.running = entry.current;
    }
    message_ = PendingRestart() ? "Saved. Some settings take effect after restarting the game."
                                : "Settings applied and saved.";
    return true;
  }
}
