#pragma once

namespace larecomp {
template <typename Online, typename Query>
void PollOnlineToast(bool wanted, bool due, Online online, Query query) {
    if (wanted && due && online()) query();
}
}  // namespace larecomp
