#pragma once

#include <string_view>

#include "../rate_my_ride/rmr_net.h"

namespace larecomp::xb {

// The only destination is https://360.xb.live. Unit tests substitute a recording transport.
rmr::net::PostResult Send(std::string_view path, std::string_view body, std::string_view token,
                          std::string_view key = {});

rmr::net::PostResult SendSession(std::string_view method, std::string_view path, std::string_view body,
                                 std::string_view token);

}  // namespace larecomp::xb
