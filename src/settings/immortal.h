#pragma once
// A value made on first use and never destroyed, for state that a thread of the exe can still read while the process ends.
//
// A thread can still call larecomp::settings::Find after the executable starts static destruction.
// The lookup would then read a hash bucket through the destroyed table. The table
// was a function-local static State s, so one thread could destroy it while another was using it.
// One possible caller is a guest
// thread: the SDK's TerminateTitle gives the guest threads 200 ms to leave and then
// "deliberately leaves the stragglers running, never force-killed" (system/kernel_state.cpp), so the game's hooks (rubber band, world
// tuning, the developer options: each reads settings by name every frame) can keep calling into the exe until ExitProcess ends them,
// past the destructors of every static the exe made after its first line of start-up.
//
// So a table those hooks read is not destroyed: the object lives until the process is gone, and a late reader finds it (emptied by the
// owner's shutdown, if it has one) instead of freed memory. The cost is one allocation the OS reclaims at exit. Use it as
//
//     State& S() { static larecomp::Immortal<State> s; return *s; }
//
// Immortal itself has no destructor to run (value_ is a plain pointer), so the compiler registers nothing at exit for it either.
// Do NOT use it for an object whose destructor does work the process needs (a file that must be flushed, a thread that must be
// joined): its destructor will not run.
//
// Leak<T>(args...) is the same idea for a global or a function-local static that is used by name in many places and must keep its spelling
// at every use: the declaration becomes a reference to an object made on the heap and never freed,
//
//     static std::vector<Key>& g_keys = larecomp::Leak<std::vector<Key>>();     // was: static std::vector<Key> g_keys;
//
// For a function-local static it is made on first use, like the static it replaces. For a namespace-scope variable the initialisation is
// dynamic (the object it replaced was often constant-initialised): such a variable must not be touched from the static initialisation of
// another translation unit (the Director's `const bool kRegistered = (RegisterX(), true);` lines run there: their tables are function-local
// statics, which is why those are safe). The same warning as for Immortal: no destructor that does work the process needs.

#include <utility>

namespace larecomp {

template <typename T, typename... Args>
T& Leak(Args&&... args) {
  return *new T(std::forward<Args>(args)...);  // never deleted
}

// For static objects whose members need references with constant initialization.
// The address of value is available before its constructor runs. Read the object
// only after construction. The destructor leaves the active union member alive.
template <typename T>
union StaticImmortal {
  T value;

  StaticImmortal() : value() {}
  StaticImmortal(const StaticImmortal&) = delete;
  StaticImmortal& operator=(const StaticImmortal&) = delete;
  ~StaticImmortal() {}
};

template <typename T>
class Immortal {
 public:
  template <typename... Args>
  explicit Immortal(Args&&... args) : value_(new T(std::forward<Args>(args)...)) {}
  Immortal(const Immortal&) = delete;
  Immortal& operator=(const Immortal&) = delete;

  T& operator*() const { return *value_; }
  T* operator->() const { return value_; }

 private:
  T* value_;  // never deleted
};

}  // namespace larecomp
