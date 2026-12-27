// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/update.h"

#include <bcrypt.h>
#include <winhttp.h>

#include <atomic>
#include <format>
#include <mutex>
#include <thread>
#include <vector>

#include "app/version.h"
#include "engine/file.h"
#include "engine/win.h"

namespace ae {

namespace {
constexpr char kProgram[] = "Anti-Earrape.exe";
constexpr size_t kMostText = 64 * 1024, kMostProgram = 32 * 1024 * 1024;
constexpr const wchar_t *kNext = L".new", *kReplaced = L".old", *kBad = L".bad";

struct Internet {
    HINTERNET h = nullptr;
    explicit Internet(HINTERNET handle) : h(handle) {}
    ~Internet() { if (h) WinHttpCloseHandle(h); }
    Internet(const Internet&) = delete;
    Internet& operator=(const Internet&) = delete;
};

struct Reply {
    DWORD status = 0;
    std::string location, body;
};

// One GET. `follow`: whether it may be sent on to another address, which is how
// GitHub hands out files. Windows never follows from https to http.
std::optional<Reply> get(HINTERNET session, const std::wstring& address, bool follow, size_t most) {
    URL_COMPONENTS parts{sizeof parts};
    parts.dwHostNameLength = parts.dwUrlPathLength = DWORD(-1);
    if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parts)) return std::nullopt;
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength), path(parts.lpszUrlPath, parts.dwUrlPathLength);
    const Internet connection(WinHttpConnect(session, host.c_str(), parts.nPort, 0));
    if (!connection.h) return std::nullopt;
    const Internet request(WinHttpOpenRequest(connection.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
    if (!request.h) return std::nullopt;
    DWORD off = WINHTTP_DISABLE_COOKIES | (follow ? 0 : WINHTTP_DISABLE_REDIRECTS);
    if (!WinHttpSetOption(request.h, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) ||
        !WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr))
        return std::nullopt;

    Reply a;
    DWORD bytes = sizeof a.status;
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &a.status, &bytes, nullptr);
    wchar_t location[2048];
    bytes = sizeof location;
    if (WinHttpQueryHeaders(request.h, WINHTTP_QUERY_LOCATION, nullptr, location, &bytes, nullptr)) a.location = toUtf8(location);
    if (!follow) return a;
    for (DWORD waiting = 0;;) {
        if (!WinHttpQueryDataAvailable(request.h, &waiting)) return std::nullopt;
        if (!waiting) return a;
        const size_t at = a.body.size();
        if (at + waiting > most) return std::nullopt;
        a.body.resize(at + waiting);
        DWORD got = 0;
        if (!WinHttpReadData(request.h, a.body.data() + at, waiting, &got)) return std::nullopt;
        a.body.resize(at + got);
    }
}

std::string sha256(std::string_view data) {
    BYTE sum[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), ULONG(data.size()), sum,
                   sizeof sum) != 0)
        return {};
    std::string out;
    for (const BYTE b : sum) out += std::format("{:02x}", b);
    return out;
}

std::wstring ownPath() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    return path;
}

std::wstring skipPath(const std::wstring& folder) { return folder + L"\\skip.txt"; }
}  // namespace

struct Updater::Shared {
    std::wstring releases, folder;
    HWND window = nullptr;
    UINT message = 0;

    mutable std::mutex mutex;
    State state = State::Idle;
    std::optional<Version> newer;
    std::wstring file;  // the new program, and what it has to add up to
    std::string sum;

    std::wstring programPath(const Version& v) const { return folder + L"\\Anti-Earrape-" + versionText(v) + L".exe"; }

    State look() {
        const auto own = parseVersion(AE_VERSION);
        const Internet session(WinHttpOpen(L"Anti-Earrape/" AE_VERSION_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                           WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session.h || !own) return State::Failed;
        WinHttpSetTimeouts(session.h, 10000, 10000, 15000, 30000);

        const auto latest = get(session.h, releases + L"/latest", false, 0);
        if (!latest || latest->status < 300 || latest->status > 399) return State::Failed;
        const auto version = releaseVersion(latest->location, toUtf8(releases));
        if (!version) return State::Failed;
        if (*version <= *own) return State::Newest;
        if (const auto bad = readFile(skipPath(folder)); bad && parseVersion(*bad) == version) return State::Newest;
        {
            std::lock_guard lock(mutex);
            newer = version;
        }

        const std::wstring files = releases + L"/download/v" + versionText(*version) + L"/";
        const auto list = get(session.h, files + L"SHA256SUMS.txt", true, kMostText);
        if (!list || list->status != 200) return State::Failed;
        const std::string expected = checksumOf(list->body, kProgram);
        if (expected.empty()) return State::Failed;
        CreateDirectoryW(folder.c_str(), nullptr);
        const std::wstring path = programPath(*version);
        const auto have = readProgram(path);
        if (!have || sha256(*have) != expected) {
            const auto program = get(session.h, files + toWide(kProgram), true, kMostProgram);
            if (!program || program->status != 200 || sha256(program->body) != expected || !writeFileAtomic(path, program->body))
                return State::Failed;
        }
        std::lock_guard lock(mutex);
        file = path;
        sum = expected;
        return State::Ready;
    }

    static std::optional<std::string> readProgram(const std::wstring& path) { return readFile(path, kMostProgram); }
};

Updater::Updater(std::wstring releases, std::wstring folder, HWND window, UINT message) : shared_(std::make_shared<Shared>()) {
    shared_->releases = std::move(releases);
    shared_->folder = std::move(folder);
    shared_->window = window;
    shared_->message = message;
}

void Updater::check() {
    {
        std::lock_guard lock(shared_->mutex);
        if (shared_->releases.empty() || shared_->state == State::Checking || shared_->state == State::Ready) return;
        shared_->state = State::Checking;
    }
    // Nobody ever waits for it: closing the app must not depend on the network.
    std::thread([shared = shared_] {
        const State result = shared->look();
        {
            std::lock_guard lock(shared->mutex);
            shared->state = result;
        }
        PostMessageW(shared->window, shared->message, 0, 0);
    }).detach();
}

Updater::State Updater::state() const {
    std::lock_guard lock(shared_->mutex);
    return shared_->state;
}

std::optional<Version> Updater::newer() const {
    std::lock_guard lock(shared_->mutex);
    return shared_->newer;
}

bool Updater::install() {
    std::lock_guard lock(shared_->mutex);
    if (std::exchange(shared_->state, State::Failed) != State::Ready) return false;
    // It has been lying around since the download.
    const auto program = Shared::readProgram(shared_->file);
    if (!program || sha256(*program) != shared_->sum) return false;
    const std::wstring own = ownPath(), replaced = own + kReplaced, next = own + kNext;
    // A running program cannot be overwritten, but it can be renamed. The new
    // one is complete on disk before that, so hardly any time is left in which
    // a power cut would leave none.
    if (!writeFileAtomic(next, *program)) return false;
    if (!MoveFileExW(own.c_str(), replaced.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(next.c_str());
        return false;
    }
    if (!MoveFileExW(next.c_str(), own.c_str(), MOVEFILE_WRITE_THROUGH)) {
        MoveFileExW(replaced.c_str(), own.c_str(), 0);
        DeleteFileW(next.c_str());
        return false;
    }
    DeleteFileW(shared_->file.c_str());
    return true;
}

std::string Updater::installed() const {
    const auto version = newer();
    return version ? toUtf8(versionText(*version)) : std::string{};
}

void forgetReplaced() {
    for (const auto& left : {kReplaced, kBad}) DeleteFileW((ownPath() + left).c_str());
}

bool putReplacedBack(const std::wstring& folder, const std::string& badVersion) {
    const std::wstring own = ownPath(), replaced = own + kReplaced, bad = own + kBad;
    if (GetFileAttributesW(replaced.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    if (!MoveFileExW(own.c_str(), bad.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
    if (!MoveFileExW(replaced.c_str(), own.c_str(), 0)) {
        MoveFileExW(bad.c_str(), own.c_str(), 0);
        return false;
    }
    CreateDirectoryW(folder.c_str(), nullptr);
    writeFileAtomic(skipPath(folder), badVersion);
    return true;
}

}  // namespace ae
