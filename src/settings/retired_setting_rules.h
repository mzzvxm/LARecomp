#pragma once

#include <string_view>
#include <utility>

namespace larecomp::settings::retired {

template <typename Source, typename Value, typename SetDefault>
bool ResetConfigValue(Source source, Source config_source, const Value& default_value, SetDefault&& set_default) {
  if (source != config_source) return false;
  return static_cast<bool>(std::forward<SetDefault>(set_default)(default_value));
}

inline constexpr std::string_view kRetiredContactSetting = "mcla_gpu_contact_shadows";

template <typename Source, typename Value, typename SetNamedDefault>
bool ResetContactChoice(Source source, Source config_source, const Value& default_value, SetNamedDefault&& set_default) {
  return ResetConfigValue(source, config_source, default_value, [&](const Value& value) {
    return std::forward<SetNamedDefault>(set_default)(kRetiredContactSetting, value);
  });
}

}  // namespace larecomp::settings::retired
