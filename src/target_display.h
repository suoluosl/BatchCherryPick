#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace display {

struct Target {
    std::wstring path;
    std::wstring branch;
};

inline std::wstring path(std::wstring_view value) {
    std::wstring text(value);
    const bool drive = value.size() >= 3 && value[1] == L':' && (value[2] == L'/' || value[2] == L'\\');
    if (drive || value.starts_with(L"//") || value.starts_with(L"\\\\")) {
        std::replace(text.begin(), text.end(), L'/', L'\\');
    }
    return text;
}

inline std::wstring target(std::wstring_view repositoryPath, std::wstring_view branch) {
    return L"分支：" + std::wstring(branch) + L"  ·  仓库：" + path(repositoryPath);
}

} // namespace display
