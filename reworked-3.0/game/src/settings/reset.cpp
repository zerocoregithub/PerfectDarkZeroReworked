#include "model.h"

#include <rex/cvar.h>

namespace pc_settings
{
  bool Session::Reset()
  {
    // Like Launcher, reset from the release snapshots, including absent keys.
    // Validate both snapshots before changing any part of the draft.
    rex::launcher::Settings defaults;
    defaults.Load(defaults_directory_, {"hardware", "mapping"}, true);
    std::string error;
    if (!defaults.Validate({"hardware", "mapping"}, error))
    {
      message_ = "Can't reset: " + error;
      return false;
    }
    save_due_.reset();
    reset_draft_ = true;
    before_preset_.clear();
    for (auto &entry : entries_)
    {
      const auto *flag = rex::cvar::GetFlagInfo(entry.row.key);
      if (!flag || entry.row.disabled) continue;
      const auto value = defaults.Get(entry.row.file, entry.row.key);
      const auto fallback = flag->type == rex::cvar::FlagType::String
          ? rex::launcher::QuoteString(flag->default_value) : flag->default_value;
      entry.current = value.value_or(fallback);
      entry.present = value.has_value();
    }
    UpdateChoices();
    message_ = "PC settings restored from release defaults. Select Apply to save.";
    return true;
  }
}
