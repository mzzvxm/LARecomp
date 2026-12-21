#pragma once

namespace mcla::ui {

struct FormRebuilds {
  int display = 4;
  int extras = 1;

  bool Take(bool is_extras) {
    int& remaining = is_extras ? extras : display;
    if (!remaining) return false;
    --remaining;
    return true;
  }
};

}  // namespace mcla::ui
