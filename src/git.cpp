#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "git.h"

#include <algorithm>
#include <array>
#include <climits>
#include <initializer_list>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace git {
namespace {

constexpr std::wstring_view localPrefix = L"refs/heads/";
constexpr std::wstring_view originPrefix = L"refs/remotes/origin/";
constexpr std::size_t outputLimit = 16 * 1024 * 1024;
constexpr DWORD processTimeoutMs = 15000;

class Handle {
public:
    explicit Handle(HANDLE handle = nullptr) : value_(handle) {}
    ~Handle() { close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;

    HANDLE get() const { return value_; }
    HANDLE* receive() { return &value_; }
    bool valid() const { return value_ != nullptr && value_ != INVALID_HANDLE_VALUE; }

    void close() {
        if (valid()) {
            CloseHandle(value_);
        }
        value_ = nullptr;
    }

private:
    HANDLE value_;
};

class InheritedHandles {
public:
    ~InheritedHandles() {
        if (attributes_) {
            DeleteProcThreadAttributeList(attributes_);
        }
    }

    bool initialize(std::array<HANDLE, 3>& handles) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (!size) {
            return false;
        }
        buffer_.resize(size);
        const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer_.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) {
            return false;
        }
        attributes_ = list;
        return UpdateProcThreadAttribute(attributes_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                         handles.data(), sizeof(handles), nullptr, nullptr) != FALSE;
    }

    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return attributes_; }

private:
    std::vector<unsigned char> buffer_;
    LPPROC_THREAD_ATTRIBUTE_LIST attributes_ = nullptr;
};

std::wstring decode(std::string_view input) {
    if (input.empty()) {
        return {};
    }
    const int length = static_cast<int>(input.size());
    UINT page = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int size = MultiByteToWideChar(page, flags, input.data(), length, nullptr, 0);
    if (!size) {
        page = CP_ACP;
        flags = 0;
        size = MultiByteToWideChar(page, flags, input.data(), length, nullptr, 0);
    }
    std::wstring text(size, L'\0');
    if (size) {
        MultiByteToWideChar(page, flags, input.data(), length, text.data(), size);
    }
    return text;
}

std::string encode(std::wstring_view input) {
    if (input.empty()) {
        return {};
    }
    const auto length = static_cast<int>(input.size());
    const int size = WideCharToMultiByte(CP_UTF8, 0, input.data(), length, nullptr, 0, nullptr, nullptr);
    std::string text(size, '\0');
    if (size) {
        WideCharToMultiByte(CP_UTF8, 0, input.data(), length, text.data(), size, nullptr, nullptr);
    }
    return text;
}

void removeLineEnd(std::wstring& text) {
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n')) {
        text.pop_back();
    }
}

std::wstring windowsError(std::wstring prefix, DWORD code) {
    wchar_t buffer[512]{};
    if (FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                       buffer, 512, nullptr)) {
        std::wstring detail(buffer);
        removeLineEnd(detail);
        prefix += L"：" + detail;
    }
    return prefix + L" (" + std::to_wstring(code) + L")";
}

std::wstring findGit() {
    const DWORD required = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (!required) {
        return {};
    }
    std::wstring path(required, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"PATH", path.data(), required);
    if (!length || length >= required) {
        return {};
    }
    path.resize(length);

    std::wstring_view remaining(path);
    while (!remaining.empty()) {
        const auto separator = remaining.find(L';');
        auto directory = remaining.substr(0, separator);
        if (directory.size() >= 2 && directory.front() == L'"' && directory.back() == L'"') {
            directory.remove_prefix(1);
            directory.remove_suffix(1);
        }
        // The selected worktree and relative PATH entries cannot supply the executable.
        const bool drivePath = directory.size() >= 3 && directory[1] == L':' &&
                               (directory[2] == L'\\' || directory[2] == L'/');
        if (drivePath || directory.starts_with(L"\\\\")) {
            const auto executable = std::wstring(directory) + L"\\git.exe";
            const DWORD attributes = GetFileAttributesW(executable.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
                return executable;
            }
        }
        if (separator == std::wstring_view::npos) {
            break;
        }
        remaining.remove_prefix(separator + 1);
    }
    return {};
}

std::wstring quote(std::wstring_view argument) {
    std::wstring output(1, L'"');
    std::size_t backslashes = 0;
    for (const auto character : argument) {
        if (character == L'\\') {
            ++backslashes;
            continue;
        }
        output.append(character == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        output += character;
    }
    output.append(backslashes * 2, L'\\');
    output += L'"';
    return output;
}

std::wstring_view variableName(std::wstring_view value) {
    return value.substr(0, value.find(L'=', 1));
}

int compareNames(std::wstring_view left, std::wstring_view right) {
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                                right.data(), static_cast<int>(right.size()), TRUE);
}

std::wstring childEnvironment(bool mutation) {
    constexpr std::array inheritedRepoKeys{
        L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_IMPLICIT_WORK_TREE", L"GIT_COMMON_DIR",
        L"GIT_INDEX_FILE", L"GIT_OBJECT_DIRECTORY", L"GIT_ALTERNATE_OBJECT_DIRECTORIES",
        L"GIT_NAMESPACE"
    };
    constexpr std::array readOverrides{
        L"GIT_NO_LAZY_FETCH=1", L"GIT_OPTIONAL_LOCKS=0",
        L"GIT_TERMINAL_PROMPT=0", L"GCM_INTERACTIVE=never"
    };
    const auto inherited = GetEnvironmentStringsW();
    if (!inherited) {
        return {};
    }
    std::vector<std::wstring> variables;
    for (const wchar_t* next = inherited; *next;) {
        const std::wstring_view value(next);
        const auto key = variableName(value);
        const auto sameKey = [key](const wchar_t* candidate) {
            return compareNames(key, variableName(candidate)) == CSTR_EQUAL;
        };
        const bool repoScoped = std::any_of(inheritedRepoKeys.begin(), inheritedRepoKeys.end(), sameKey);
        const bool overrideRead = !mutation && std::any_of(readOverrides.begin(), readOverrides.end(), sameKey);
        if (!repoScoped && !overrideRead) {
            variables.emplace_back(value);
        }
        next += value.size() + 1;
    }
    FreeEnvironmentStringsW(inherited);
    if (!mutation) {
        variables.insert(variables.end(), readOverrides.begin(), readOverrides.end());
    }
    std::sort(variables.begin(), variables.end(), [](std::wstring_view left, std::wstring_view right) {
        return compareNames(variableName(left), variableName(right)) == CSTR_LESS_THAN;
    });

    std::wstring environment;
    for (const auto& variable : variables) {
        environment.append(variable);
        environment.push_back(L'\0');
    }
    // The string's trailing terminator is the second NUL in the process environment.
    return environment;
}

bool makePipe(Handle& read, Handle& write, SECURITY_ATTRIBUTES& security) {
    return CreatePipe(read.receive(), write.receive(), &security, 64 * 1024) &&
           SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0);
}

bool readAvailable(HANDLE pipe, std::string& bytes, bool& received, bool& truncated) {
    DWORD available = 0;
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
        return GetLastError() == ERROR_BROKEN_PIPE;
    }
    if (!available) {
        return true;
    }

    char buffer[16 * 1024];
    DWORD count = 0;
    if (!ReadFile(pipe, buffer, std::min(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr)) {
        return GetLastError() == ERROR_BROKEN_PIPE;
    }
    const auto kept = std::min(static_cast<std::size_t>(count), outputLimit - bytes.size());
    truncated |= kept < count;
    bytes.append(buffer, kept);
    received |= count != 0;
    return true;
}

CommandResult runProcess(const std::wstring& directory, const std::vector<std::wstring>& arguments,
                         bool mutation) {
    const auto fail = [](std::wstring message) {
        return CommandResult{-1, {}, encode(message)};
    };
    if (directory.empty()) {
        return fail(L"请选择 Git 仓库目录。");
    }
    const auto executable = findGit();
    if (executable.empty()) {
        return fail(L"找不到 git.exe。请检查 Git for Windows 是否已安装并加入 PATH。");
    }
    auto environment = childEnvironment(mutation);
    if (environment.empty()) {
        return fail(windowsError(L"无法读取 Git 进程环境", GetLastError()));
    }
    auto command = quote(executable) + L" --no-pager";
    for (const auto& argument : arguments) {
        command += L' ';
        command += quote(argument);
    }

    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle outRead, outWrite, errRead, errWrite;
    if (!makePipe(outRead, outWrite, security) || !makePipe(errRead, errWrite, security)) {
        return fail(windowsError(L"无法创建 Git 输出管道", GetLastError()));
    }
    Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!input.valid()) {
        return fail(windowsError(L"无法创建 Git 输入句柄", GetLastError()));
    }

    std::array handles{input.get(), outWrite.get(), errWrite.get()};
    InheritedHandles inherited;
    if (!inherited.initialize(handles)) {
        return fail(windowsError(L"无法设置 Git 进程句柄", GetLastError()));
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.get();
    startup.StartupInfo.hStdOutput = outWrite.get();
    startup.StartupInfo.hStdError = errWrite.get();
    startup.lpAttributeList = inherited.get();
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT |
                            CREATE_SUSPENDED,
                        environment.data(), directory.c_str(), &startup.StartupInfo, &info)) {
        return fail(windowsError(L"无法从所选目录启动 Git", GetLastError()));
    }
    Handle process(info.hProcess), thread(info.hThread);
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (job.valid()) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION options{};
        options.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &options, sizeof(options))) {
            // Some managed hosts prevent nested job membership; the explicit timeout still applies.
            AssignProcessToJobObject(job.get(), process.get());
        }
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        const DWORD error = GetLastError();
        TerminateProcess(process.get(), 1);
        return fail(windowsError(L"无法开始 Git 操作", error));
    }
    thread.close();
    outWrite.close();
    errWrite.close();

    std::string output, diagnostic;
    const auto start = GetTickCount64();
    bool exited = false;
    bool truncatedOutput = false;
    bool truncatedDiagnostic = false;
    for (;;) {
        bool received = false;
        if (!readAvailable(outRead.get(), output, received, truncatedOutput) ||
            !readAvailable(errRead.get(), diagnostic, received, truncatedDiagnostic)) {
            const DWORD error = GetLastError();
            TerminateProcess(process.get(), 1);
            return fail(windowsError(L"无法读取 Git 输出", error));
        }
        if (exited && !received) {
            break;
        }
        if (!mutation && GetTickCount64() - start >= processTimeoutMs) {
            TerminateProcess(process.get(), 1);
            return fail(L"Git 查询超时，请检查仓库路径或远端连接。");
        }
        if (!exited) {
            const DWORD wait = WaitForSingleObject(process.get(), received ? 0 : 5);
            if (wait == WAIT_FAILED) {
                const DWORD error = GetLastError();
                TerminateProcess(process.get(), 1);
                return fail(windowsError(L"无法等待 Git 操作完成", error));
            }
            exited = wait == WAIT_OBJECT_0;
        }
    }

    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process.get(), &exitCode)) {
        return fail(windowsError(L"无法读取 Git 退出状态", GetLastError()));
    }
    if (!mutation && truncatedOutput && !exitCode) {
        return fail(L"Git 查询返回的数据超出当前读取容量。");
    }
    if (truncatedOutput || truncatedDiagnostic) {
        diagnostic += encode(L"\nGit 输出过长，已截断。");
    }
    return {static_cast<int>(std::min<DWORD>(exitCode, INT_MAX)), std::move(output), std::move(diagnostic)};
}

Result<std::string> read(const std::wstring& directory,
                         std::initializer_list<std::wstring_view> arguments) {
    const std::vector<std::wstring> command(arguments.begin(), arguments.end());
    auto result = runProcess(directory, command, false);
    if (result.exitCode != 0) {
        auto detail = decode(result.error);
        removeLineEnd(detail);
        if (detail.empty()) {
            detail = L"Git 退出码 " + std::to_wstring(result.exitCode);
        }
        return {{}, std::move(detail)};
    }
    return {std::move(result.output), {}};
}

std::string_view nextLine(std::string_view& input) {
    const auto end = input.find('\n');
    auto line = input.substr(0, end);
    input.remove_prefix(end == std::string_view::npos ? input.size() : end + 1);
    if (line.ends_with('\r')) {
        line.remove_suffix(1);
    }
    return line;
}

bool nextField(std::string_view& input, std::string_view& value) {
    const auto end = input.find('\0');
    if (end == std::string_view::npos) {
        return false;
    }
    value = input.substr(0, end);
    input.remove_prefix(end + 1);
    return true;
}

bool usableBranch(std::wstring_view name) {
    return !name.empty() && name != L"HEAD" && !name.starts_with(L"ugit-stash/");
}

bool validRevision(std::wstring_view revision) {
    const auto isHex = [](wchar_t value) {
        return (value >= L'0' && value <= L'9') || (value >= L'a' && value <= L'f') ||
               (value >= L'A' && value <= L'F');
    };
    if ((revision.size() == 40 || revision.size() == 64) &&
        std::all_of(revision.begin(), revision.end(), isHex)) {
        return true;
    }
    const auto prefix = revision.starts_with(localPrefix) ? localPrefix : originPrefix;
    return revision.starts_with(prefix) && usableBranch(revision.substr(prefix.size())) &&
           revision.find_first_of(L" ~^:?*[\\") == std::wstring_view::npos &&
           revision.find(L"@{") == std::wstring_view::npos && revision.find(L"..") == std::wstring_view::npos &&
           std::none_of(revision.begin(), revision.end(), [](wchar_t character) {
               return character < L' ' || character == 127;
           });
}

} // namespace

CommandResult run(const std::wstring& repo, const std::vector<std::wstring>& args, bool mutation) {
    return runProcess(repo, args, mutation);
}

std::wstring fromUtf8(std::string_view text) {
    return decode(text);
}

Result<Repository> inspectRepository(const std::wstring& path) {
    const auto output = read(path, {L"rev-parse", L"--path-format=absolute", L"--show-toplevel"});
    if (!output.error.empty()) {
        return {{}, output.error};
    }
    auto root = decode(output.value);
    removeLineEnd(root);
    if (root.empty()) {
        return {{}, L"所选目录没有 Git 工作区。"};
    }
    std::replace(root.begin(), root.end(), L'/', L'\\');
    const auto last = root.find_last_of(L'\\');
    auto name = last != std::wstring::npos ? root.substr(last + 1) : root;
    if (name.empty()) {
        name = root;
    }
    return {{std::move(root), std::move(name)}, {}};
}

Result<std::vector<Branch>> loadBranches(const std::wstring& repo, bool checkOrigin) {
    const auto local = read(repo, {L"for-each-ref", L"--format=%(refname)%00%(symref)%00%(HEAD)",
                                   L"--sort=refname", L"refs/heads", L"refs/remotes/origin"});
    if (!local.error.empty()) {
        return {{}, local.error};
    }

    std::vector<Branch> branches;
    std::unordered_set<std::wstring> seen;
    std::string_view output(local.value);
    while (!output.empty()) {
        auto line = nextLine(output);
        std::string_view value, symbolicRef;
        if (!nextField(line, value) || !nextField(line, symbolicRef)) {
            return {{}, L"Git 返回了无法读取的分支列表。"};
        }
        if (!symbolicRef.empty()) {
            continue;
        }
        auto ref = decode(value);
        const auto prefix = ref.starts_with(localPrefix) ? localPrefix : originPrefix;
        if (!ref.starts_with(prefix)) {
            continue;
        }
        auto name = ref.substr(prefix.size());
        if (usableBranch(name) && seen.insert(name).second) {
            Branch branch{std::move(name), std::move(ref), true, prefix == localPrefix && line == "*"};
            if (branch.current) {
                branches.insert(branches.begin(), std::move(branch));
            } else {
                branches.push_back(std::move(branch));
            }
        }
    }
    if (checkOrigin) {
        const auto remote = read(repo, {L"ls-remote", L"--heads", L"origin"});
        if (remote.error.empty()) {
            output = remote.value;
            while (!output.empty()) {
                constexpr std::string_view advertisedPrefix = "refs/heads/";
                const auto line = nextLine(output);
                const auto tab = line.find('\t');
                if (tab == std::string_view::npos || !line.substr(tab + 1).starts_with(advertisedPrefix)) {
                    continue;
                }
                auto name = decode(line.substr(tab + 1 + advertisedPrefix.size()));
                if (usableBranch(name) && seen.insert(name).second) {
                    auto ref = std::wstring(originPrefix) + name;
                    branches.push_back({std::move(name), std::move(ref), false, false});
                }
            }
        }
    }
    return {std::move(branches), {}};
}

Result<std::vector<Commit>> loadCommits(const std::wstring& repo, const std::wstring& revision,
                                      std::size_t offset, std::size_t count) {
    if (!validRevision(revision)) {
        return {{}, L"请选择有效的本地分支、origin 跟踪分支或完整提交哈希。"};
    }
    if (!count || count > 500 || offset > INT_MAX) {
        return {{}, L"Git 提交分页参数无效。"};
    }
    const auto skip = L"--skip=" + std::to_wstring(offset);
    const auto size = L"--max-count=" + std::to_wstring(count);
    const auto tip = revision + L"^{commit}";
    const auto history = read(repo, {L"log", L"-z", L"--format=%H%x00%s%x00%an%x00%aI", L"--encoding=UTF-8",
                                     L"--no-show-signature", L"--no-color", L"--no-decorate",
                                     L"--no-notes", skip, size, L"--end-of-options", tip, L"--"});
    if (!history.error.empty()) {
        return {{}, history.error};
    }
    std::vector<Commit> commits;
    commits.reserve(count);
    std::string_view output(history.value);
    while (!output.empty()) {
        std::array<std::string_view, 4> fields{};
        for (auto& field : fields) {
            if (!nextField(output, field)) {
                return {{}, L"Git 返回了无法读取的提交记录。"};
            }
        }
        commits.push_back({decode(fields[0]), decode(fields[1]), decode(fields[2]), decode(fields[3])});
    }
    return {std::move(commits), {}};
}

} // namespace git
