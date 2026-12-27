// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "core/journal.h"

namespace ae {

// Writes the volume journal from its own thread, so the audio thread never
// waits for the disk. Only the newest state matters; older ones are skipped.
class JournalStore {
public:
    // `onFailing` hears true when the disk refuses a write, false once it is fine
    // again. It is called on the writing thread.
    explicit JournalStore(std::wstring path, std::function<void(bool failing)> onFailing = {});
    ~JournalStore();
    JournalStore(const JournalStore&) = delete;
    JournalStore& operator=(const JournalStore&) = delete;

    // The journal left by the last run. A missing or damaged file counts as clean.
    Journal load() const;
    void submit(Journal journal);
    void flush();  // waits until the newest state is written, or could not be

private:
    void run();

    std::wstring path_;
    std::function<void(bool)> onFailing_;
    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::optional<Journal> next_;
    bool writing_ = false, failing_ = false, stop_ = false;
    std::thread thread_;
};

}  // namespace ae
