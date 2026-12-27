// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "core/journal.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>

namespace ae {
namespace {
constexpr std::string_view kMagic = "anti-earrape-volumes 1\n";
constexpr double kMarkSteps = 10000, kMark = 0.37;  // steps of 0.01 %, and what is added to them

uint64_t fnv1a(std::string_view s) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}
std::string escape(std::string_view s) {
    std::string out;
    for (unsigned char c : s) {
        if (c < 0x20 || c == '%' || c == 0x7F) {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", c);
            out += b;
        } else {
            out += char(c);
        }
    }
    return out;
}
std::optional<std::string> unescape(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') { out += s[i]; continue; }
        unsigned v = 0;
        if (i + 3 > s.size()) return std::nullopt;
        const auto r = std::from_chars(s.data() + i + 1, s.data() + i + 3, v, 16);
        if (r.ec != std::errc() || r.ptr != s.data() + i + 3) return std::nullopt;
        out += char(v);
        i += 2;
    }
    return out;
}
std::string number(float v) {
    char b[40];
    const auto r = std::to_chars(b, b + sizeof b, v);
    return std::string(b, r.ptr);
}
bool volume(std::string_view s, float& out) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size() && std::isfinite(out) && out >= 0 && out <= 1;
}
std::string_view cut(std::string_view& s, char at) {
    const auto p = s.find(at);
    const auto head = s.substr(0, p);
    s.remove_prefix(p == s.npos ? s.size() : p + 1);
    return head;
}

// Yields the identifier with "HarddiskVolume<digits>" shortened to "HarddiskVolume".
std::string withoutVolumeNumber(std::string_view s) {
    constexpr std::string_view key = "HarddiskVolume";
    const auto p = s.find(key);
    if (p == s.npos) return std::string(s);
    size_t end = p + key.size();
    while (end < s.size() && s[end] >= '0' && s[end] <= '9') ++end;
    return std::string(s.substr(0, p + key.size())) + std::string(s.substr(end));
}
}  // namespace

std::string serialize(const Journal& journal) {
    std::string out(kMagic);
    out += journal.clean ? "clean 1\n" : "clean 0\n";
    for (const auto& e : journal.entries)
        out += std::string(e.lowered ? "low" : "ok") + ' ' + number(e.original) + ' ' + number(e.applied) + ' ' +
               escape(e.id) + '\n';
    char end[32];
    std::snprintf(end, sizeof end, "end %016llx\n", static_cast<unsigned long long>(fnv1a(out)));
    return out + end;
}

bool parse(std::string_view text, Journal& out) {
    out = {};
    if (!text.starts_with(kMagic) || !text.ends_with('\n')) return false;
    const auto last = text.rfind("\nend ");
    if (last == text.npos) return false;
    const auto body = text.substr(0, last + 1);
    char end[32];
    std::snprintf(end, sizeof end, "end %016llx\n", static_cast<unsigned long long>(fnv1a(body)));
    if (text.substr(last + 1) != end) return false;

    Journal j;
    auto rest = body.substr(kMagic.size());
    const auto clean = cut(rest, '\n');
    if (clean != "clean 1" && clean != "clean 0") return false;
    j.clean = clean == "clean 1";
    while (!rest.empty()) {
        auto line = cut(rest, '\n');
        JournalEntry e;
        const auto kind = cut(line, ' ');
        if (kind != "low" && kind != "ok") return false;
        e.lowered = kind == "low";
        if (!volume(cut(line, ' '), e.original) || !volume(cut(line, ' '), e.applied)) return false;
        auto id = unescape(line);
        if (!id || id->empty()) return false;
        e.id = std::move(*id);
        j.entries.push_back(std::move(e));
    }
    out = std::move(j);
    return true;
}

bool sameSession(std::string_view a, std::string_view b) {
    return a == b || withoutVolumeNumber(a) == withoutVolumeNumber(b);
}

float markedVolume(float volume, float userVolume) {
    if (volume >= userVolume) return userVolume;
    const double steps = double(volume) * kMarkSteps;
    return steps < kMark ? volume : float((std::floor(steps - kMark + 1e-3) + kMark) / kMarkSteps);
}

bool looksOurs(float volume) {
    const double steps = double(volume) * kMarkSteps;
    return volume > 0 && (steps < 0.5 || std::fabs(steps - std::floor(steps) - kMark) < 0.02);
}

bool shouldRestore(const JournalEntry& e, bool cleanShutdown, float current) {
    return (e.lowered || !cleanShutdown) && current < e.original && looksOurs(current);
}

}  // namespace ae
