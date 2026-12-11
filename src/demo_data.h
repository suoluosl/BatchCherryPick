#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace demo {

struct Commit {
    std::wstring id;
    std::wstring subject;
    std::wstring author;
    std::wstring time;
};

inline constexpr const wchar_t* RepositoryNames[] = {L"游戏客户端", L"美服发布", L"国服发布"};
inline constexpr const wchar_t* BranchNames[] = {L"main", L"release/december", L"develop"};

inline std::vector<Commit> sampleCommits(int sourceRepoIndex, int branchIndex) {
    constexpr std::array<const wchar_t*, 12> subjects{
        L"修复结算页奖励图标偶发错位",
        L"优化衣柜筛选后的列表刷新",
        L"调整活动入口的展示顺序",
        L"补齐商店商品的多语言文案",
        L"缩短首次打开图鉴时的加载时间",
        L"修复换装预览的背景闪烁",
        L"更新冬季活动的资源清单",
        L"统一任务列表的奖励排序规则",
        L"修正重连后的邮件未读数",
        L"增加设置页的手柄导航支持",
        L"保留切换场景前的音量设置",
        L"改善高分辨率下的头像缩略图"
    };
    constexpr std::array<const wchar_t*, 7> authors{
        L"林夏", L"周明远", L"Mia Chen", L"赵亦然", L"Alex Lin", L"许言", L"陈禾"
    };
    constexpr std::array<const wchar_t*, 7> modules{
        L"成就面板", L"好友请求", L"任务追踪", L"角色预览", L"消息中心", L"活动日历", L"新手提示"
    };
    constexpr std::array<const wchar_t*, 5> changes{
        L"补充空状态提示", L"调整加载顺序", L"修正排版间距", L"完善缓存更新", L"修复状态同步"
    };
    constexpr wchar_t hexDigits[] = L"0123456789abcdef";
    constexpr std::size_t commitsPerBranch = 82;
    const int repo = sourceRepoIndex >= 0 && sourceRepoIndex < 3 ? sourceRepoIndex : 0;
    const int branch = branchIndex >= 0 && branchIndex < 3 ? branchIndex : 0;
    const auto variant = static_cast<std::size_t>(repo * 3 + branch);

    std::vector<Commit> commits;
    commits.reserve(commitsPerBranch);
    for (std::size_t index = 0; index < commitsPerBranch; ++index) {
        const std::size_t sequence = variant * commitsPerBranch + index;
        std::uint64_t seed = sequence + 1;
        std::wstring id(40, L'0');
        for (auto& digit : id) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            digit = hexDigits[seed >> 60];
        }

        std::wstring subject;
        if (index < subjects.size()) {
            subject = subjects[(index + variant) % subjects.size()];
        } else {
            subject = std::wstring(changes[(sequence / modules.size()) % changes.size()]) +
                      L" · " + modules[sequence % modules.size()];
        }

        const int minute = 1440 + 665 - static_cast<int>(index) * 15 - static_cast<int>(variant) * 7;
        const int hour = minute % 1440 / 60;
        wchar_t date[24]{};
        std::swprintf(date, std::size(date), L"12-%02d %02d:%02d", 9 + minute / 1440,
                      hour, minute % 60);
        commits.push_back({
            std::move(id), std::move(subject), authors[(sequence * 3) % authors.size()], date
        });
    }
    return commits;
}

} // namespace demo
