// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "engine/journal_store.h"

#include "engine/file.h"

namespace ae {

JournalStore::JournalStore(std::wstring path) : path_(std::move(path)), thread_([this] { run(); }) {}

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
    idle_.wait(lock, [this] { return !next_ && !writing_; });
}

void JournalStore::run() {
    std::string written;
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return next_ || stop_; });
        if (!next_) return;
        const Journal journal = std::move(*next_);
        next_.reset();
        writing_ = true;
        lock.unlock();
        std::string text = serialize(journal);
        if (text != written && writeFileAtomic(path_, text)) written = std::move(text);
        lock.lock();
        writing_ = false;
        if (!next_) idle_.notify_all();
    }
}

}  // namespace ae
