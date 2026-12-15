#pragma once

#include <rex/app_info.h>
#include <rex/module.h>

namespace larecomp::settings_ui {

// The system modules need app information during Connect even for metadata collection.
class CatalogAppInfo final : public rex::Module, public rex::IAppInfo {
public:
    REX_MODULE_NAME("settings-ui")
    REX_SERVES(::rex::IAppInfo)
    REX_NEEDS()

private:
    const rex::AppSysRequirements& GetRequirements() const override { return requirements_; }
    std::string_view GetAppName() const override { return "larecomp"; }
    const rex::AppSysRequirements requirements_{rex::GraphicsFamily::kXenos};
};

}  // namespace larecomp::settings_ui
