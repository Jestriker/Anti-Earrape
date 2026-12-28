// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "core/memory.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace ae {
namespace {
constexpr double kMostMs = 300'000;    // older sound counts less and less
constexpr double kStoredMs = 120'000;  // after a restart, what is new counts more
constexpr double kUnsureMs = 10'000;   // half convinced after this much sound
constexpr double kLoudPart = 0.10;
constexpr double kTellMs = 5'000, kAlikeDb = 5;  // to tell whether two sounds are alike
constexpr double kMostBias = 12, kMostCrest = 6;
constexpr size_t kMostPrograms = 300;
constexpr std::string_view kHeader = "anti-earrape-learned 2";
constexpr std::string_view kOldHeader = "anti-earrape-learned 1";  // 1.2.0, which stopped things much earlier
}  // namespace

void Memory::hear(double levelDb, double ms) {
    if (!(levelDb >= kQuietest) || ms <= 0) return;
    ms_[size_t(std::clamp(int(std::lround(levelDb)) - kQuietest, 0, kLevels - 1))] += float(ms);
    total_ += ms;
    if (total_ <= kMostMs * 1.01) return;
    const double keep = kMostMs / total_;
    total_ = 0;
    for (float& x : ms_) total_ += x = float(x * keep);
}

void Memory::accept(double levelDb, double part) {
    const double normal = normalDb(levelDb);
    if (levelDb <= normal && total_ > kUnsureMs) return;
    hear(levelDb, std::max(total_, kUnsureMs) * part / (1 - part));
}

void Memory::forgetAbove(double levelDb) {
    total_ = 0;
    for (int i = 0; i < kLevels; ++i) {
        if (i + kQuietest >= levelDb) ms_[size_t(i)] = 0;
        total_ += ms_[size_t(i)];
    }
}

double Memory::loudLevel() const {
    double above = 0, level = kQuietest;
    for (int i = kLevels - 1; i >= 0; --i) {
        const double here = ms_[size_t(i)];
        if (above + here >= total_ * kLoudPart) {
            level = i + kQuietest + 0.5 - (total_ * kLoudPart - above) / here;  // within this dB
            break;
        }
        above += here;
    }
    return level;
}

double Memory::normalDb(double assumedDb) const {
    return total_ <= 0 ? assumedDb : assumedDb + (loudLevel() - assumedDb) * sure();
}

bool Memory::resembles(const Memory& known) const {
    return total_ >= kTellMs && known.total_ > 0 && std::fabs(loudLevel() - known.loudLevel()) <= kAlikeDb;
}

double Memory::sure() const { return total_ / (total_ + kUnsureMs); }

std::string serializeMemories(const std::map<std::wstring, Memory>& memories) {
    std::string out = std::string(kHeader) + "\n";
    for (auto& [exe, m] : memories) {
        if (exe.empty() || (m.total_ <= 0 && m.biasDb == 0 && m.crestDb == 0)) continue;
        for (const wchar_t c : exe) out += c < 128 && c > 32 && c != '%' ? std::string(1, char(c)) : std::format("%{:04x}", unsigned(c));
        out += std::format(" {:.2f} {:.2f}", m.biasDb, m.crestDb);
        for (const float ms : m.ms_) out += std::format(" {}", std::lround(ms / 10));
        out += '\n';
    }
    return out;
}

std::map<std::wstring, Memory> parseMemories(std::string_view text) {
    std::map<std::wstring, Memory> out;
    const auto nextLine = [&] {
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == text.npos ? std::string_view{} : text.substr(end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        return line;
    };
    const std::string_view header = nextLine();
    if (header != kHeader && header != kOldHeader) return out;
    while (!text.empty() && out.size() < kMostPrograms) {
        std::string_view line = nextLine();
        const auto word = [&] {
            const auto end = line.find(' ');
            const std::string_view w = line.substr(0, end);
            line = end == line.npos ? std::string_view{} : line.substr(end + 1);
            return w;
        };
        bool good = true;
        const auto number = [&](double low, double high) {
            const std::string_view w = word();
            double x = 0;
            const auto [rest, error] = std::from_chars(w.data(), w.data() + w.size(), x);
            good &= error == std::errc{} && rest == w.data() + w.size() && x >= low && x <= high;
            return good ? x : 0;
        };
        std::wstring exe;
        const std::string_view name = word();
        for (size_t i = 0; i < name.size(); ++i) {
            unsigned c = static_cast<unsigned char>(name[i]);
            if (c == '%') {
                good &= i + 4 < name.size() && std::from_chars(&name[i] + 1, &name[i] + 5, c, 16).ptr == &name[i] + 5;
                i += 4;
            }
            exe += wchar_t(c);
            if (!good) break;
        }
        Memory m;
        m.biasDb = number(-kMostBias, kMostBias);
        m.crestDb = number(-kMostCrest, kMostCrest);
        for (float& ms : m.ms_) m.total_ += ms = float(number(0, 1e6) * 10);
        if (!good || exe.empty() || !line.empty()) continue;
        if (header == kOldHeader) m.biasDb = m.crestDb = 0;  // that was said about other stops than today's
        if (m.total_ > kStoredMs) {
            const double keep = kStoredMs / m.total_;
            m.total_ = 0;
            for (float& ms : m.ms_) m.total_ += ms = float(ms * keep);
        }
        out[exe] = m;
    }
    return out;
}

}  // namespace ae
