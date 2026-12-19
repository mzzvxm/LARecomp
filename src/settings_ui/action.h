#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larecomp::settings_ui {

struct ReservedBinding;
struct CatalogStamp;

int DumpSettingsUi(std::optional<std::string_view> output);
void RefreshSettingsUi();
std::string TakeSettingsUiRefreshError();
// The title calls this only after its scancode table and shortcut settings exist.
// Updates the catalog for this exact executable; it leaves any other file alone.
bool PublishKeyboardAvailability(const std::vector<std::string>& unsupported,
                                 const std::vector<std::string>& reserved,
                                 const std::vector<ReservedBinding>& reserved_bindings,
                                 CatalogStamp& published_stamp);

}  // namespace larecomp::settings_ui
