#pragma once

#include "git.h"
#include "target_display.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workflow {

struct Target { std::wstring path, branch; };
struct Plan {
    std::wstring sourcePath, sourceBranch;
    std::vector<std::wstring> commits;
    std::vector<Target> targets;
};
struct Conflict { Target target; std::wstring failedCommit, detail; std::size_t applied; };
enum class FailureChoice { KeepApplied, UndoApplied };
struct AlreadyApplied { Target target; std::wstring commit; bool inHistory; std::size_t applied; };
enum class AlreadyAppliedChoice { AbortBatch, Skip };
struct Outcome {
    Target target;
    bool pushed = false;
    bool pushFailed = false;
    std::wstring detail;
    bool recoveryRequired = false;
    bool batchAborted = false;
    bool allSkipped = false;
    std::size_t skipped = 0;
};

namespace detail {

constexpr std::wstring_view Heads = L"refs/heads/";
constexpr std::wstring_view Origin = L"refs/remotes/origin/";

inline std::wstring shortBranch(std::wstring_view branch) {
    if (branch.starts_with(Heads)) branch.remove_prefix(Heads.size());
    else if (branch.starts_with(Origin)) branch.remove_prefix(Origin.size());
    if (branch.empty() || branch.starts_with(L"-") || branch == L"HEAD" || branch.find(L'\0') != branch.npos) return {};
    return std::wstring(branch);
}

inline bool oid(std::wstring_view value) {
    return (value.size() == 40 || value.size() == 64) && std::all_of(value.begin(), value.end(), [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
    });
}

inline std::wstring line(std::string_view raw) {
    while (raw.ends_with('\n') || raw.ends_with('\r')) raw.remove_suffix(1);
    return git::fromUtf8(raw);
}

inline std::wstring diagnostic(const git::CommandResult& result) {
    std::wstring text = line(result.error.empty() ? result.output : result.error);
    if (text.empty()) text = L"Git 返回状态 " + std::to_wstring(result.exitCode);
    return text;
}

inline bool equalFolded(std::wstring_view first, std::wstring_view second) {
    return CompareStringOrdinal(first.data(), static_cast<int>(first.size()), second.data(),
                                static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
}

struct Head { std::wstring ref, commit; };

class Operation {
public:
    Operation(const Plan& plan, const Target& target, const std::function<void(const std::wstring&)>& log,
              const std::function<FailureChoice(const Conflict&)>& resolve,
              const std::function<AlreadyAppliedChoice(const AlreadyApplied&)>& chooseAlreadyApplied)
        : plan_(plan), log_(log), resolve_(resolve), chooseAlreadyApplied_(chooseAlreadyApplied),
          outcome_{target, false, false, {}},
          repo_(target.path), branch_(shortBranch(target.branch)), source_(shortBranch(plan.sourceBranch)),
          targetRef_(std::wstring(Heads) + branch_), trackingRef_(std::wstring(Origin) + branch_) {}

    bool blocked = false;
    std::wstring key;

    Outcome run(const std::vector<std::wstring>& blockedRepos) {
        report(L"开始执行");
        const auto common = read({L"rev-parse", L"--path-format=absolute", L"--git-common-dir"});
        if (common.exitCode != 0 || common.output.empty()) {
            add(L"无法识别目标 Git 仓库：" + diagnostic(common));
            return std::move(outcome_);
        }
        key = line(common.output);
        std::replace(key.begin(), key.end(), L'/', L'\\');
        if (std::any_of(blockedRepos.begin(), blockedRepos.end(), [&](const auto& candidate) { return equalFolded(key, candidate); })) {
            add(L"该仓库上一目标的恢复需要手动处理，已跳过此目标。");
            return std::move(outcome_);
        }
        if (const auto pending = pendingOperation(); !pending.empty()) {
            stop(pending);
            return std::move(outcome_);
        }
        if (source_.empty() || branch_.empty() || !validBranch(source_) || !validBranch(branch_)) {
            add(L"源分支或目标分支名称无效。");
            return std::move(outcome_);
        }
        if (!currentHead(original_)) {
            add(L"无法读取目标仓库当前 HEAD 或原分支。");
            return std::move(outcome_);
        }
        const auto unmerged = read({L"diff", L"--name-only", L"--diff-filter=U", L"-z"});
        if (unmerged.exitCode != 0 || !unmerged.output.empty()) {
            stop(L"目标仓库已有未合并文件，需先处理当前工作区。");
            return std::move(outcome_);
        }

        if (!fetchSource()) return std::move(outcome_);
        report(L"更新目标远端跟踪引用");
        if (!require(fetch(L"origin", L"+" + targetRef_ + L":" + trackingRef_), L"读取目标远端分支失败")) {
            return std::move(outcome_);
        }
        const auto upstream = read({L"rev-parse", L"--verify", trackingRef_ + L"^{commit}"});
        const auto upstreamTip = line(upstream.output);
        if (upstream.exitCode != 0 || !oid(upstreamTip)) {
            add(L"读取目标远端提交失败：" + diagnostic(upstream));
            return std::move(outcome_);
        }

        if (!saveWorktree()) {
            outcome_.recoveryRequired = blocked;
            return std::move(outcome_);
        }
        apply(upstreamTip);
        restoreWorktree();
        outcome_.recoveryRequired = blocked;
        return std::move(outcome_);
    }

private:
    const Plan& plan_;
    const std::function<void(const std::wstring&)>& log_;
    const std::function<FailureChoice(const Conflict&)>& resolve_;
    const std::function<AlreadyAppliedChoice(const AlreadyApplied&)>& chooseAlreadyApplied_;
    Outcome outcome_;
    std::wstring repo_, branch_, source_, targetRef_, trackingRef_;
    Head original_;
    std::wstring stash_;

    void report(const std::wstring& text) const {
        if (log_) log_(display::target(outcome_.target.path, branch_) + L"  ·  " + text);
    }
    void add(std::wstring text) {
        report(text);
        if (!outcome_.detail.empty()) outcome_.detail += L"\r\n";
        outcome_.detail += text;
    }
    void stop(std::wstring text) { blocked = true; add(std::move(text)); }

    git::CommandResult read(const std::vector<std::wstring>& args) const { return git::run(repo_, args); }
    git::CommandResult write(const std::vector<std::wstring>& args) const { return git::run(repo_, args, true); }

    bool require(const git::CommandResult& result, const wchar_t* what) {
        if (result.exitCode == 0) return true;
        add(std::wstring(what) + L"：" + diagnostic(result));
        return false;
    }

    bool validBranch(const std::wstring& name) const {
        return read({L"check-ref-format", std::wstring(Heads) + name}).exitCode == 0;
    }

    bool currentHead(Head& head, std::wstring_view expectedParent = {}) const {
        const auto current = read({L"symbolic-ref", L"--quiet", L"HEAD"});
        if (current.exitCode != 0 && current.exitCode != 1) return false;
        const auto tip = expectedParent.empty() ? read({L"rev-parse", L"--verify", L"HEAD"})
                                                : read({L"rev-list", L"--parents", L"-n", L"1", L"HEAD", L"--"});
        head.ref = current.exitCode == 0 ? line(current.output) : std::wstring{};
        head.commit = line(tip.output);
        if (!expectedParent.empty()) {
            const auto separator = head.commit.find(L' ');
            if (separator == head.commit.npos || head.commit.substr(separator + 1) != expectedParent) return false;
            head.commit.resize(separator);
        }
        return (current.exitCode == 1 || head.ref.starts_with(Heads)) && tip.exitCode == 0 && oid(head.commit);
    }

    std::wstring pendingOperation() const {
        const auto paths = read({L"rev-parse", L"--path-format=absolute", L"--git-path", L"CHERRY_PICK_HEAD",
                                 L"--git-path", L"MERGE_HEAD", L"--git-path", L"REVERT_HEAD", L"--git-path", L"REBASE_HEAD",
                                 L"--git-path", L"rebase-merge", L"--git-path", L"rebase-apply", L"--git-path", L"sequencer",
                                 L"--git-path", L"BISECT_START"});
        if (paths.exitCode != 0) return L"无法检查仓库是否有正在进行的 Git 操作。";
        std::string_view remaining(paths.output);
        std::size_t checked = 0;
        while (!remaining.empty()) {
            const auto end = remaining.find('\n');
            const auto path = line(remaining.substr(0, end));
            if (path.empty()) return L"无法核对正在进行的 Git 操作。";
            if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                const auto slash = path.find_last_of(L"/\\");
                return L"仓库已有进行中的 Git 操作（" + path.substr(slash == path.npos ? 0 : slash + 1) + L"），请先手动处理。";
            }
            const DWORD code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) return L"无法核对仓库 Git 操作状态。";
            ++checked;
            if (end == remaining.npos) break;
            remaining.remove_prefix(end + 1);
        }
        return checked == 8 ? std::wstring{} : L"无法核对正在进行的 Git 操作。";
    }

    git::CommandResult fetch(const std::wstring& remote, const std::wstring& ref) const {
        git::CommandResult result;
        for (unsigned attempt = 1; attempt <= 3; ++attempt) {
            result = write({L"fetch", L"--no-tags", L"--no-prune", L"--no-prune-tags", L"--no-recurse-submodules", L"--", remote, ref});
            const auto details = result.error + result.output;
            if (result.exitCode == 0 || attempt == 3 || details.find("cannot lock ref") == std::string::npos ||
                details.find(" is at ") == std::string::npos || details.find(" but expected ") == std::string::npos) break;
            report(L"检测到引用被其他进程更新，稍后重试");
            Sleep(250 * attempt);
        }
        return result;
    }

    std::wstring missingCommit() const {
        for (const auto& commit : plan_.commits) {
            const auto object = read({L"cat-file", L"-t", commit});
            if (object.exitCode != 0 || line(object.output) != L"commit") return commit;
        }
        return {};
    }

    bool fetchSource() {
        report(L"获取源分支提交");
        const auto upstream = fetch(L"origin", std::wstring(Heads) + source_);
        auto absent = missingCommit();
        if (upstream.exitCode == 0 && absent.empty()) return true;

        if (!plan_.sourcePath.empty()) {
            const auto sourceRepo = git::inspectRepository(plan_.sourcePath);
            if (sourceRepo.error.empty()) {
                std::wstring sourceRef = plan_.sourceBranch;
                if (!sourceRef.starts_with(Heads) && !sourceRef.starts_with(Origin)) {
                    sourceRef = std::wstring(Heads) + source_;
                    if (git::run(sourceRepo.value.path, {L"show-ref", L"--verify", L"--quiet", sourceRef}).exitCode != 0) {
                        sourceRef = std::wstring(Origin) + source_;
                    }
                }
                report(L"从所选源仓库获取提交");
                const auto local = fetch(sourceRepo.value.path, sourceRef);
                absent = missingCommit();
                if (local.exitCode == 0 && absent.empty()) return true;
                if (local.exitCode != 0) report(L"获取本地源分支失败：" + diagnostic(local));
            } else {
                report(L"无法读取所选源仓库：" + sourceRepo.error);
            }
        }
        if (!absent.empty()) add(L"目标仓库缺少选中的提交 " + absent + L"。");
        else add(L"获取源分支失败：" + diagnostic(upstream));
        return false;
    }

    git::CommandResult status() const {
        return read({L"status", L"--porcelain=v1", L"-z", L"--untracked-files=all", L"--ignore-submodules=none"});
    }

    bool saveWorktree() {
        if (const auto pending = pendingOperation(); !pending.empty()) { stop(pending); return false; }
        Head current;
        if (!currentHead(current) || current.ref != original_.ref || current.commit != original_.commit) {
            stop(L"仓库的当前提交或分支已变化，请重新执行。");
            return false;
        }
        const auto changes = status();
        if (!require(changes, L"读取工作区状态失败")) return false;
        if (changes.output.empty()) return true;

        static std::atomic<unsigned> sequence{0};
        const std::wstring marker = L"BatchCherryPick-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                    std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(sequence.fetch_add(1));
        report(L"暂存原工作区，包含已暂存和未跟踪文件");
        const auto saved = write({L"stash", L"push", L"--include-untracked", L"-m", marker});
        const auto entries = read({L"stash", L"list", L"--format=%H%x09%gs"});
        std::string_view remaining(entries.output);
        while (!remaining.empty()) {
            const auto end = remaining.find('\n');
            const auto entry = line(remaining.substr(0, end));
            const auto tab = entry.find(L'\t');
            if (tab != entry.npos && entry.substr(tab + 1).ends_with(L": " + marker) && oid(entry.substr(0, tab))) {
                stash_ = entry.substr(0, tab);
                break;
            }
            if (end == remaining.npos) break;
            remaining.remove_prefix(end + 1);
        }
        if (stash_.empty()) {
            stop(L"无法确认本次工作区暂存（" + marker + L"）。请检查工作区和 stash 列表。" +
                 (saved.exitCode != 0 ? L"\r\n" + diagnostic(saved) : L""));
            return false;
        }
        const auto clean = status();
        if (saved.exitCode != 0 || clean.exitCode != 0 || !clean.output.empty()) {
            stop(L"工作区暂存后仍有变更或状态不明，请检查工作区。已保留暂存 " + stash_ + L"。");
            return false;
        }
        return true;
    }

    bool checkedOut(const std::wstring& ref, const std::wstring& expected = {}) const {
        Head actual;
        return currentHead(actual) && actual.ref == ref && (expected.empty() || actual.commit == expected);
    }

    bool cleanTargetAt(const std::wstring& expected) const {
        if (!checkedOut(targetRef_, expected) || !pendingOperation().empty()) return false;
        const auto changes = status();
        return changes.exitCode == 0 && changes.output.empty();
    }

    bool skipAlreadyApplied(const std::wstring& commit, bool inHistory, const std::wstring& expected,
                            std::size_t applied) {
        report(L"提交 " + commit + (inHistory ? L" 已在目标分支历史中。" : L" 重放后没有产生变更。"));
        auto choice = AlreadyAppliedChoice::AbortBatch;
        if (chooseAlreadyApplied_) {
            try {
                choice = chooseAlreadyApplied_({outcome_.target, commit, inHistory, applied});
            } catch (...) {
                report(L"未取得跳过确认。");
            }
        }
        if (choice != AlreadyAppliedChoice::Skip) {
            outcome_.batchAborted = true;
            add(L"批次已停止，当前目标未推送，后续目标未执行。");
            if (applied) {
                add(L"当前目标已拣选的 " + std::to_wstring(applied) + L" 条提交保留在本地分支。");
            }
            return false;
        }
        if (!cleanTargetAt(expected)) {
            stop(L"确认后目标分支或工作区已变化，未跳过提交，请手动检查。");
            return false;
        }
        ++outcome_.skipped;
        report(L"已跳过提交 " + commit + L"。");
        return true;
    }

    void apply(const std::wstring& upstreamTip) {
        report(L"切换到目标分支");
        const auto local = read({L"show-ref", L"--verify", L"--quiet", targetRef_});
        if (local.exitCode != 0 && local.exitCode != 1) { require(local, L"无法核对目标分支"); return; }
        const auto checkout = local.exitCode == 0
            ? write({L"checkout", L"--no-overwrite-ignore", L"--no-recurse-submodules", L"--no-guess", branch_, L"--"})
            : write({L"checkout", L"--no-overwrite-ignore", L"--no-recurse-submodules", L"--track", L"-b", branch_, trackingRef_, L"--"});
        if (!require(checkout, L"切换目标分支失败")) return;
        if (!checkedOut(targetRef_)) { stop(L"当前分支与预期目标不一致，请手动检查。"); return; }

        Head before;
        if (!currentHead(before) || before.ref != targetRef_ || !cleanTargetAt(before.commit)) {
            stop(L"无法确认更新前的目标分支状态，请手动检查。");
            return;
        }
        const auto ancestor = read({L"merge-base", L"--is-ancestor", before.commit, upstreamTip});
        if (ancestor.exitCode == 1) {
            add(L"本地目标分支 " + branch_ + L" 含有未推送的提交。请先处理这些提交，再重新拣选。");
            return;
        }
        if (!require(ancestor, L"无法确认目标分支与远端的关系")) return;
        if (!cleanTargetAt(before.commit)) {
            stop(L"目标分支或工作区在更新前已变化，请手动检查。");
            return;
        }

        report(L"变基更新目标分支");
        const auto rebase = write({L"-c", L"rebase.backend=merge", L"-c", L"rebase.updateRefs=false",
                                   L"-c", L"rebase.autoStash=false", L"-c", L"rebase.autoSquash=false",
                                   L"rebase", L"--no-autostash", L"--no-autosquash", L"--no-update-refs",
                                   L"--", upstreamTip});
        if (rebase.exitCode != 0) {
            add(L"变基更新目标分支失败：" + diagnostic(rebase));
            if (const auto pending = pendingOperation(); !pending.empty()) {
                stop(L"检测到未完成的 Git 操作，未自动中止，请手动检查。 " + pending);
            } else if (!cleanTargetAt(before.commit)) {
                stop(L"变基失败后目标分支或工作区已变化，请手动检查。");
            }
            return;
        }
        Head base;
        if (!currentHead(base) || base.ref != targetRef_ || base.commit != upstreamTip ||
            !cleanTargetAt(upstreamTip)) {
            stop(L"变基完成后目标分支或工作区状态不符合预期，请手动检查。");
            return;
        }

        std::wstring last = base.commit;
        std::size_t applied = 0;
        for (const auto& commit : plan_.commits) {
            const auto ancestor = read({L"merge-base", L"--is-ancestor", commit, last});
            if (ancestor.exitCode == 0) {
                if (!cleanTargetAt(last)) {
                    stop(L"目标分支或工作区已变化，无法确认此前提交，请手动检查。");
                    return;
                }
                if (!skipAlreadyApplied(commit, true, last, applied)) return;
                continue;
            }
            if (ancestor.exitCode != 1) {
                require(ancestor, L"无法确认目标分支的提交历史");
                return;
            }
            report(L"Cherry-pick " + commit);
            const auto pick = write({L"cherry-pick", L"--no-rerere-autoupdate", commit});
            if (pick.exitCode != 0) {
                if (rejectPick(commit, pick, base.commit, last, applied)) continue;
                return;
            }
            Head current;
            if (!currentHead(current, last) || current.ref != targetRef_ || current.commit == last) {
                stop(L"拣选完成后无法确认目标分支的新提交，请手动检查。");
                return;
            }
            last = std::move(current.commit);
            ++applied;
        }

        if (!cleanTargetAt(last)) { stop(L"推送前发现目标工作区或分支状态变化，已停止。"); return; }
        if (!applied) {
            outcome_.allSkipped = true;
            add(L"该目标的提交已全部跳过，无需推送。");
            return;
        }
        report(L"开始推送目标分支");
        const auto push = write({L"push", L"--no-follow-tags", L"--recurse-submodules=no", L"--", L"origin",
                                 last + L":" + targetRef_});
        outcome_.pushed = push.exitCode == 0;
        outcome_.pushFailed = !outcome_.pushed;
        if (outcome_.pushed) add(L"已推送 " + branch_ + L"。");
        else add(L"未确认推送成功。提交保留在本地分支 " + branch_ + L"，请核对远端后手动推送。\r\n" + diagnostic(push));
    }

    bool rejectPick(const std::wstring& failed, const git::CommandResult& pick, const std::wstring& base,
                    const std::wstring& last, std::size_t applied) {
        const auto conflictFiles = read({L"diff", L"--name-only", L"--diff-filter=U", L"-z"});
        const auto marker = read({L"rev-parse", L"--verify", L"--quiet", L"CHERRY_PICK_HEAD"});
        const bool conflict = conflictFiles.exitCode == 0 && !conflictFiles.output.empty();
        const auto reportFailure = [&] {
            add(L"拣选 " + failed + (conflict ? L" 发生冲突。\r\n" : L" 失败。\r\n") + diagnostic(pick));
        };

        bool emptyReplay = false;
        if (marker.exitCode == 0) {
            if (!equalFolded(line(marker.output), failed) || !checkedOut(targetRef_, last)) {
                reportFailure();
                stop(L"无法确认待中止操作属于本次拣选，请手动检查。");
                return false;
            }
            if (pick.exitCode == 1 && conflictFiles.exitCode == 0 && !conflict) {
                const auto changes = status();
                emptyReplay = changes.exitCode == 0 && changes.output.empty();
            }
            const auto abort = write({L"cherry-pick", L"--abort"});
            if (abort.exitCode != 0) {
                reportFailure();
                stop(L"无法中止本次拣选：" + diagnostic(abort));
                return false;
            }
        }
        if (!cleanTargetAt(last)) {
            reportFailure();
            stop(L"拣选失败后工作区状态需要手动检查。");
            return false;
        }
        if (emptyReplay && read({L"diff-tree", L"--root", L"--quiet", L"--no-ext-diff",
                                 L"--ignore-submodules=none", failed, L"--"}).exitCode == 1) {
            return skipAlreadyApplied(failed, false, last, applied);
        }
        reportFailure();
        if (applied == 0) return false;

        FailureChoice choice = FailureChoice::KeepApplied;
        if (conflict && resolve_) {
            try {
                choice = resolve_({outcome_.target, failed, diagnostic(pick), applied});
            } catch (...) {
                report(L"未取得回退确认，保留本次已拣选提交。");
            }
        }
        if (choice != FailureChoice::UndoApplied) {
            add(L"保留本地分支 " + branch_ + L" 中已拣选的 " + std::to_wstring(applied) + L" 个提交。");
            return false;
        }
        if (!cleanTargetAt(last)) {
            stop(L"确认后工作区或目标分支已变化，保留当前状态供手动检查。");
            return false;
        }
        const auto undo = write({L"reset", L"--keep", base});
        if (undo.exitCode != 0 || !cleanTargetAt(base)) {
            stop(L"回退本次拣选未完成，请检查目标分支 " + branch_ + L"。" +
                 (undo.exitCode != 0 ? L"\r\n" + diagnostic(undo) : L""));
            return false;
        }
        add(L"已回退本次拣选，目标分支保留快进后的状态。");
        return false;
    }

    void restoreWorktree() {
        if (!blocked) restoreCheckout();
        if (stash_.empty()) return;
        if (blocked) { add(L"已保留本次工作区暂存 " + stash_ + L"。"); return; }
        if (!originalBranchUnchanged()) {
            stop(L"原分支在恢复期间已变化，未应用暂存，请手动检查。已保留暂存 " + stash_ + L"。");
            return;
        }
        const auto applied = write({L"stash", L"apply", L"--index", stash_});
        if (applied.exitCode != 0) {
            stop(L"恢复原工作区暂存时失败，请检查工作区。已保留暂存 " + stash_ + L"。\r\n" + diagnostic(applied));
            return;
        }
        report(L"已恢复原工作区和暂存区，保留恢复备份 " + stash_);
    }

    bool originalBranchUnchanged() const {
        if (original_.ref.empty() || original_.ref == targetRef_) return true;
        const auto tip = read({L"rev-parse", L"--verify", original_.ref + L"^{commit}"});
        return tip.exitCode == 0 && line(tip.output) == original_.commit;
    }

    void restoreCheckout() {
        if (const auto pending = pendingOperation(); !pending.empty()) { stop(pending); return; }
        const auto changes = status();
        if (changes.exitCode != 0 || !changes.output.empty()) { stop(L"退出时发现工作区状态变化，请手动检查。"); return; }
        if (!originalBranchUnchanged()) {
            stop(L"原分支在执行期间已变化，未切回原分支，请手动检查。");
            return;
        }
        Head current;
        if (!currentHead(current) || (current.ref != original_.ref && current.ref != targetRef_) ||
            (current.ref.empty() && current.commit != original_.commit)) {
            stop(L"退出时当前检出状态已变化，请手动检查。");
            return;
        }
        if (current.ref == original_.ref && (!original_.ref.empty() || current.commit == original_.commit)) return;

        const auto restored = original_.ref.empty()
            ? write({L"checkout", L"--no-overwrite-ignore", L"--no-recurse-submodules", L"--detach", original_.commit, L"--"})
            : write({L"checkout", L"--no-overwrite-ignore", L"--no-recurse-submodules", L"--no-guess", original_.ref.substr(Heads.size()), L"--"});
        if (restored.exitCode != 0 ||
            !checkedOut(original_.ref, original_.ref == targetRef_ ? std::wstring{} : original_.commit)) {
            stop(L"无法恢复原检出状态，请手动检查。" +
                 (restored.exitCode != 0 ? L"\r\n" + diagnostic(restored) : L""));
            return;
        }
        report(L"已恢复原检出状态");
    }
};

} // namespace detail

inline std::vector<Outcome> execute(const Plan& plan, const std::function<void(const std::wstring&)>& log,
                                    const std::function<FailureChoice(const Conflict&)>& resolve,
                                    const std::function<AlreadyAppliedChoice(const AlreadyApplied&)>& chooseAlreadyApplied = {}) {
    static std::mutex serial;
    std::lock_guard lock(serial);
    std::vector<Outcome> results;
    results.reserve(plan.targets.size());
    if (plan.commits.empty() || !std::all_of(plan.commits.begin(), plan.commits.end(), detail::oid)) {
        for (const auto& target : plan.targets) results.push_back({target, false, false, L"请选择有效的完整提交哈希。"});
        return results;
    }
    std::vector<std::wstring> blocked;
    for (const auto& target : plan.targets) {
        detail::Operation operation(plan, target, log, resolve, chooseAlreadyApplied);
        results.push_back(operation.run(blocked));
        if (results.back().batchAborted) break;
        if (operation.blocked) blocked.push_back(std::move(operation.key));
    }
    return results;
}

} // namespace workflow
