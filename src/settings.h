#pragma once

#include <windows.h>
#include <shlobj.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace settings {

struct Repo {
    std::wstring path;
    std::wstring name;
};

struct Target {
    std::wstring path;
    std::wstring branch;
};

struct Group {
    std::wstring name;
    std::wstring sourcePath;
    std::wstring sourceBranch;
    std::vector<Target> targets;
};

struct Data {
    std::vector<Repo> repos;
    std::vector<Group> groups;
    bool dark = true;
    bool logOpen = false;
    std::wstring windowPlacement;
};

struct LoadResult {
    Data data;
    std::wstring error;
};

namespace detail {

constexpr std::size_t FileLimit = 16 * 1024 * 1024;
constexpr std::string_view Magic = "BatchCherryPickSettings\x01";
constexpr wchar_t PathOverride[] = L"BATCH_CHERRY_PICK_SETTINGS";

class File {
public:
    explicit File(HANDLE handle) : handle_(handle) {}
    ~File() { close(); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    HANDLE get() const { return handle_; }
    bool valid() const { return handle_ != INVALID_HANDLE_VALUE; }

    void close() {
        if (valid()) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

private:
    HANDLE handle_;
};

inline std::wstring error(std::wstring_view message, DWORD code) {
    return std::wstring(message) + L"（Windows 错误 " + std::to_wstring(code) + L"）。";
}

inline bool isAbsoluteFile(std::wstring_view path) {
    if (path.size() < 4 || path.back() == L'\\' || path.back() == L'/') return false;
    const bool drive = ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
                    && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    return drive || (path.starts_with(L"\\\\") && !path.starts_with(L"\\\\.\\"));
}

inline std::wstring settingsPath(bool createFolder, std::wstring& failure) {
    const DWORD required = GetEnvironmentVariableW(PathOverride, nullptr, 0);
    if (required) {
        std::wstring overridePath(required, L'\0');
        const DWORD count = GetEnvironmentVariableW(PathOverride, overridePath.data(), required);
        if (!count || count >= required) {
            failure = L"无法读取设置文件的路径覆盖。";
            return {};
        }
        overridePath.resize(count);
        if (!isAbsoluteFile(overridePath)) {
            failure = L"BATCH_CHERRY_PICK_SETTINGS 需要指定绝对文件路径。";
            return {};
        }
        return overridePath;
    }

    PWSTR base = nullptr;
    const HRESULT status = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &base);
    if (FAILED(status) || !base) {
        CoTaskMemFree(base);
        failure = L"无法确定本机应用数据目录。";
        return {};
    }
    std::wstring folder(base);
    CoTaskMemFree(base);
    folder += L"\\BatchCherryPick";
    if (createFolder && !CreateDirectoryW(folder.c_str(), nullptr)) {
        const DWORD code = GetLastError();
        if (code != ERROR_ALREADY_EXISTS) {
            failure = error(L"无法创建设置目录", code);
            return {};
        }
    }
    return folder + L"\\settings.dat";
}

class Writer {
public:
    std::string bytes{Magic};

    bool number(std::size_t value) {
        if (value > FileLimit || bytes.size() > FileLimit - 4) return false;
        for (int shift = 0; shift < 32; shift += 8) {
            bytes.push_back(static_cast<char>((value >> shift) & 0xff));
        }
        return true;
    }

    bool text(std::wstring_view value) {
        if (value.empty()) return number(0);
        if (value.size() > FileLimit || value.find(L'\0') != std::wstring_view::npos) return false;
        const int characters = static_cast<int>(value.size());
        const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), characters,
                                            nullptr, 0, nullptr, nullptr);
        if (size <= 0 || !number(static_cast<std::size_t>(size))) return false;
        if (static_cast<std::size_t>(size) > FileLimit - bytes.size()) return false;
        const auto start = bytes.size();
        bytes.resize(start + static_cast<std::size_t>(size));
        return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), characters,
                                   bytes.data() + start, size, nullptr, nullptr) == size;
    }
};

inline bool encode(const Data& data, Writer& out) {
    if (!out.number(data.dark) || !out.number(data.logOpen) || !out.number(data.repos.size())) return false;
    for (const auto& repo : data.repos) {
        if (!out.text(repo.path) || !out.text(repo.name)) return false;
    }
    if (!out.number(data.groups.size())) return false;
    for (const auto& group : data.groups) {
        if (!out.text(group.name) || !out.text(group.sourcePath) || !out.text(group.sourceBranch) ||
            !out.number(group.targets.size())) return false;
        for (const auto& target : group.targets) {
            if (!out.text(target.path) || !out.text(target.branch)) return false;
        }
    }
    return out.text(data.windowPlacement);
}

class Reader {
public:
    explicit Reader(std::string_view bytes) : remaining_(bytes) {}

    bool number(std::uint32_t& value) {
        if (remaining_.size() < 4) return false;
        value = 0;
        for (int byte = 0; byte < 4; ++byte) {
            value |= static_cast<std::uint32_t>(static_cast<unsigned char>(remaining_[byte])) << (8 * byte);
        }
        remaining_.remove_prefix(4);
        return true;
    }

    bool text(std::wstring& value) {
        std::uint32_t count = 0;
        if (!number(count) || count > remaining_.size()) return false;
        if (!count) {
            value.clear();
            return true;
        }
        const auto bytes = remaining_.substr(0, count);
        if (bytes.find('\0') != std::string_view::npos) return false;
        const int size = static_cast<int>(count);
        const int characters = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
        if (characters <= 0) return false;
        value.resize(static_cast<std::size_t>(characters));
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, value.data(), characters) != characters) {
            return false;
        }
        remaining_.remove_prefix(count);
        return true;
    }

    template<class Item, class ReadItem>
    bool items(std::vector<Item>& items, std::size_t minimumBytes, ReadItem readItem) {
        std::uint32_t count = 0;
        if (!number(count) || count > remaining_.size() / minimumBytes) return false;
        for (std::uint32_t index = 0; index < count; ++index) {
            Item item;
            if (!readItem(item)) return false;
            items.push_back(std::move(item));
        }
        return true;
    }

    bool empty() const { return remaining_.empty(); }

private:
    std::string_view remaining_;
};

inline bool decode(std::string_view bytes, Data& data) {
    if (!bytes.starts_with(Magic)) return false;
    Reader in(bytes.substr(Magic.size()));
    std::uint32_t dark = 0, logOpen = 0;
    if (!in.number(dark) || dark > 1 || !in.number(logOpen) || logOpen > 1) return false;
    data.dark = dark != 0;
    data.logOpen = logOpen != 0;
    if (!in.items(data.repos, 8, [&in](Repo& repo) {
        return in.text(repo.path) && in.text(repo.name);
    })) return false;
    if (!in.items(data.groups, 16, [&in](Group& group) {
        return in.text(group.name) && in.text(group.sourcePath) && in.text(group.sourceBranch) &&
            in.items(group.targets, 8, [&in](Target& target) {
                return in.text(target.path) && in.text(target.branch);
            });
    })) return false;
    return in.empty() || (in.text(data.windowPlacement) && in.empty());
}

} // namespace detail

inline LoadResult load() {
    std::wstring failure;
    const auto path = detail::settingsPath(false, failure);
    if (path.empty()) return {{}, std::move(failure)};
    const detail::File file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file.valid()) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return {};
        return {{}, detail::error(L"无法打开设置文件", code)};
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size)) return {{}, detail::error(L"无法读取设置文件大小", GetLastError())};
    if (size.QuadPart <= 0 || size.QuadPart > static_cast<LONGLONG>(detail::FileLimit)) {
        return {{}, L"设置文件大小无效。"};
    }
    std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    if (!ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) {
        return {{}, detail::error(L"无法读取设置文件", GetLastError())};
    }
    Data data;
    if (read != bytes.size() || !detail::decode(bytes, data)) {
        return {{}, L"设置文件格式无效或版本不受支持。"};
    }
    return {std::move(data), {}};
}

inline std::wstring save(const Data& data) {
    detail::Writer out;
    if (!detail::encode(data, out)) return L"设置内容过大或含无效字符。";

    std::wstring failure;
    const auto path = detail::settingsPath(true, failure);
    if (path.empty()) return failure;

    static std::atomic<unsigned> sequence{0};
    const auto temp = path + L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                      std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(sequence.fetch_add(1));
    detail::File file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file.valid()) return detail::error(L"无法创建临时设置文件", GetLastError());

    DWORD written = 0;
    if (!WriteFile(file.get(), out.bytes.data(), static_cast<DWORD>(out.bytes.size()), &written, nullptr)) {
        failure = detail::error(L"无法写入设置文件", GetLastError());
    } else if (written != out.bytes.size()) {
        failure = L"设置文件写入未完成。";
    } else if (!FlushFileBuffers(file.get())) {
        failure = detail::error(L"无法刷新设置文件", GetLastError());
    }
    file.close();

    if (failure.empty() && !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        failure = detail::error(L"无法替换设置文件", GetLastError());
    }
    if (!failure.empty()) DeleteFileW(temp.c_str());
    return failure;
}

} // namespace settings
