// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "engine/journal_store.h"

#include <utility>

#include "engine/file.h"

namespace ae {

JournalStore::JournalStore(std::wstring path, std::function<void(bool)> onFailing)
    : path_(std::move(path)), onFailing_(std::move(onFailing)), thread_([this] { run(); }) {}

JournalStore::~JournalStore() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

Journal JournalStore::load() const {
    Journal j;
    if (const auto text = readFile(path_)) parse(*text, j);
    return j;
}

void JournalStore::submit(Journal journal) {
    {
        std::lock_guard lock(mutex_);
        next_ = std::move(journal);
    }
    wake_.notify_one();
}

void JournalStore::flush() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return !writing_ && (!next_ || failing_); });
}

void JournalStore::run() {
    std::string written;
    bool failing = false;
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return next_ || stop_; });
        if (!next_) return;
        Journal journal = std::move(*next_);
        next_.reset();
        writing_ = true;
        lock.unlock();
        std::string text = serialize(journal);
        const bool ok = text == written || writeFileAtomic(path_, text);
        if (ok) written = std::move(text);
        if (std::exchange(failing, !ok) != !ok && onFailing_) onFailing_(!ok);
        lock.lock();
        writing_ = false;
        failing_ = !ok;
        if (!ok && !next_) next_ = std::move(journal);  // try again, unless there is newer news
        idle_.notify_all();
        if (ok) continue;
        if (stop_) return;
        wake_.wait_for(lock, std::chrono::seconds(1), [this] { return stop_; });
    }
}

}  // namespace ae
