#pragma once
// The pop-up shown at every start on the compatibility renderer (gpu/renderer_fallback.h has its words). Drawn like the save picker, for a
// controller, the keyboard and the mouse.

#include <functional>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp {

// `can_go_back`: false where a launch option chose the renderer, then only "Continue anyway" is offered. `answer` gets true for "Use the
// normal renderer"; it is called once, from the dialog's draw.
void ShowRendererNotice(rex::ui::IUISystem& ui, bool can_go_back, std::function<void(bool)> answer);

}  // namespace larecomp
