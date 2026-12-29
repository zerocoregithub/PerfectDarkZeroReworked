#pragma once
#include <toml++/toml.hpp>
#include <optional>
#include <string>
#include <vector>
namespace pdz::profiles {
// Preserve keys from deferred versions when saving currently supported controls.
// Presets still use the explicit allowlist in Apply, not this merged table.
inline toml::table MergeKnown(const toml::table& saved,const toml::table& active){
 toml::table merged=saved;
 for(const auto& [key,node]:active)merged.insert_or_assign(key.str(),node);
 return merged;
}
inline std::optional<std::string> Scalar(const toml::node& n){
 if(n.is_string())return *n.value<std::string>();
 if(n.is_boolean())return *n.value<bool>()?"true":"false";
 if(n.is_integer())return std::to_string(*n.value<int64_t>());
 if(n.is_floating_point())return std::to_string(*n.value<double>());
 return {};
}
// Only settings owned by this menu can be loaded. Unknown keys/types fail before
// changes. A rejected value restores the prior values rather than leaving half
// a controller layout applied. Run only on explicit UI action, never per frame.
template<class Set> bool Apply(const toml::table& wanted,const toml::table& current,Set set){
 struct Change{std::string name,value,previous;};std::vector<Change> changes;
 for(const auto& [key,node]:wanted){const auto* old=current.get(key.str());
  if(!old||old->type()!=node.type())return false;
  const auto value=Scalar(node),previous=Scalar(*old);if(!value||!previous)return false;
  changes.push_back({std::string(key.str()),*value,*previous});
 }
 for(size_t i=0;i<changes.size();++i)if(!set(changes[i].name,changes[i].value)){
  for(size_t j=0;j<=i;++j)set(changes[j].name,changes[j].previous);return false;
 }return true;
}
}
