#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace git {

template<class T>
struct Result {
    T value{};
    std::wstring error;
};

struct Repository {
    std::wstring path;
    std::wstring name;
};

struct Branch {
    std::wstring name;
    std::wstring ref;
    bool localAvailable = false;
    bool current = false;
};

struct Commit {
    std::wstring id, subject, author, time;
};

struct CommandResult {
    int exitCode = -1;
    std::string output;
    std::string error;
};

CommandResult run(const std::wstring& repo, const std::vector<std::wstring>& args, bool mutation = false);
std::wstring fromUtf8(std::string_view text);

Result<Repository> inspectRepository(const std::wstring& path);
Result<std::vector<Branch>> loadBranches(const std::wstring& repo, bool checkOrigin);
Result<std::vector<Commit>> loadCommits(const std::wstring& repo, const std::wstring& revision,
                                      std::size_t offset, std::size_t count);

} // namespace git
