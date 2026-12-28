// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <array>
#include <map>
#include <string>
#include <string_view>

namespace ae {

// What has been learned about one program: how loud it usually is, and what the
// user said about its catches. Numbers only, never sound.
class Memory {
public:
    // Adds sound that was heard and was fine.
    void hear(double levelDb, double ms);
    // Makes this level normal at once. It fades again unless more of it is heard:
    // the larger the part of all sound it is said to be, the later.
    void accept(double levelDb, double part = 0.14);
    // Takes back whatever was learned from sound this loud or louder.
    void forgetAbove(double levelDb);

    // Whether this could be more of the sound that `known` was learned from.
    bool resembles(const Memory& known) const;

    double heardMs() const { return total_; }
    double sure() const;  // 0 to 1: how much of this is more than a guess
    // The level its loud moments reach (90th percentile). As long as little has
    // been heard, this stays close to `assumedDb`.
    double normalDb(double assumedDb) const;

    double biasDb = 0;   // by how much later (or sooner) the user wants it stopped
    double crestDb = 0;  // the same for how squashed a sound may be

    bool operator==(const Memory&) const = default;

private:
    friend std::string serializeMemories(const std::map<std::wstring, Memory>&);
    friend std::map<std::wstring, Memory> parseMemories(std::string_view);

    double loudLevel() const;

    static constexpr int kQuietest = -55, kLevels = 56;  // one per dB
    std::array<float, kLevels> ms_{};
    double total_ = 0;
};

// One line per program. Damaged lines are skipped.
std::string serializeMemories(const std::map<std::wstring, Memory>& memories);
std::map<std::wstring, Memory> parseMemories(std::string_view text);

}  // namespace ae
