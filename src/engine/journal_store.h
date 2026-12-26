// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <condition_variable>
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
    explicit JournalStore(std::wstring path);
    ~JournalStore();
    JournalStore(const JournalStore&) = delete;
    JournalStore& operator=(const JournalStore&) = delete;

    // The journal left by the last run. A missing or damaged file counts as clean.
    Journal load() const;
    void submit(Journal journal);
    void flush();

private:
    void run();

    std::wstring path_;
    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::optional<Journal> next_;
    bool writing_ = false, stop_ = false;
    std::thread thread_;
};

}  // namespace ae
