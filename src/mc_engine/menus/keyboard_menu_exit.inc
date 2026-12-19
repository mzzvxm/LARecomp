constexpr auto kKeyboardSaveWait = std::chrono::milliseconds(500);

void WarnKeyboardSaveTimeout() {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true, std::memory_order_relaxed))
        MC_WARN("[pause-menu] keyboard settings save deferred after a 500 ms wait; unrelated settings will still be saved");
}

void PauseMenuSavePendingSettings() {
    std::unique_lock lock(g_keyboard_state_mutex, std::defer_lock);
    if (!lock.try_lock_for(kKeyboardSaveWait)) {
        WarnKeyboardSaveTimeout();
        // The guest may be interrupted mid-rollback. Preserve keyboard lines
        // while still saving unrelated settings, and leave the retry pending.
        SaveSettingsNow(true);
        return;
    }
    SaveMenuSettingsIfDirty();
}

bool PauseMenuSaveOverlay(const std::filesystem::path& path) {
    std::unique_lock lock(g_keyboard_state_mutex, std::defer_lock);
    if (!lock.try_lock_for(kKeyboardSaveWait)) {
        WarnKeyboardSaveTimeout();
        SaveSettingsAtPath(path, true);
        return false;
    }
    if (g_keyboard_menu && g_keyboard_menu->dirty()) {
        if (!KeyboardSave(&path)) {
            // Other settings can be saved without persisting a partial rollback.
            SaveSettingsAtPath(path, true);
            return false;
        }
        return true;
    }
    return SaveOverlaySettingsNow(path, false);
}
