#pragma once

#include <atomic>
#include <exception>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace larecomp {

class InstallWizardWorker {
 public:
  enum class State { kWaitingForSource, kInstalling, kInstalled, kFailed, kCompleted };

  struct Result {
    bool ok = false;
    std::string error;
  };

  ~InstallWizardWorker() { Join(); }

  State state() const { return state_; }
  bool CanStart() const {
    return state_ == State::kWaitingForSource || state_ == State::kFailed;
  }

  template <typename Install>
  void Start(Install&& install) {
    Start(std::forward<Install>(install), [](auto work) {
      return std::thread(std::move(work));
    });
  }

  template <typename Install, typename Launch>
  void Start(Install&& install, Launch&& launch) {
    if (!CanStart()) {
      return;
    }
    result_ = {};
    exception_ = {};
    done_.store(false, std::memory_order_relaxed);
    state_ = State::kInstalling;

    try {
      thread_ = std::forward<Launch>(launch)(
          [this, install = std::forward<Install>(install)]() mutable {
            try {
              result_.ok = install(result_.error);
            } catch (...) {
              RecordException("Game file installation stopped unexpectedly.");
            }
            done_.store(true, std::memory_order_release);
          });
    } catch (...) {
      RecordException("Unable to start the installation worker.");
      done_.store(true, std::memory_order_release);
    }
  }

  std::optional<Result> Finish() {
    if (state_ != State::kInstalling || !done_.load(std::memory_order_acquire)) {
      return std::nullopt;
    }
    Join();
    state_ = result_.ok ? State::kInstalled : State::kFailed;
    if (exception_) {
      result_.error = ExceptionText();
    } else if (!result_.ok && result_.error.empty()) {
      result_.error = "Unable to install the game files.";
    }
    return std::move(result_);
  }

  template <typename Complete>
  void CompleteInstall(Complete&& complete) {
    if (state_ == State::kInstalled) {
      state_ = State::kCompleted;
      std::forward<Complete>(complete)();
    }
  }

  void Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
  }

 private:
  // Save exception details without allocating error text on the worker thread.
  void RecordException(const char* message) noexcept {
    exception_message_ = message;
    exception_ = std::current_exception();
  }

  std::string ExceptionText() const {
    try {
      std::rethrow_exception(exception_);
    } catch (const std::exception& error) {
      return std::string(exception_message_) + " " + error.what();
    } catch (...) {
      return std::string(exception_message_) + " An unknown error occurred.";
    }
  }

  State state_ = State::kWaitingForSource;  // Read and changed on the UI thread.
  std::atomic<bool> done_{false};
  Result result_;
  std::exception_ptr exception_;
  const char* exception_message_ = nullptr;
  std::thread thread_;
};

}  // namespace larecomp
