#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <winver.h>

#include "branch_tooltip.h"
#include "chrome.h"
#include "config_dialog.h"
#include "demo_data.h"
#include "execution_overlay.h"
#include "git_requests.h"
#include "preview_dialog.h"
#include "repo_dialog.h"
#include "resource.h"
#include "settings.h"
#include "target_display.h"
#include "theme.h"
#include "usage_dialog.h"
#include "workflow_messages.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

constexpr wchar_t WindowClass[] = L"BatchCherryPickWindow";
constexpr std::size_t PageSize = 50;
constexpr UINT_PTR PreviewTimer = 1;
constexpr UINT InitReal = WM_APP + 12;
constexpr wchar_t SearchHint[] = L"搜索标题、作者或哈希";
constexpr int TargetRowHeight = 65;
constexpr int SourcePickerHeight = 27;

enum ControlId {
    SourceRepo = 1001, SourceBranch = 1003, Search = 1005, Clear = 1007, CommitList,
    Status, Copy, More, ToggleLog, Log, GroupSelect, SaveGroup, AddTarget, Execute, TargetPanel,
    ManageRepos, ToggleTheme, Usage, ManageGroups, RefreshCommits, ClearLog
};

struct Destination {
    int repo;
    int branch;
};

struct TargetRow {
    Destination destination;
    HWND repo;
    HWND branch;
    HWND remove;
    std::wstring path;
    std::wstring ref;
};

struct Group {
    std::wstring name;
    int repo;
    int branch;
    std::vector<Destination> targets;
};

struct CommitRow {
    std::wstring id;
    std::wstring shortId;
    std::wstring subject;
    std::wstring author;
    std::wstring time;
    std::wstring searchable;
    std::int64_t authored = 0;
};

struct ButtonSurface {
    COLORREF color;
    HBRUSH brush;
};

struct Placement {
    HWND control;
    int x, y, width, height;
};

constexpr UINT LayoutFlags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS;

void placeControls(const std::vector<Placement>& controls) {
    HDWP batch = BeginDeferWindowPos(static_cast<int>(controls.size()));
    for (const auto& item : controls) {
        if (!batch) break;
        batch = DeferWindowPos(batch, item.control, nullptr, item.x, item.y,
                               item.width, item.height, LayoutFlags);
    }
    if (batch && EndDeferWindowPos(batch)) {
        return;
    }
    for (const auto& item : controls) {
        SetWindowPos(item.control, nullptr, item.x, item.y, item.width, item.height, LayoutFlags);
    }
}

struct BranchCache {
    std::vector<git::Branch> branches;
    bool localPending = false;
    bool remotePending = false;
};

int currentOption(HWND control) {
    return static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
}

void selectOption(HWND control, int index) {
    SendMessageW(control, CB_SETCURSEL, index, 0);
}

std::wstring textOf(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    const int copied = GetWindowTextW(control, text.data(), length + 1);
    text.resize(static_cast<std::size_t>(copied));
    return text;
}

std::wstring applicationTitle() {
    std::wstring title = L"Batch Cherry-Pick";
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) {
        return title;
    }
    path.resize(length);
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    if (!size) {
        return title;
    }
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
        return title;
    }
    struct Translation {
        WORD language;
        WORD codePage;
    };
    Translation* translations = nullptr;
    UINT translationBytes = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation",
                        reinterpret_cast<void**>(&translations), &translationBytes)) {
        return title;
    }
    for (UINT index = 0; index < translationBytes / sizeof(Translation); ++index) {
        wchar_t key[64]{};
        std::swprintf(key, std::size(key), L"\\StringFileInfo\\%04x%04x\\FileVersion",
                      static_cast<unsigned>(translations[index].language),
                      static_cast<unsigned>(translations[index].codePage));
        wchar_t* version = nullptr;
        UINT versionLength = 0;
        if (VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&version), &versionLength) &&
            version && versionLength > 1 && version[0]) {
            title += L"  v";
            title += version;
            break;
        }
    }
    return title;
}

std::wstring optionText(HWND combo, int index) {
    if (index < 0) {
        return {};
    }
    const LRESULT length = SendMessageW(combo, CB_GETLBTEXTLEN, index, 0);
    if (length == CB_ERR) {
        return {};
    }
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    SendMessageW(combo, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(text.data()));
    text.resize(static_cast<std::size_t>(length));
    return text;
}

std::wstring folded(std::wstring text) {
    if (!text.empty()) {
        CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    }
    return text;
}

std::int64_t authorTime(const std::wstring& value) {
    SYSTEMTIME time{};
    wchar_t sign = L'+';
    unsigned short hours = 0;
    unsigned short minutes = 0;
    if (std::swscanf(value.c_str(), L"%4hu-%2hu-%2huT%2hu:%2hu:%2hu%lc%2hu:%2hu",
                     &time.wYear, &time.wMonth, &time.wDay, &time.wHour, &time.wMinute,
                     &time.wSecond, &sign, &hours, &minutes) != 9) {
        return 0;
    }
    FILETIME ticks{};
    if (!SystemTimeToFileTime(&time, &ticks)) {
        return 0;
    }
    const ULARGE_INTEGER raw{{ticks.dwLowDateTime, ticks.dwHighDateTime}};
    const auto offset = static_cast<std::int64_t>(hours * 60 + minutes) * 60 * 10000000;
    return static_cast<std::int64_t>(raw.QuadPart) - (sign == L'-' ? -offset : offset);
}

std::wstring shortBranch(const std::wstring& ref) {
    for (const std::wstring_view prefix : {L"refs/heads/", L"refs/remotes/origin/"}) {
        if (ref.starts_with(prefix)) return ref.substr(prefix.size());
    }
    return ref;
}

workflow::FailureChoice chooseConflict(HWND owner, const workflow::Conflict& decision) {
    const auto details = L"目标分支：" + shortBranch(decision.target.branch) + L"\n仓库：" +
                         display::path(decision.target.path) + L"\n失败提交：" + decision.failedCommit +
                         L"\n该目标此前已拣选 " + std::to_wstring(decision.applied) + L" 条提交。\n\n" +
                         decision.detail;
    const TASKDIALOG_BUTTON buttons[] = {
        {501, L"保留已拣选的提交\n已成功的提交留在目标本地分支，供检查或后续处理。"},
        {502, L"撤回该目标本次拣选\n目标回到此次拣选前的位置。"}
    };
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_USE_COMMAND_LINKS | TDF_SIZE_TO_CONTENT;
    dialog.pszWindowTitle = L"选择冲突处理结果";
    dialog.pszMainInstruction = L"选择该目标的本地结果";
    dialog.pszContent = details.c_str();
    dialog.cButtons = static_cast<UINT>(std::size(buttons));
    dialog.pButtons = buttons;
    dialog.nDefaultButton = 501;
    int answer = 0;
    if (FAILED(TaskDialogIndirect(&dialog, &answer, nullptr, nullptr))) {
        const auto question = details + L"\n\n选择“是”保留，选择“否”撤回本次拣选。";
        answer = MessageBoxW(owner, question.c_str(), L"选择冲突处理结果",
                             MB_YESNO | MB_ICONWARNING) == IDNO ? 502 : 501;
    }
    return answer == 502 ? workflow::FailureChoice::UndoApplied : workflow::FailureChoice::KeepApplied;
}

workflow::AlreadyAppliedChoice chooseAlreadyApplied(HWND owner, const workflow::AlreadyApplied& item) {
    auto details = L"目标分支：" + shortBranch(item.target.branch) + L"\n仓库：" +
                   display::path(item.target.path) + L"\n提交：" + item.commit;
    if (item.applied != 0) {
        details += L"\n当前目标已成功拣选 " + std::to_wstring(item.applied) + L" 条提交。";
    }
    const TASKDIALOG_BUTTON buttons[] = {
        {511, L"跳过该提交\n继续处理后续提交。"},
        {512, L"中止整批\n停止剩余任务。当前目标不推送，已成功的拣选保留。"}
    };
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_USE_COMMAND_LINKS | TDF_SIZE_TO_CONTENT;
    dialog.pszWindowTitle = L"提交已处理";
    dialog.pszMainInstruction = item.inHistory ? L"目标分支历史中已有该提交" : L"该提交的改动已在目标分支生效";
    dialog.pszContent = details.c_str();
    dialog.cButtons = static_cast<UINT>(std::size(buttons));
    dialog.pButtons = buttons;
    dialog.nDefaultButton = 512;
    int answer = 0;
    if (FAILED(TaskDialogIndirect(&dialog, &answer, nullptr, nullptr))) {
        const auto question = details + L"\n\n选择「是」跳过这条提交，选择「否」中止整批。";
        answer = MessageBoxW(owner, question.c_str(), L"提交已处理",
                             MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES ? 511 : 512;
    }
    return answer == 511 ? workflow::AlreadyAppliedChoice::Skip : workflow::AlreadyAppliedChoice::AbortBatch;
}

void fill(HDC dc, const RECT& rect, COLORREF color) {
    const HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

void replaceCheckImages(HWND list, HIMAGELIST images) {
    const HIMAGELIST previous = ListView_SetImageList(list, images, LVSIL_STATE);
    if (previous && previous != images) {
        ImageList_Destroy(previous);
    }
}

bool workspaceClick(const MSG& message, HWND window) {
    if (message.hwnd != window && !IsChild(window, message.hwnd)) {
        return false;
    }
    const UINT id = message.message;
    const bool clientButton = (id >= WM_LBUTTONDOWN && id <= WM_MBUTTONDBLCLK) ||
                              (id >= WM_XBUTTONDOWN && id <= WM_XBUTTONDBLCLK);
    const bool childFrameButton = message.hwnd != window &&
        ((id >= WM_NCLBUTTONDOWN && id <= WM_NCMBUTTONDBLCLK) ||
         (id >= WM_NCXBUTTONDOWN && id <= WM_NCXBUTTONDBLCLK));
    return clientButton || childFrameButton || id == WM_CONTEXTMENU;
}

class PreviewWindow {
public:
    PreviewWindow(HINSTANCE instance, bool demo, std::wstring initialRepo)
        : instance_(instance), demo_(demo), initialRepo_(std::move(initialRepo)) {}
    int run(int showCommand);

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK listProcedure(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                          UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK panelProcedure(HWND panel, UINT message, WPARAM wParam, LPARAM lParam,
                                           UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK headerProcedure(HWND header, UINT message, WPARAM wParam, LPARAM lParam,
                                            UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK fieldProcedure(HWND field, UINT message, WPARAM wParam, LPARAM lParam,
                                           UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK pickerProcedure(HWND picker, UINT message, WPARAM wParam, LPARAM lParam,
                                            UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK buttonProcedure(HWND button, UINT message, WPARAM wParam, LPARAM lParam,
                                            UINT_PTR id, DWORD_PTR data);
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT notify(NMHDR& header);
    void command(int id, int notification, HWND sender);
    HWND control(const wchar_t* type, const wchar_t* text, DWORD style = 0, int id = 0,
                 DWORD exStyle = 0, HWND parent = nullptr);
    void fillCombo(HWND combo, const wchar_t* const* names, std::size_t count, int selected);
    int px(int units) const { return MulDiv(units, static_cast<int>(dpi_), 96); }
    void createControls();
    void setFonts();
    void layout();
    void layoutTargets(bool repaint = true);
    void scrollTargets(int request);
    void ensureTargetVisible(HWND child);
    void applyTheme(bool updatePalette = true);
    void updateControlTheme(HWND control) const;
    void paintBackground(HDC dc) const;
    ButtonSurface buttonSurface(HWND button) const;
    void paintButton(const DRAWITEMSTRUCT& item) const;
    void paintCombo(const DRAWITEMSTRUCT& item) const;
    void paintPicker(HWND picker, HDC dc) const;
    void paintTargets(HDC dc) const;
    void paintHeader(HWND header, HDC dc) const;
    void prepareCommitPaint();
    void paintCommit(const NMLVCUSTOMDRAW& draw);
    void paintEmptyCommitArea(HDC dc) const;
    void paintSearchHint(HDC dc) const;
    void selectGroup(bool loadSamples = true);
    void saveGroup();
    void addTarget(Destination destination, bool scrollToEnd, const settings::Target* preset = nullptr);
    void removeTarget(HWND sender);
    void loadSamples(bool initial = false);
    void applyFilter(bool resetPosition);
    void updateStatus();
    void updateTitle();
    void toggleCheck(int index);
    void showLog(bool expanded);
    RECT logSplitter() const;
    int clampLogHeight(int requested, int clientHeight) const;
    void dragLogTo(int pointerY);
    void finishLogDrag();
    void appendLog(std::wstring text);
    void beginPreview();
    void beginRealExecution();
    RECT executionArea() const;
    void showExecuting();
    void finishExecuting();
    void receiveExecution();
    void advancePreview();
    void initReal();
    void storePreferences();
    void restoreWindow();
    void saveWindow();
    void manageRepositories();
    void manageGroups();
    void fillRepositories(HWND picker, const std::wstring& selected) const;
    void fillSavedGroups(int selected = -1);
    std::wstring repositoryAt(HWND picker) const;
    const git::Branch* branchAt(HWND picker, const std::wstring& path) const;
    void requestBranches(const std::wstring& path);
    void populateBranchPicker(HWND picker, const std::wstring& path,
                              const std::wstring& preferred, bool defaultCurrent);
    void activateSource(std::wstring path, std::wstring wanted = {});
    void updateSourceBranches();
    void setSourceRevision(const git::Branch* branch);
    void requestCommits(bool firstPage, bool retainSelection = false);
    void receiveGit();
    void addCommit(std::wstring id, std::wstring subject, std::wstring author, std::wstring time);
    bool realConfigurationReady() const;
    std::vector<settings::Target> configuredTargets() const;
    void copyChecked() const;

    HINSTANCE instance_;
    bool demo_;
    std::wstring initialRepo_;
    HWND window_ = nullptr;
    HWND executionOverlay_ = nullptr;
    HWND focusBeforeExecution_ = nullptr;
    HWND groupLabel_ = nullptr, group_ = nullptr, saveGroup_ = nullptr, manageRepos_ = nullptr;
    HWND manageGroups_ = nullptr;
    HWND mode_ = nullptr, toggleTheme_ = nullptr, usage_ = nullptr;
    HWND sourceTitle_ = nullptr, repoLabel_ = nullptr, sourceRepo_ = nullptr;
    HWND branchLabel_ = nullptr, sourceBranch_ = nullptr, targetsTitle_ = nullptr, addTarget_ = nullptr;
    HWND targetsPanel_ = nullptr, noTargets_ = nullptr, execute_ = nullptr;
    HWND commitsTitle_ = nullptr, commitsCount_ = nullptr, search_ = nullptr;
    HWND clear_ = nullptr;
    HWND list_ = nullptr, empty_ = nullptr, selectedTitle_ = nullptr, status_ = nullptr;
    HWND copy_ = nullptr, more_ = nullptr, toggleLog_ = nullptr, log_ = nullptr, logSummary_ = nullptr;
    HWND refresh_ = nullptr, clearLog_ = nullptr;
    HFONT regular_ = nullptr, title_ = nullptr, bold_ = nullptr, small_ = nullptr;
    theme::Palette palette_{};
    HBRUSH canvasBrush_ = nullptr, paneBrush_ = nullptr, fieldBrush_ = nullptr;
    HBRUSH railBrush_ = nullptr, toolbarBrush_ = nullptr;
    RECT toolbarRect_{}, sidebarRect_{}, sourceRect_{}, searchRect_{}, footerRect_{};
    std::array<RECT, 4> commitColumns_{};
    RECT commitViewport_{};
    SIZE checkSize_{};
    HIMAGELIST checkImages_ = nullptr;
    SIZE layoutSize_{};
    UINT dpi_ = 96;
    UINT layoutDpi_ = 0;
    bool highContrast_ = false;
    bool dark_ = true;
    bool logOpen_ = false;
    bool layoutLogOpen_ = false;
    bool draggingLog_ = false;
    bool logHeightChanged_ = false;
    int logHeightDip_ = 0;
    int layoutLogHeight_ = 0;
    int logDragStartY_ = 0;
    int logDragStartHeight_ = 0;
    bool controlsReady_ = false;
    bool executing_ = false;
    bool applyingGroup_ = false;
    bool commitLoading_ = false;
    bool hasMoreCommits_ = false;
    bool retainSelection_ = false;
    bool settingsReady_ = false;
    int targetScroll_ = 0;
    int targetSerial_ = 0;
    int savedCount_ = 0;
    std::size_t loaded_ = 0;
    std::size_t previewStep_ = 0;
    std::vector<Group> groups_{
        {L"发布验证", 0, 0, {{1, 1}}},
        {L"双区发版", 0, 2, {{1, 1}, {2, 1}}}
    };
    std::vector<TargetRow> targets_;
    std::vector<CommitRow> commits_;
    std::vector<std::size_t> visible_;
    std::unordered_set<std::wstring> checked_;
    std::vector<std::wstring> selectionOrder_;
    settings::Data preferences_;
    reads::Queue gitReads_;
    execution::Worker gitExecution_;
    std::unordered_map<std::wstring, BranchCache> branches_;
    std::wstring sourcePath_;
    std::wstring wantedSourceRef_;
    std::wstring sourceRef_;
    std::wstring pageAnchor_;
    std::wstring sourceMessage_;
    std::size_t readGeneration_ = 0;
};

HWND PreviewWindow::control(const wchar_t* type, const wchar_t* text, DWORD style,
                            int id, DWORD exStyle, HWND parent) {
    HWND result = CreateWindowExW(exStyle, type, text, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style,
                                  0, 0, 0, 0, parent ? parent : window_,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    if (regular_) {
        SendMessageW(result, WM_SETFONT, reinterpret_cast<WPARAM>(regular_), TRUE);
    }
    if (lstrcmpiW(type, WC_COMBOBOXW) == 0) {
        SetWindowSubclass(result, pickerProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    } else if (lstrcmpiW(type, L"BUTTON") == 0 && (style & BS_TYPEMASK) == BS_OWNERDRAW) {
        SetWindowSubclass(result, buttonProcedure, 1, 0);
    }
    if (controlsReady_) {
        updateControlTheme(result);
    }
    return result;
}

void PreviewWindow::fillCombo(HWND combo, const wchar_t* const* names, std::size_t count, int selected) {
    for (std::size_t index = 0; index < count; ++index) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(names[index]));
    }
    selectOption(combo, selected);
}

void PreviewWindow::createControls() {
    constexpr DWORD combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS;
    constexpr DWORD button = WS_TABSTOP | BS_OWNERDRAW;
    constexpr DWORD text = SS_LEFT | SS_NOPREFIX;
    groupLabel_ = control(L"STATIC", L"组合", text | SS_CENTERIMAGE);
    group_ = control(WC_COMBOBOXW, L"", combo, GroupSelect);
    if (demo_) {
        for (const auto& item : groups_) {
            SendMessageW(group_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.name.c_str()));
        }
        selectOption(group_, 0);
    } else {
        manageGroups_ = control(L"BUTTON", L"管理组合", button, ManageGroups);
    }
    if (demo_) {
        mode_ = control(L"STATIC", L"演示模式", SS_CENTER | SS_CENTERIMAGE);
    }
    usage_ = control(L"BUTTON", L"使用说明", button, Usage);
    toggleTheme_ = control(L"BUTTON", L"浅色", button, ToggleTheme);
    manageRepos_ = control(L"BUTTON", L"管理仓库", button, ManageRepos);

    sourceTitle_ = control(L"STATIC", L"源仓库", text);
    repoLabel_ = control(L"STATIC", L"仓库", text);
    sourceRepo_ = control(WC_COMBOBOXW, L"", combo, SourceRepo);
    if (demo_) {
        fillCombo(sourceRepo_, demo::RepositoryNames, std::size(demo::RepositoryNames), 0);
    }
    branchLabel_ = control(L"STATIC", L"分支", text);
    sourceBranch_ = control(WC_COMBOBOXW, L"", combo, SourceBranch);
    branch_tooltip::install(sourceBranch_);
    if (demo_) {
        fillCombo(sourceBranch_, demo::BranchNames, std::size(demo::BranchNames), 0);
    }
    targetsTitle_ = control(L"STATIC", L"目标分支", text);
    addTarget_ = control(L"BUTTON", L"添加", button, AddTarget);
    targetsPanel_ = control(L"STATIC", L"", WS_CLIPCHILDREN | WS_VSCROLL, TargetPanel, WS_EX_CONTROLPARENT);
    SetWindowSubclass(targetsPanel_, panelProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    noTargets_ = control(L"STATIC", L"还没有目标，请添加一个。", text, 0, 0, targetsPanel_);
    status_ = control(L"STATIC", L"", SS_CENTER | SS_NOPREFIX, Status);
    execute_ = control(L"BUTTON", L"执行预览", button, Execute);
    saveGroup_ = control(L"BUTTON", L"保存当前配置为组合", button, SaveGroup);

    commitsTitle_ = control(L"STATIC", L"提交列表", text);
    commitsCount_ = control(L"STATIC", L"", SS_RIGHT | SS_NOPREFIX);
    search_ = control(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, Search);
    SetWindowSubclass(search_, fieldProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    clear_ = control(L"BUTTON", L"清空勾选", button, Clear);
    list_ = control(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS |
                                            LVS_SINGLESEL | LVS_NOSORTHEADER | LVS_SHAREIMAGELISTS,
                    CommitList);
    empty_ = control(L"STATIC", L"已加载的提交中没有匹配结果。", SS_CENTER | SS_NOPREFIX);
    selectedTitle_ = control(L"STATIC", L"", text | SS_ENDELLIPSIS);
    copy_ = control(L"BUTTON", L"复制哈希", button, Copy);
    more_ = control(L"BUTTON", L"加载更多", button, More);
    refresh_ = control(L"BUTTON", L"刷新", button, RefreshCommits);
    ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES);
    ListView_SetCallbackMask(list_, LVIS_STATEIMAGEMASK);
    SetWindowSubclass(list_, listProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    SetWindowSubclass(ListView_GetHeader(list_), headerProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    const wchar_t* headings[] = {L"哈希", L"提交标题", L"作者", L"时间"};
    for (int index = 0; index < 4; ++index) {
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.pszText = const_cast<wchar_t*>(headings[index]);
        column.cx = px(100);
        ListView_InsertColumn(list_, index, &column);
    }
    toggleLog_ = control(L"BUTTON", L"展开日志", button, ToggleLog);
    clearLog_ = control(L"BUTTON", L"清空日志", button, ClearLog);
    ShowWindow(clearLog_, SW_HIDE);
    logSummary_ = control(L"STATIC", L"", text | SS_ENDELLIPSIS);
    log_ = control(L"EDIT", L"", WS_VSCROLL | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
                   Log, WS_EX_CLIENTEDGE);
    SetWindowSubclass(log_, fieldProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    ShowWindow(log_, SW_HIDE);
    setFonts();
    if (demo_) {
        selectGroup(false);
        loadSamples(true);
    } else {
        applyFilter(true);
    }
}

void PreviewWindow::setFonts() {
    const auto font = [this](int size, int weight) {
        return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH, L"Segoe UI");
    };
    const HFONT oldRegular = std::exchange(regular_, font(13, FW_NORMAL));
    const HFONT oldTitle = std::exchange(title_, font(18, FW_SEMIBOLD));
    const HFONT oldBold = std::exchange(bold_, font(13, FW_SEMIBOLD));
    const HFONT oldSmall = std::exchange(small_, font(12, FW_NORMAL));
    for (HWND child = GetWindow(window_, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        HFONT value = regular_;
        if (child == commitsTitle_) {
            value = title_;
        } else if (child == sourceTitle_ || child == targetsTitle_ || child == execute_) {
            value = bold_;
        } else if (child == mode_ || child == repoLabel_ || child == branchLabel_ ||
                   child == commitsCount_ || child == status_ || child == selectedTitle_ ||
                   child == logSummary_) {
            value = small_;
        }
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(value), TRUE);
    }
    for (HWND child = GetWindow(targetsPanel_, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(regular_), TRUE);
    }
    for (HFONT previous : {oldRegular, oldTitle, oldBold, oldSmall}) {
        if (previous) {
            DeleteObject(previous);
        }
    }
}

void PreviewWindow::layout() {
    if (!log_) {
        return;
    }
    RECT bounds{};
    GetClientRect(window_, &bounds);
    const int width = bounds.right;
    const int height = bounds.bottom;
    const int requestedLogHeight = logHeightDip_ > 0 ? px(logHeightDip_) : (std::min)(height / 5, px(124));
    const int logHeight = logOpen_ ? clampLogHeight(requestedLogHeight, height) : 0;
    if (layoutSize_.cx == width && layoutSize_.cy == height && layoutDpi_ == dpi_ &&
        layoutLogOpen_ == logOpen_ && layoutLogHeight_ == logHeight) {
        return;
    }
    layoutSize_ = {width, height};
    layoutDpi_ = dpi_;
    layoutLogOpen_ = logOpen_;
    layoutLogHeight_ = logHeight;
    const int inset = px(12);
    const int sidebarWidth = px(232);
    const int controlHeight = px(27);
    const int paneTop = px(43);
    const int footerY = height - px(43) - logHeight;
    const int sx = inset;
    const int sw = sidebarWidth - inset * 2;
    const int cx = sidebarWidth + px(15);
    const int right = width - px(15);
    const int cw = right - cx;
    const int controlsY = paneTop + px(37);
    const int tableTop = paneTop + px(69);
    const int descriptionY = footerY - px(20);
    const int targetTop = paneTop + px(140);
    const int actionsTop = footerY - px(99);
    toolbarRect_ = {0, 0, width, paneTop};
    sidebarRect_ = {0, paneTop, sidebarWidth, footerY};
    footerRect_ = {0, footerY, width, height};
    sourceRect_ = {sx, paneTop + px(36), sx + sw, paneTop + px(101)};
    searchRect_ = {cx, controlsY, right - px(321), controlsY + controlHeight};
    std::vector<Placement> positions;
    positions.reserve(34);
    const auto move = [&positions](HWND child, int x, int y, int w, int h) {
        positions.push_back({child, x, y, (std::max)(0, w), (std::max)(0, h)});
    };

    move(groupLabel_, px(49), px(8), px(33), controlHeight);
    move(group_, px(86), px(8), px(136), px(230));
    if (manageGroups_) {
        move(manageGroups_, px(229), px(8), px(95), controlHeight);
    }
    if (mode_) {
        move(mode_, width - inset - px(351), px(8), px(76), controlHeight);
    }
    move(usage_, width - inset - px(265), px(8), px(89), controlHeight);
    move(toggleTheme_, width - inset - px(166), px(8), px(63), controlHeight);
    move(manageRepos_, width - inset - px(96), px(8), px(96), controlHeight);

    move(sourceTitle_, sx + px(23), paneTop + px(13), sw - px(23), px(20));
    move(repoLabel_, sx + px(10), paneTop + px(44), px(34), px(18));
    move(sourceRepo_, sx + px(43), paneTop + px(39), sw - px(50), px(SourcePickerHeight));
    move(branchLabel_, sx + px(10), paneTop + px(76), px(34), px(18));
    move(sourceBranch_, sx + px(43), paneTop + px(71), sw - px(50), px(SourcePickerHeight));
    move(targetsTitle_, sx + px(23), paneTop + px(112), px(108), px(21));
    move(addTarget_, sx + sw - px(76), paneTop + px(106), px(76), controlHeight);
    move(targetsPanel_, sx, targetTop, sw, actionsTop - targetTop - px(8));
    move(status_, sx, actionsTop + px(8), sw, px(18));
    move(execute_, sx, actionsTop + px(28), sw, px(33));
    move(saveGroup_, sx, actionsTop + px(66), sw, px(25));

    move(commitsTitle_, cx, paneTop + px(9), cw - px(186), px(26));
    move(commitsCount_, right - px(174), paneTop + px(14), px(174), px(18));
    move(search_, cx + px(28), controlsY + px(4), searchRect_.right - cx - px(87), px(19));
    move(refresh_, right - px(313), controlsY, px(64), controlHeight);
    move(clear_, right - px(244), controlsY, px(78), controlHeight);
    move(copy_, right - px(161), controlsY, px(78), controlHeight);
    move(more_, right - px(78), controlsY, px(78), controlHeight);
    move(list_, cx, tableTop, cw, descriptionY - tableTop);
    move(empty_, cx + px(12), tableTop + px(38), cw - px(24), px(25));
    move(selectedTitle_, cx + px(3), descriptionY, cw - px(6), px(18));
    move(toggleLog_, inset, footerY + px(8), px(95), controlHeight);
    const int logActions = px(logOpen_ ? 189 : 104);
    move(clearLog_, inset + px(101), footerY + px(8), px(81), controlHeight);
    move(logSummary_, inset + logActions, footerY + px(13), width - 2 * inset - logActions, px(20));
    move(log_, inset, footerY + px(39), width - inset * 2, logHeight - px(2));
    placeControls(positions);
    RECT groupBounds{};
    if (GetWindowRect(group_, &groupBounds)) {
        const int groupHeight = groupBounds.bottom - groupBounds.top;
        const int groupTop = px(8) + (controlHeight - groupHeight) / 2;
        SetWindowPos(group_, nullptr, px(86), groupTop, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
    }
    layoutTargets(false);
    const int hashWidth = px(98);
    const int authorWidth = px(96);
    const int timeWidth = px(119);
    const int scrollbarWidth = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi_);
    const int titleWidth = cw - scrollbarWidth - hashWidth - authorWidth - timeWidth - px(2);
    ListView_SetColumnWidth(list_, 0, hashWidth);
    ListView_SetColumnWidth(list_, 2, authorWidth);
    ListView_SetColumnWidth(list_, 3, timeWidth);
    ListView_SetColumnWidth(list_, 1, (std::max)(px(110), titleWidth));
    if (executing_ && executionOverlay_) {
        execution_overlay::layout(executionOverlay_, executionArea(), palette_, dpi_);
    }
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

void PreviewWindow::layoutTargets(bool repaint) {
    if (!targetsPanel_) {
        return;
    }
    RECT area{};
    GetClientRect(targetsPanel_, &area);
    const int rowHeight = px(TargetRowHeight);
    const int totalHeight = rowHeight * static_cast<int>(targets_.size());
    const int maximum = (std::max)(0, totalHeight - static_cast<int>(area.bottom));
    targetScroll_ = std::clamp(targetScroll_, 0, maximum);
    SCROLLINFO scroll{};
    scroll.cbSize = sizeof(scroll);
    scroll.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    scroll.nMax = (std::max)(0, totalHeight - 1);
    scroll.nPage = static_cast<UINT>((std::max)(0L, area.bottom));
    scroll.nPos = targetScroll_;
    SetScrollInfo(targetsPanel_, SB_VERT, &scroll, FALSE);
    GetClientRect(targetsPanel_, &area);
    const int width = area.right;
    const auto move = [](HWND child, int x, int y, int w, int h) {
        SetWindowPos(child, nullptr, x, y, w, h, LayoutFlags);
    };
    for (std::size_t index = 0; index < targets_.size(); ++index) {
        const int y = static_cast<int>(index) * rowHeight - targetScroll_;
        const auto& target = targets_[index];
        const int comboWidth = (std::max)(0, width - px(40));
        move(target.repo, px(5), y + px(3), comboWidth, px(220));
        move(target.branch, px(5), y + px(30), comboWidth, px(220));
        move(target.remove, width - px(29), y + px(5), px(24), px(23));
    }
    move(noTargets_, 0, 0, width, px(28));
    ShowWindow(noTargets_, targets_.empty() ? SW_SHOW : SW_HIDE);
    if (repaint) {
        RedrawWindow(targetsPanel_, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN | RDW_FRAME);
    }
}

void PreviewWindow::scrollTargets(int request) {
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_PAGE | SIF_TRACKPOS;
    GetScrollInfo(targetsPanel_, SB_VERT, &info);
    switch (request) {
    case SB_LINEUP: targetScroll_ -= px(30); break;
    case SB_LINEDOWN: targetScroll_ += px(30); break;
    case SB_PAGEUP: targetScroll_ -= static_cast<int>(info.nPage); break;
    case SB_PAGEDOWN: targetScroll_ += static_cast<int>(info.nPage); break;
    case SB_THUMBPOSITION:
    case SB_THUMBTRACK: targetScroll_ = info.nTrackPos; break;
    case SB_TOP: targetScroll_ = 0; break;
    case SB_BOTTOM: targetScroll_ = static_cast<int>(targets_.size()) * px(TargetRowHeight); break;
    default: return;
    }
    layoutTargets();
}

void PreviewWindow::ensureTargetVisible(HWND child) {
    if (!child || GetParent(child) != targetsPanel_) {
        return;
    }
    RECT viewport{};
    RECT item{};
    GetClientRect(targetsPanel_, &viewport);
    GetWindowRect(child, &item);
    MapWindowPoints(nullptr, targetsPanel_, reinterpret_cast<POINT*>(&item), 2);
    if (item.top < 0) {
        targetScroll_ += item.top - px(3);
    } else if (item.bottom > viewport.bottom) {
        targetScroll_ += item.bottom - viewport.bottom + px(6);
    } else {
        return;
    }
    layoutTargets();
}

void PreviewWindow::updateControlTheme(HWND child) const {
    wchar_t name[64]{};
    GetClassNameW(child, name, 64);
    const wchar_t* style = dark_ && !highContrast_ ? L"DarkMode_Explorer" : nullptr;
    if (lstrcmpiW(name, WC_COMBOBOXW) == 0) {
        SetWindowTheme(child, dark_ && !highContrast_ ? L"DarkMode_CFD" : nullptr, nullptr);
        SendMessageW(child, CB_SETITEMHEIGHT, 0, px(21));
        SendMessageW(child, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), px(20));
        if (child == sourceRepo_ || child == sourceBranch_) {
            SendMessageW(child, CB_SETMINVISIBLE, 7, 0);
        }
        COMBOBOXINFO combo{};
        combo.cbSize = sizeof(combo);
        if (GetComboBoxInfo(child, &combo) && combo.hwndList) {
            SetWindowTheme(combo.hwndList, style, nullptr);
        }
    } else if (lstrcmpiW(name, L"Edit") == 0 || lstrcmpiW(name, WC_LISTVIEWW) == 0 ||
               child == targetsPanel_) {
        SetWindowTheme(child, style, nullptr);
    }
}

void PreviewWindow::applyTheme(bool updatePalette) {
    if (updatePalette) {
        palette_ = theme::colors(dark_, highContrast_);
        for (HBRUSH brush : {canvasBrush_, paneBrush_, fieldBrush_, railBrush_, toolbarBrush_}) {
            if (brush) {
                DeleteObject(brush);
            }
        }
        canvasBrush_ = CreateSolidBrush(palette_.canvas);
        paneBrush_ = CreateSolidBrush(palette_.pane);
        fieldBrush_ = CreateSolidBrush(palette_.field);
        railBrush_ = CreateSolidBrush(palette_.rail);
        toolbarBrush_ = CreateSolidBrush(palette_.toolbar);
    }
    if (!list_) {
        return;
    }

    theme::applyCaption(window_, palette_, dark_, highContrast_);
    SetWindowTextW(toggleTheme_, dark_ ? L"浅色" : L"深色");
    SendMessageW(search_, EM_SETCUEBANNER, FALSE,
                 reinterpret_cast<LPARAM>(dark_ && !highContrast_ ? L"" : SearchHint));
    // Common Controls can refresh its own images when the theme changes.
    replaceCheckImages(list_, nullptr);
    for (HWND child : {group_, sourceRepo_, sourceBranch_, targetsPanel_, search_, list_, log_}) {
        updateControlTheme(child);
    }
    for (const auto& target : targets_) {
        updateControlTheme(target.repo);
        updateControlTheme(target.branch);
    }
    ListView_SetBkColor(list_, palette_.pane);
    ListView_SetTextBkColor(list_, palette_.pane);
    ListView_SetTextColor(list_, palette_.ink);
    if (const HIMAGELIST images = theme::makeCheckboxImages(list_, px(14), palette_)) {
        replaceCheckImages(list_, images);
    } else {
        ListView_SetExtendedListViewStyleEx(list_, LVS_EX_CHECKBOXES, 0);
        ListView_SetExtendedListViewStyleEx(list_, LVS_EX_CHECKBOXES, LVS_EX_CHECKBOXES);
    }
    ListView_SetCallbackMask(list_, LVIS_STATEIMAGEMASK);
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

void PreviewWindow::paintBackground(HDC dc) const {
    RECT area{};
    GetClientRect(window_, &area);
    FillRect(dc, &area, paneBrush_);
    FillRect(dc, &toolbarRect_, toolbarBrush_);
    FillRect(dc, &sidebarRect_, railBrush_);
    FillRect(dc, &footerRect_, canvasBrush_);
    fill(dc, {0, toolbarRect_.bottom - 1, toolbarRect_.right, toolbarRect_.bottom}, palette_.line);
    fill(dc, {sidebarRect_.right - 1, sidebarRect_.top, sidebarRect_.right, sidebarRect_.bottom},
         palette_.line);
    const LONG actionsTop = sidebarRect_.bottom - px(99);
    fill(dc, {px(12), actionsTop, sidebarRect_.right - px(12), actionsTop + 1}, palette_.line);
    fill(dc, {0, footerRect_.top, footerRect_.right, footerRect_.top + 1}, palette_.line);
    if (logOpen_) {
        const LONG center = footerRect_.right / 2;
        const LONG top = footerRect_.top + px(1);
        chrome::drawSurface(dc, {center - px(15), top, center + px(15), top + px(4)}, px(2),
                            draggingLog_ ? palette_.accent : palette_.muted);
    }
    const RECT brand{px(12), px(8), px(39), px(35)};
    chrome::drawSurface(dc, brand, px(7), palette_.selected);
    chrome::drawIcon(dc, {px(17), px(13), px(34), px(30)}, chrome::Icon::Fork, palette_.accent);
    const LONG railTop = sidebarRect_.top;
    chrome::drawIcon(dc, {px(12), railTop + px(13), px(29), railTop + px(30)}, chrome::Icon::Folder, palette_.muted);
    chrome::drawIcon(dc, {px(12), railTop + px(111), px(29), railTop + px(128)}, chrome::Icon::Layers, palette_.muted);
    chrome::drawSurface(dc, sourceRect_, px(8), palette_.field, palette_.line);
    fill(dc, {sourceRect_.left + px(8), sourceRect_.top + px(32),
              sourceRect_.right - px(8), sourceRect_.top + px(32) + 1}, palette_.line);

    chrome::drawSurface(dc, searchRect_, px(7), palette_.field,
                        GetFocus() == search_ ? palette_.accent : palette_.line);
    const RECT lens{searchRect_.left + px(8), searchRect_.top + px(6),
                    searchRect_.left + px(23), searchRect_.bottom - px(6)};
    chrome::drawIcon(dc, lens, chrome::Icon::Search, palette_.muted);
    RECT shortcut{searchRect_.right - px(51), searchRect_.top + px(5), searchRect_.right - px(6),
                  searchRect_.bottom - px(5)};
    chrome::drawSurface(dc, shortcut, px(4), palette_.raised);
    const auto previous = SelectObject(dc, small_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, palette_.muted);
    DrawTextW(dc, L"Ctrl + F", -1, &shortcut, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, previous);
}

ButtonSurface PreviewWindow::buttonSurface(HWND button) const {
    if (GetParent(button) == targetsPanel_) {
        return {palette_.field, fieldBrush_};
    }
    switch (GetDlgCtrlID(button)) {
    case ManageRepos:
    case ManageGroups:
    case ToggleTheme:
    case Usage:
        return {palette_.toolbar, toolbarBrush_};
    case AddTarget:
    case Execute:
    case SaveGroup:
        return {palette_.rail, railBrush_};
    case ToggleLog:
    case ClearLog:
        return {palette_.canvas, canvasBrush_};
    default:
        return {palette_.pane, paneBrush_};
    }
}

void PreviewWindow::paintButton(const DRAWITEMSTRUCT& item) const {
    const bool primary = item.CtlID == Execute;
    const bool disabled = item.itemState & ODS_DISABLED;
    const bool selected = item.itemState & (ODS_SELECTED | ODS_HOTLIGHT);
    const bool inTarget = item.CtlID >= 1100 && GetParent(item.hwndItem) == targetsPanel_;
    const bool inToolbar = item.CtlID == ManageRepos || item.CtlID == ManageGroups ||
                           item.CtlID == ToggleTheme || item.CtlID == Usage;
    const bool ghost = inTarget || item.CtlID == AddTarget || item.CtlID == ClearLog || inToolbar;
    const auto parent = buttonSurface(item.hwndItem);
    FillRect(item.hDC, &item.rcItem, parent.brush);
    const COLORREF background = disabled ? palette_.disabled
                              : primary ? (selected ? palette_.pressed : palette_.action)
                              : selected ? palette_.selected : ghost ? parent.color : palette_.raised;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    if (!ghost || selected || focused) {
        chrome::drawSurface(item.hDC, item.rcItem, px(7), background,
                            focused ? palette_.accent : primary ? CLR_INVALID : palette_.line);
    }
    SetBkMode(item.hDC, TRANSPARENT);
    const COLORREF ink = disabled ? palette_.muted : primary ? palette_.actionText
                         : item.CtlID == AddTarget ? palette_.accent
                          : inTarget ? palette_.muted : palette_.ink;
    SetTextColor(item.hDC, ink);
    auto previous = SelectObject(item.hDC, primary ? bold_ : regular_);
    RECT label = item.rcItem;
    auto text = textOf(item.hwndItem);
    auto icon = chrome::Icon::ArrowRight;
    bool hasIcon = true;
    switch (item.CtlID) {
    case Execute: break;
    case SaveGroup: icon = chrome::Icon::Bookmark; break;
    case ManageRepos: icon = chrome::Icon::Settings; break;
    case ManageGroups: icon = chrome::Icon::Layers; break;
    case ToggleTheme: icon = dark_ ? chrome::Icon::Sun : chrome::Icon::Moon; break;
    case AddTarget: icon = chrome::Icon::Plus; break;
    case Clear: icon = chrome::Icon::Clear; break;
    case Copy: icon = chrome::Icon::Copy; break;
    case ToggleLog: icon = logOpen_ ? chrome::Icon::ChevronUp : chrome::Icon::Chevron; break;
    case ClearLog: icon = chrome::Icon::Clear; break;
    default: hasIcon = inTarget; icon = chrome::Icon::Close; break;
    }
    if (inTarget) {
        text.clear();
    }
    if (hasIcon) {
        SIZE extent{};
        GetTextExtentPoint32W(item.hDC, text.c_str(), static_cast<int>(text.size()), &extent);
        const int size = px(14);
        const int gap = text.empty() ? 0 : px(5);
        const LONG left = label.left + (label.right - label.left - extent.cx - size - gap) / 2;
        const LONG top = label.top + (label.bottom - label.top - size) / 2;
        const bool trailingIcon = primary || item.CtlID == ToggleLog;
        const LONG iconX = trailingIcon ? left + extent.cx + gap : left;
        chrome::drawIcon(item.hDC, {iconX, top, iconX + size, top + size}, icon, ink);
        label.left = trailingIcon ? left : left + size + gap;
        label.right = label.left + extent.cx + 1;
    }
    DrawTextW(item.hDC, text.c_str(), -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(item.hDC, previous);
}

void PreviewWindow::paintCombo(const DRAWITEMSTRUCT& item) const {
    const bool expandedItem = !(item.itemState & ODS_COMBOBOXEDIT);
    const bool selected = expandedItem && (item.itemState & ODS_SELECTED);
    const bool disabled = item.itemState & ODS_DISABLED;
    fill(item.hDC, item.rcItem, disabled ? palette_.disabled : selected ? palette_.selected : palette_.field);
    if (item.itemID == static_cast<UINT>(-1)) {
        return;
    }
    const std::wstring text = optionText(item.hwndItem, static_cast<int>(item.itemID));
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, disabled ? palette_.muted
                         : selected && highContrast_ ? palette_.actionText : palette_.ink);
    const auto previous = SelectObject(item.hDC, regular_);
    RECT label = item.rcItem;
    label.left += px(5);
    label.right -= px(4);
    DrawTextW(item.hDC, text.c_str(), -1, &label,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(item.hDC, previous);
    if ((item.itemState & ODS_FOCUS) && GetFocus() == item.hwndItem) {
        DrawFocusRect(item.hDC, &item.rcItem);
    }
}

void PreviewWindow::paintPicker(HWND picker, HDC dc) const {
    RECT area{};
    GetClientRect(picker, &area);
    if (picker == sourceRepo_ || picker == sourceBranch_) {
        area.bottom = (std::min)(area.bottom, static_cast<LONG>(px(SourcePickerHeight)));
    }
    const int id = GetDlgCtrlID(picker);
    const bool group = id == GroupSelect;
    const bool target = GetParent(picker) == targetsPanel_;
    const bool targetBranch = target && id >= 3100;
    const bool focused = GetFocus() == picker && !(SendMessageW(picker, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const bool disabled = !IsWindowEnabled(picker);
    const bool open = SendMessageW(picker, CB_GETDROPPEDSTATE, 0, 0) != 0;
    fill(dc, area, group ? palette_.toolbar : palette_.field);
    if (group || focused || open) {
        chrome::drawSurface(dc, area, px(6), disabled ? palette_.disabled : palette_.field,
                            focused || open ? palette_.accent : palette_.line);
    }
    const int size = px(13);
    const LONG top = area.top + (area.bottom - area.top - size) / 2;
    const LONG arrow = area.right - px(19);
    chrome::drawIcon(dc, {arrow, top, arrow + size, top + size}, chrome::Icon::Chevron, palette_.muted);
    RECT label = area;
    label.left = px(7);
    label.right = arrow - px(3);
    if (target) {
        chrome::drawIcon(dc, {label.left, top, label.left + size, top + size},
                         targetBranch ? chrome::Icon::Branch : chrome::Icon::Folder, palette_.muted);
        label.left += size + px(6);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, disabled || targetBranch ? palette_.muted : palette_.ink);
    const auto previous = SelectObject(dc, targetBranch ? small_ : regular_);
    auto text = optionText(picker, currentOption(picker));
    if (text.empty() && !demo_) {
        text = group ? L"选择已保存的组合"
             : picker == sourceRepo_ || (target && !targetBranch) ? L"选择仓库"
                                                                  : L"选择分支";
        SetTextColor(dc, palette_.muted);
    }
    DrawTextW(dc, text.c_str(), -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, previous);
}

void PreviewWindow::paintTargets(HDC dc) const {
    RECT area{};
    GetClientRect(targetsPanel_, &area);
    FillRect(dc, &area, railBrush_);
    const int rowHeight = px(TargetRowHeight);
    for (int index = targetScroll_ / rowHeight; static_cast<std::size_t>(index) < targets_.size(); ++index) {
        const int y = index * rowHeight - targetScroll_;
        if (y >= area.bottom) {
            break;
        }
        const RECT card{0, y, area.right, y + rowHeight - px(7)};
        chrome::drawSurface(dc, card, px(8), palette_.field, palette_.line);
        fill(dc, {px(8), y + px(29), area.right - px(9), y + px(29) + 1}, palette_.line);
    }
}

void PreviewWindow::paintHeader(HWND header, HDC dc) const {
    RECT bounds{};
    GetClientRect(header, &bounds);
    FillRect(dc, &bounds, paneBrush_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, palette_.muted);
    const auto previous = SelectObject(dc, small_);
    for (int index = 0; index < Header_GetItemCount(header); ++index) {
        RECT cell{};
        wchar_t text[48]{};
        HDITEMW item{};
        item.mask = HDI_TEXT;
        item.pszText = text;
        item.cchTextMax = 48;
        if (!Header_GetItemRect(header, index, &cell) || !Header_GetItem(header, index, &item)) {
            continue;
        }
        cell.left += px(7);
        cell.right -= px(3);
        DrawTextW(dc, text, -1, &cell, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    SelectObject(dc, previous);
    bounds.top = bounds.bottom - 1;
    fill(dc, bounds, palette_.line);
}

void PreviewWindow::prepareCommitPaint() {
    GetClientRect(list_, &commitViewport_);
    const HWND header = ListView_GetHeader(list_);
    RECT headerRect{};
    if (GetWindowRect(header, &headerRect)) {
        MapWindowPoints(nullptr, list_, reinterpret_cast<POINT*>(&headerRect), 2);
        commitViewport_.top = (std::max)(commitViewport_.top, headerRect.bottom);
    }
    for (int index = 0; index < static_cast<int>(commitColumns_.size()); ++index) {
        auto& column = commitColumns_[static_cast<std::size_t>(index)];
        column = {};
        if (Header_GetItemRect(header, index, &column)) {
            MapWindowPoints(header, list_, reinterpret_cast<POINT*>(&column), 2);
        }
    }
    checkImages_ = ListView_GetImageList(list_, LVSIL_STATE);
    checkSize_ = {};
    if (checkImages_) {
        int width = 0;
        int height = 0;
        if (ImageList_GetIconSize(checkImages_, &width, &height)) {
            checkSize_ = {width, height};
        }
    }
}

void PreviewWindow::paintCommit(const NMLVCUSTOMDRAW& draw) {
    const int index = static_cast<int>(draw.nmcd.dwItemSpec);
    if (index < 0 || static_cast<std::size_t>(index) >= visible_.size()) {
        return;
    }
    const auto& row = commits_[visible_[static_cast<std::size_t>(index)]];
    const bool checked = checked_.contains(row.id);
    const bool selected = ListView_GetItemState(list_, index, LVIS_SELECTED) != 0;
    const HDC dc = draw.nmcd.hdc;
    RECT bounds = draw.nmcd.rc;
    bounds.left = commitViewport_.left;
    bounds.right = commitViewport_.right;
    RECT painted{};
    if (!IntersectRect(&painted, &bounds, &commitViewport_)) {
        return;
    }
    const int saved = SaveDC(dc);
    if (!saved) {
        return;
    }
    IntersectClipRect(dc, painted.left, painted.top, painted.right, painted.bottom);
    FillRect(dc, &bounds, paneBrush_);
    if (checked || selected) {
        RECT band = bounds;
        InflateRect(&band, -px(1), -px(1));
        chrome::drawSurface(dc, band, px(6), palette_.selected,
                            selected && GetFocus() == list_ ? palette_.accent : CLR_INVALID);
    }
    if (checkImages_ && checkSize_.cx > 0) {
        const auto left = commitColumns_.front().left + px(2);
        const auto top = bounds.top + (bounds.bottom - bounds.top - checkSize_.cy) / 2;
        ImageList_Draw(checkImages_, checked ? 1 : 0, dc, left, top, ILD_TRANSPARENT);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, palette_.ink);
    SelectObject(dc, regular_);
    const std::array<const std::wstring*, 4> fields{&row.shortId, &row.subject, &row.author, &row.time};
    for (std::size_t column = 0; column < fields.size(); ++column) {
        RECT cell{commitColumns_[column].left + px(5), bounds.top,
                  commitColumns_[column].right - px(4), bounds.bottom};
        if (column == 0) {
            cell.left += checkSize_.cx;
        }
        DrawTextW(dc, fields[column]->c_str(), -1, &cell,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    RestoreDC(dc, saved);
}

void PreviewWindow::paintEmptyCommitArea(HDC dc) const {
    RECT blank = commitViewport_;
    const int count = ListView_GetItemCount(list_);
    if (count > 0) {
        RECT last{};
        if (!ListView_GetItemRect(list_, count - 1, &last, LVIR_BOUNDS)) {
            return;
        }
        blank.top = (std::max)(blank.top, last.bottom);
    }
    if (!IsRectEmpty(&blank)) {
        FillRect(dc, &blank, paneBrush_);
    }
}

void PreviewWindow::paintSearchHint(HDC dc) const {
    if (GetFocus() == search_ || GetWindowTextLengthW(search_) != 0) {
        return;
    }
    RECT area{};
    GetClientRect(search_, &area);
    area.left += px(4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, palette_.muted);
    const auto previous = SelectObject(dc, regular_);
    DrawTextW(dc, SearchHint, -1, &area,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, previous);
}

void PreviewWindow::initReal() {
    gitReads_.open(window_);
    auto loaded = settings::load();
    preferences_ = std::move(loaded.data);
    settingsReady_ = loaded.error.empty();
    dark_ = preferences_.dark;
    applyTheme();
    restoreWindow();
    showLog(preferences_.logOpen);
    if (!loaded.error.empty()) {
        appendLog(loaded.error);
    }
    fillSavedGroups();
    activateSource({});
    if (!initialRepo_.empty()) {
        gitReads_.submit({reads::Kind::Repository, std::move(initialRepo_), {}});
    }
}

void PreviewWindow::storePreferences() {
    if (!demo_) {
        const auto error = settings::save(preferences_);
        if (!error.empty()) {
            appendLog(error);
        } else {
            settingsReady_ = true;
        }
    }
}

void PreviewWindow::restoreWindow() {
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    RECT& rect = placement.rcNormalPosition;
    unsigned preferredHeight = 0;
    const int fields = std::swscanf(preferences_.windowPlacement.c_str(), L"%ld,%ld,%ld,%ld,%u,%u",
                                    &rect.left, &rect.top, &rect.right, &rect.bottom,
                                    &placement.showCmd, &preferredHeight);
    if (fields == 6 && preferredHeight <= 10000) {
        logHeightDip_ = static_cast<int>(preferredHeight);
    }
    if (fields >= 5 && rect.right > rect.left && rect.bottom > rect.top &&
        MonitorFromRect(&rect, MONITOR_DEFAULTTONULL)) {
        placement.showCmd = placement.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        SetWindowPlacement(window_, &placement);
    }
}

void PreviewWindow::saveWindow() {
    if (demo_ || !settingsReady_) {
        return;
    }
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (GetWindowPlacement(window_, &placement)) {
        const RECT& rect = placement.rcNormalPosition;
        preferences_.windowPlacement = std::to_wstring(rect.left) + L"," + std::to_wstring(rect.top) +
            L"," + std::to_wstring(rect.right) + L"," + std::to_wstring(rect.bottom) +
            L"," + std::to_wstring(placement.showCmd) + L"," + std::to_wstring(logHeightDip_);
        storePreferences();
    }
}

void PreviewWindow::manageRepositories() {
    auto repos = preferences_.repos;
    if (!repo_dialog::manage(window_, palette_, dpi_, repos)) {
        return;
    }
    preferences_.repos = std::move(repos);
    const auto registered = [this](const std::wstring& path) {
        return std::any_of(preferences_.repos.begin(), preferences_.repos.end(),
                           [&path](const settings::Repo& repo) { return repo.path == path; });
    };
    std::erase_if(branches_, [&registered](const auto& entry) { return !registered(entry.first); });
    for (auto& target : targets_) {
        if (!target.path.empty() && !registered(target.path)) {
            target.path.clear();
            target.ref.clear();
            populateBranchPicker(target.branch, {}, {}, false);
        }
        fillRepositories(target.repo, target.path);
    }
    if (!sourcePath_.empty() && !registered(sourcePath_)) {
        activateSource({});
    } else {
        fillRepositories(sourceRepo_, sourcePath_);
    }
    storePreferences();
    updateStatus();
    appendLog(L"仓库登记已更新，共 " + std::to_wstring(preferences_.repos.size()) + L" 个。");
}

void PreviewWindow::manageGroups() {
    std::vector<std::wstring> labels;
    for (const auto& group : preferences_.groups) {
        labels.push_back(group.name);
    }
    const int selected = config_dialog::chooseGroupToRemove(window_, palette_, dpi_, labels);
    if (selected >= 0 && static_cast<std::size_t>(selected) < preferences_.groups.size() &&
        MessageBoxW(window_, L"确定删除选中的组合？", L"删除组合",
                    MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) == IDOK) {
        preferences_.groups.erase(preferences_.groups.begin() + selected);
        fillSavedGroups();
        storePreferences();
    }
}

void PreviewWindow::fillRepositories(HWND picker, const std::wstring& selected) const {
    SendMessageW(picker, CB_RESETCONTENT, 0, 0);
    int active = -1;
    for (std::size_t index = 0; index < preferences_.repos.size(); ++index) {
        const auto& repo = preferences_.repos[index];
        SendMessageW(picker, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(repo.name.c_str()));
        if (repo.path == selected) {
            active = static_cast<int>(index);
        }
    }
    selectOption(picker, active);
}

void PreviewWindow::fillSavedGroups(int selected) {
    SendMessageW(group_, CB_RESETCONTENT, 0, 0);
    for (const auto& group : preferences_.groups) {
        SendMessageW(group_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(group.name.c_str()));
    }
    selectOption(group_, selected);
}

std::wstring PreviewWindow::repositoryAt(HWND picker) const {
    const int index = currentOption(picker);
    if (index < 0 || static_cast<std::size_t>(index) >= preferences_.repos.size()) {
        return {};
    }
    return preferences_.repos[static_cast<std::size_t>(index)].path;
}

const git::Branch* PreviewWindow::branchAt(HWND picker, const std::wstring& path) const {
    const auto found = branches_.find(path);
    const int index = currentOption(picker);
    if (found == branches_.end() || index < 0 ||
        static_cast<std::size_t>(index) >= found->second.branches.size()) {
        return nullptr;
    }
    return &found->second.branches[static_cast<std::size_t>(index)];
}

void PreviewWindow::requestBranches(const std::wstring& path) {
    if (path.empty()) {
        return;
    }
    auto& cache = branches_[path];
    if (!cache.localPending && !cache.remotePending) {
        cache.localPending = gitReads_.submit({reads::Kind::LocalBranches, path, {}});
    }
}

void PreviewWindow::populateBranchPicker(HWND picker, const std::wstring& path,
                                         const std::wstring& preferred, bool defaultCurrent) {
    SendMessageW(picker, CB_RESETCONTENT, 0, 0);
    const auto found = branches_.find(path);
    if (found == branches_.end()) {
        return;
    }
    int selected = -1;
    int current = -1;
    int local = -1;
    const auto& entries = found->second.branches;
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const auto& branch = entries[index];
        const auto label = branch.localAvailable ? branch.name : branch.name + L"（远端）";
        SendMessageW(picker, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (branch.ref == preferred) selected = static_cast<int>(index);
        if (branch.current) current = static_cast<int>(index);
        if (local < 0 && branch.localAvailable) local = static_cast<int>(index);
    }
    if (selected < 0 && preferred.empty() && defaultCurrent) {
        selected = current >= 0 ? current : local;
    }
    selectOption(picker, selected);
}

void PreviewWindow::activateSource(std::wstring path, std::wstring wanted) {
    sourcePath_ = std::move(path);
    wantedSourceRef_ = std::move(wanted);
    fillRepositories(sourceRepo_, sourcePath_);
    sourcePath_ = repositoryAt(sourceRepo_);
    sourceRef_.clear();
    sourceMessage_.clear();
    requestCommits(true);
    updateSourceBranches();
    requestBranches(sourcePath_);
}

void PreviewWindow::updateSourceBranches() {
    populateBranchPicker(sourceBranch_, sourcePath_, wantedSourceRef_, true);
    setSourceRevision(branchAt(sourceBranch_, sourcePath_));
}

void PreviewWindow::setSourceRevision(const git::Branch* branch) {
    if (!branch) {
        sourceMessage_ = sourcePath_.empty() ? (preferences_.repos.empty() ? L"请在「管理仓库」中添加源仓库。"
                                                                            : L"请选择源仓库。")
                            : wantedSourceRef_.empty() ? L"请选择源分支。"
                                                       : L"组合引用的源分支暂不可用。";
        if (!sourceRef_.empty()) {
            sourceRef_.clear();
            requestCommits(true);
        } else {
            applyFilter(true);
        }
        return;
    }
    wantedSourceRef_ = branch->ref;
    if (!branch->localAvailable) {
        sourceRef_.clear();
        sourceMessage_ = L"此分支已在远端公布，请先在源仓库拉取再读取提交。";
        requestCommits(true);
        return;
    }
    if (sourceRef_ != branch->ref) {
        sourceRef_ = branch->ref;
        sourceMessage_.clear();
        requestCommits(true);
    }
}

void PreviewWindow::requestCommits(bool firstPage, bool retainSelection) {
    if (firstPage) {
        ++readGeneration_;
        commitLoading_ = false;
        hasMoreCommits_ = false;
        pageAnchor_.clear();
        ListView_SetItemCountEx(list_, 0, 0);
        commits_.clear();
        visible_.clear();
        retainSelection_ = retainSelection;
        if (!retainSelection_) {
            checked_.clear();
            selectionOrder_.clear();
        }
        loaded_ = 0;
    }
    if (!sourcePath_.empty() && !sourceRef_.empty() && !commitLoading_) {
        const auto revision = pageAnchor_.empty() ? sourceRef_ : pageAnchor_;
        commitLoading_ = gitReads_.submit({reads::Kind::Commits, sourcePath_, revision,
                                          commits_.size(), readGeneration_});
        if (!commitLoading_) {
            sourceMessage_ = L"无法启动提交读取。";
        } else {
            sourceMessage_ = L"正在读取本地提交…";
        }
    }
    applyFilter(firstPage);
}

void PreviewWindow::receiveGit() {
    for (auto& reply : gitReads_.take()) {
        const auto& path = reply.request.path;
        switch (reply.request.kind) {
        case reads::Kind::Repository: {
            if (!reply.error.empty()) {
                appendLog(reply.error);
                MessageBoxW(window_, reply.error.c_str(), L"仓库校验失败", MB_OK | MB_ICONWARNING);
                break;
            }
            const auto& repo = reply.repository;
            const auto present = std::find_if(preferences_.repos.begin(), preferences_.repos.end(),
                [&repo](const settings::Repo& entry) {
                    return CompareStringOrdinal(entry.path.c_str(), -1, repo.path.c_str(), -1, TRUE)
                           == CSTR_EQUAL;
                });
            if (present == preferences_.repos.end()) {
                preferences_.repos.push_back({repo.path, repo.name});
                for (auto& target : targets_) {
                    fillRepositories(target.repo, target.path);
                }
                storePreferences();
                activateSource(repo.path);
                appendLog(L"已添加仓库：" + repo.name);
            } else {
                activateSource(present->path);
                appendLog(L"该仓库已登记，已切换到该源仓库。");
            }
            break;
        }
        case reads::Kind::LocalBranches:
        case reads::Kind::RemoteBranches: {
            auto found = branches_.find(path);
            if (found == branches_.end()) {
                break;
            }
            auto& cache = found->second;
            const bool local = reply.request.kind == reads::Kind::LocalBranches;
            if (local) cache.localPending = false; else cache.remotePending = false;
            if (!reply.error.empty()) {
                appendLog(reply.error);
                if (sourcePath_ == path && commits_.empty()) {
                    sourceMessage_ = reply.error;
                    applyFilter(false);
                }
                break;
            }
            cache.branches = std::move(reply.branches);
            if (sourcePath_ == path) {
                updateSourceBranches();
            }
            for (auto& target : targets_) {
                if (target.path == path) {
                    populateBranchPicker(target.branch, path, target.ref, false);
                }
            }
            if (local) {
                cache.remotePending = gitReads_.submit({reads::Kind::RemoteBranches, path, {}});
            }
            updateStatus();
            break;
        }
        case reads::Kind::Commits: {
            if (reply.request.generation != readGeneration_ || path != sourcePath_) {
                break;
            }
            commitLoading_ = false;
            if (!reply.error.empty()) {
                sourceMessage_ = reply.error;
                appendLog(reply.error);
            } else {
                hasMoreCommits_ = reply.commits.size() > PageSize;
                if (hasMoreCommits_) reply.commits.resize(PageSize);
                if (pageAnchor_.empty() && !reply.commits.empty()) {
                    pageAnchor_ = reply.commits.front().id;
                }
                sourceMessage_ = L"该分支暂无提交。";
                for (auto& row : reply.commits) {
                    addCommit(std::move(row.id), std::move(row.subject), std::move(row.author), std::move(row.time));
                }
                loaded_ = commits_.size();
                if (retainSelection_) {
                    std::erase_if(selectionOrder_, [this](const std::wstring& hash) {
                        return std::none_of(commits_.begin(), commits_.end(),
                                            [&hash](const CommitRow& row) { return row.id == hash; });
                    });
                    checked_ = {selectionOrder_.begin(), selectionOrder_.end()};
                    retainSelection_ = false;
                }
            }
            applyFilter(reply.request.offset == 0);
            break;
        }
        }
    }
}

bool PreviewWindow::realConfigurationReady() const {
    return !sourcePath_.empty() && branchAt(sourceBranch_, sourcePath_) != nullptr && !targets_.empty() &&
           std::all_of(targets_.begin(), targets_.end(), [this](const TargetRow& row) {
               return !row.path.empty() && !row.ref.empty() && branchAt(row.branch, row.path) != nullptr;
           });
}

std::vector<settings::Target> PreviewWindow::configuredTargets() const {
    std::vector<settings::Target> saved;
    saved.reserve(targets_.size());
    for (const auto& target : targets_) {
        saved.push_back({target.path, target.ref});
    }
    return saved;
}

void PreviewWindow::copyChecked() const {
    std::wstring hashes;
    for (const auto& row : commits_) {
        if (checked_.contains(row.id)) {
            if (!hashes.empty()) hashes += L"\r\n";
            hashes += row.id;
        }
    }
    if (hashes.empty() || !OpenClipboard(window_)) {
        return;
    }
    const auto bytes = (hashes.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory) {
        if (void* buffer = GlobalLock(memory)) {
            std::memcpy(buffer, hashes.c_str(), bytes);
            GlobalUnlock(memory);
            if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory)) {
                memory = nullptr;
            }
        }
        if (memory) GlobalFree(memory);
    }
    CloseClipboard();
}

void PreviewWindow::selectGroup(bool loadData) {
    const int index = currentOption(group_);
    if (!demo_) {
        if (index < 0 || static_cast<std::size_t>(index) >= preferences_.groups.size()) {
            return;
        }
        const auto& group = preferences_.groups[static_cast<std::size_t>(index)];
        applyingGroup_ = true;
        for (const auto& row : targets_) {
            DestroyWindow(row.repo);
            DestroyWindow(row.branch);
            DestroyWindow(row.remove);
        }
        targets_.clear();
        targetScroll_ = 0;
        activateSource(group.sourcePath, group.sourceBranch);
        for (const auto& target : group.targets) {
            addTarget({-1, -1}, false, &target);
        }
        applyingGroup_ = false;
        layoutTargets();
        updateStatus();
        appendLog(L"已加载组合「" + group.name + L"」。");
        return;
    }
    if (index < 0 || static_cast<std::size_t>(index) >= groups_.size()) {
        return;
    }
    applyingGroup_ = true;
    for (const auto& row : targets_) {
        DestroyWindow(row.repo);
        DestroyWindow(row.branch);
        DestroyWindow(row.remove);
    }
    targets_.clear();
    targetScroll_ = 0;
    const auto& group = groups_[static_cast<std::size_t>(index)];
    selectOption(sourceRepo_, group.repo);
    selectOption(sourceBranch_, group.branch);
    for (const auto& destination : group.targets) {
        addTarget(destination, false);
    }
    applyingGroup_ = false;
    if (loadData) {
        layoutTargets();
        loadSamples();
        appendLog(L"已切换到组合「" + group.name + L"」。");
    }
}

void PreviewWindow::saveGroup() {
    if (!demo_) {
        if (!realConfigurationReady()) {
            MessageBoxW(window_, L"请选择源仓库、源分支以及每个目标的仓库和分支。",
                        L"配置尚未完成", MB_OK | MB_ICONINFORMATION);
            return;
        }
        const auto name = config_dialog::nameGroup(window_, palette_, dpi_,
                                                   L"组合 " + std::to_wstring(preferences_.groups.size() + 1));
        if (name.empty()) {
            return;
        }
        auto existing = std::find_if(preferences_.groups.begin(), preferences_.groups.end(),
                                      [&name](const settings::Group& group) { return group.name == name; });
        auto entry = settings::Group{name, sourcePath_, wantedSourceRef_, configuredTargets()};
        int selected = 0;
        if (existing != preferences_.groups.end()) {
            if (MessageBoxW(window_, L"已有同名组合，确定覆盖？", L"覆盖组合",
                            MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK) {
                return;
            }
            selected = static_cast<int>(existing - preferences_.groups.begin());
            *existing = std::move(entry);
        } else {
            selected = static_cast<int>(preferences_.groups.size());
            preferences_.groups.push_back(std::move(entry));
        }
        fillSavedGroups(selected);
        storePreferences();
        appendLog(L"已保存组合「" + name + L"」。");
        return;
    }
    Group group{L"演示组合 " + std::to_wstring(++savedCount_), currentOption(sourceRepo_),
                currentOption(sourceBranch_), {}};
    for (const auto& target : targets_) {
        group.targets.push_back(target.destination);
    }
    SendMessageW(group_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(group.name.c_str()));
    groups_.push_back(std::move(group));
    selectOption(group_, static_cast<int>(groups_.size() - 1));
    appendLog(L"当前配置已保存为「" + groups_.back().name + L"」，本次演示内可切换。");
}

void PreviewWindow::addTarget(Destination destination, bool scrollToEnd, const settings::Target* preset) {
    const int serial = targetSerial_++;
    constexpr DWORD combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS;
    HWND repo = control(WC_COMBOBOXW, L"", combo, 2100 + serial, 0, targetsPanel_);
    HWND branch = control(WC_COMBOBOXW, L"", combo, 3100 + serial, 0, targetsPanel_);
    branch_tooltip::install(branch);
    HWND remove = control(L"BUTTON", L"移除", WS_TABSTOP | BS_OWNERDRAW | BS_NOTIFY,
                          1100 + serial, 0, targetsPanel_);
    TargetRow row{destination, repo, branch, remove, {}, {}};
    if (demo_) {
        fillCombo(repo, demo::RepositoryNames, std::size(demo::RepositoryNames), destination.repo);
        fillCombo(branch, demo::BranchNames, std::size(demo::BranchNames), destination.branch);
    } else {
        if (preset) {
            row.path = preset->path;
            row.ref = preset->branch;
        }
        fillRepositories(repo, row.path);
        row.path = repositoryAt(repo);
        populateBranchPicker(branch, row.path, row.ref, false);
        requestBranches(row.path);
    }
    targets_.push_back(std::move(row));
    if (!applyingGroup_) {
        if (scrollToEnd) {
            scrollTargets(SB_BOTTOM);
            SetFocus(repo);
        } else {
            layoutTargets();
        }
        updateStatus();
    }
}

void PreviewWindow::removeTarget(HWND sender) {
    const auto found = std::find_if(targets_.begin(), targets_.end(),
                                    [sender](const TargetRow& row) { return row.remove == sender; });
    if (found == targets_.end()) {
        return;
    }
    const HWND focused = GetFocus();
    if (focused == found->repo || focused == found->branch || focused == found->remove) {
        SetFocus(addTarget_);
    }
    DestroyWindow(found->repo);
    DestroyWindow(found->branch);
    DestroyWindow(found->remove);
    targets_.erase(found);
    layoutTargets();
    updateStatus();
    appendLog(L"已移除一个目标。");
}

void PreviewWindow::loadSamples(bool initial) {
    ListView_SetItemCountEx(list_, 0, 0);
    commits_.clear();
    visible_.clear();
    checked_.clear();
    selectionOrder_.clear();
    auto samples = demo::sampleCommits(currentOption(sourceRepo_), currentOption(sourceBranch_));
    commits_.reserve(samples.size());
    for (auto& item : samples) {
        addCommit(std::move(item.id), std::move(item.subject), std::move(item.author), std::move(item.time));
    }
    loaded_ = (std::min)(PageSize, commits_.size());
    if (initial && commits_.size() >= 4) {
        checked_.insert(commits_[0].id);
        checked_.insert(commits_[3].id);
    }
    applyFilter(true);
}

void PreviewWindow::addCommit(std::wstring id, std::wstring subject, std::wstring author, std::wstring time) {
    auto shortId = id.substr(0, 8);
    auto searchable = folded(id + L"\n" + subject + L"\n" + author);
    const auto authored = authorTime(time);
    time = time.substr(0, 16);
    std::replace(time.begin(), time.end(), L'T', L' ');
    commits_.push_back({std::move(id), std::move(shortId), std::move(subject),
                        std::move(author), std::move(time), std::move(searchable), authored});
}

void PreviewWindow::applyFilter(bool resetPosition) {
    const auto query = folded(textOf(search_));
    if (resetPosition) {
        ListView_SetItemState(list_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    }
    visible_.clear();
    for (std::size_t index = 0; index < loaded_; ++index) {
        if (query.empty() || commits_[index].searchable.find(query) != std::wstring::npos) {
            visible_.push_back(index);
        }
    }
    ListView_SetItemCountEx(list_, static_cast<int>(visible_.size()), resetPosition ? 0 : LVSICF_NOSCROLL);
    if (resetPosition && !visible_.empty()) {
        ListView_EnsureVisible(list_, 0, FALSE);
    }
    const UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    if (visible_.empty()) {
        const wchar_t* message = !demo_ && commits_.empty() && !sourceMessage_.empty()
                                  ? sourceMessage_.c_str() : L"已加载的提交中没有匹配结果。";
        SetWindowTextW(empty_, message);
        SetWindowPos(empty_, HWND_TOP, 0, 0, 0, 0, flags | SWP_SHOWWINDOW);
    } else {
        ShowWindow(empty_, SW_HIDE);
    }
    InvalidateRect(list_, nullptr, FALSE);
    updateTitle();
    updateStatus();
}

void PreviewWindow::updateTitle() {
    const int index = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
    if (index < 0 || static_cast<std::size_t>(index) >= visible_.size()) {
        SetWindowTextW(selectedTitle_, L"");
        return;
    }
    const auto& item = commits_[visible_[static_cast<std::size_t>(index)]];
    const auto description = item.shortId + L"  ·  " + item.subject;
    SetWindowTextW(selectedTitle_, description.c_str());
}

void PreviewWindow::updateStatus() {
    const bool configurationReady = demo_ ? !targets_.empty() : realConfigurationReady();
    const bool canExecute = !executing_ && !commitLoading_ && configurationReady &&
                            (demo_ || !sourceRef_.empty()) &&
                            !checked_.empty() && !commits_.empty();
    EnableWindow(execute_, canExecute);
    EnableWindow(clear_, !executing_ && !checked_.empty());
    EnableWindow(copy_, !executing_ && !checked_.empty());
    EnableWindow(more_, !executing_ && (demo_ ? loaded_ < commits_.size() : hasMoreCommits_ && !commitLoading_));
    EnableWindow(refresh_, !executing_ && (demo_ || !sourcePath_.empty()));
    for (HWND item : {group_, saveGroup_, sourceRepo_, sourceBranch_, addTarget_, search_, list_,
                      usage_, toggleTheme_, toggleLog_, clearLog_}) {
        EnableWindow(item, !executing_);
    }
    if (manageGroups_) EnableWindow(manageGroups_, !executing_);
    EnableWindow(manageRepos_, !executing_);
    for (const auto& target : targets_) {
        for (HWND item : {target.repo, target.branch, target.remove}) {
            EnableWindow(item, !executing_);
        }
    }
    const auto status = L"已勾选 " + std::to_wstring(checked_.size()) + L" 条提交  ·  " +
                        std::to_wstring(targets_.size()) + L" 个目标";
    const auto loadedCount = L"已加载 " + std::to_wstring(loaded_) + L" 条";
    const auto count = visible_.size() == loaded_ ? loadedCount
        : L"匹配 " + std::to_wstring(visible_.size()) + L" 条  ·  " + loadedCount;
    SetWindowTextW(status_, status.c_str());
    SetWindowTextW(commitsCount_, count.c_str());
    if (!executing_) {
        SetWindowTextW(execute_, L"执行预览");
    }
}

void PreviewWindow::toggleCheck(int index) {
    if (executing_ || index < 0 || static_cast<std::size_t>(index) >= visible_.size()) {
        return;
    }
    const auto& id = commits_[visible_[static_cast<std::size_t>(index)]].id;
    if (!checked_.erase(id)) {
        checked_.insert(id);
        selectionOrder_.push_back(id);
    } else {
        std::erase(selectionOrder_, id);
    }
    ListView_RedrawItems(list_, index, index);
    updateStatus();
}

void PreviewWindow::showLog(bool expanded) {
    if (!expanded && draggingLog_) {
        finishLogDrag();
        if (GetCapture() == window_) {
            ReleaseCapture();
        }
    }
    logOpen_ = expanded;
    ShowWindow(log_, expanded ? SW_SHOW : SW_HIDE);
    ShowWindow(clearLog_, expanded ? SW_SHOW : SW_HIDE);
    SetWindowTextW(toggleLog_, expanded ? L"收起日志" : L"展开日志");
    layout();
}

RECT PreviewWindow::logSplitter() const {
    return {0, footerRect_.top - px(2), footerRect_.right, footerRect_.top + px(7)};
}

int PreviewWindow::clampLogHeight(int requested, int clientHeight) const {
    const int minimum = px(70);
    const int maximum = (std::max)(minimum, clientHeight - px(420));
    return std::clamp(requested, minimum, maximum);
}

void PreviewWindow::dragLogTo(int pointerY) {
    RECT bounds{};
    GetClientRect(window_, &bounds);
    const int next = clampLogHeight(logDragStartHeight_ + logDragStartY_ - pointerY, bounds.bottom);
    if (next != layoutLogHeight_) {
        logHeightDip_ = MulDiv(next, 96, static_cast<int>(dpi_));
        logHeightChanged_ = true;
        layout();
    }
}

void PreviewWindow::finishLogDrag() {
    if (!draggingLog_) {
        return;
    }
    draggingLog_ = false;
    const RECT splitter = logSplitter();
    InvalidateRect(window_, &splitter, TRUE);
    if (std::exchange(logHeightChanged_, false)) {
        saveWindow();
    }
}

void PreviewWindow::appendLog(std::wstring text) {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t stamp[16]{};
    std::swprintf(stamp, 16, L"[%02u:%02u:%02u] ", static_cast<unsigned>(time.wHour),
                  static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond));
    const auto last = text.find_last_not_of(L"\r\n");
    if (last == std::wstring::npos) {
        text.clear();
    } else {
        text.resize(last + 1);
    }
    int length = GetWindowTextLengthW(log_);
    if (length > 24000) {
        const LRESULT trimTo = SendMessageW(log_, EM_LINEINDEX, 30, 0);
        SendMessageW(log_, EM_SETSEL, 0, trimTo > 0 ? trimTo : length);
        SendMessageW(log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
        length = GetWindowTextLengthW(log_);
    }
    const auto line = (length ? std::wstring(L"\r\n") : std::wstring{}) + stamp + text;
    SendMessageW(log_, EM_SETSEL, length, length);
    SendMessageW(log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line.c_str()));
    SendMessageW(log_, EM_SCROLLCARET, 0, 0);
    SetWindowTextW(logSummary_, text.c_str());
}

RECT PreviewWindow::executionArea() const {
    return {0, 0, footerRect_.right, footerRect_.top};
}

void PreviewWindow::showExecuting() {
    focusBeforeExecution_ = GetFocus();
    if (draggingLog_) {
        finishLogDrag();
        if (GetCapture() == window_) {
            ReleaseCapture();
        }
    }
    executing_ = true;
    updateStatus();
    SetWindowTextW(execute_, demo_ ? L"正在演示…" : L"正在执行…");
    if (!executionOverlay_) {
        executionOverlay_ = execution_overlay::create(window_);
    }
    if (executionOverlay_) {
        execution_overlay::show(executionOverlay_, executionArea(), palette_, dpi_, demo_);
    }
    if (logOpen_) {
        SetFocus(log_);
    } else {
        SetFocus(executionOverlay_ && IsWindowVisible(executionOverlay_) ? executionOverlay_ : window_);
    }
}

void PreviewWindow::finishExecuting() {
    executing_ = false;
    if (executionOverlay_) {
        execution_overlay::hide(executionOverlay_);
    }
    updateStatus();
    const HWND previous = std::exchange(focusBeforeExecution_, nullptr);
    if (previous && IsChild(window_, previous) && IsWindowVisible(previous) && IsWindowEnabled(previous)) {
        SetFocus(previous);
    }
}

void PreviewWindow::beginPreview() {
    if (executing_ || targets_.empty() || checked_.empty()) {
        return;
    }
    if (!demo_) {
        beginRealExecution();
        return;
    }
    std::vector<display::Target> destinations;
    destinations.reserve(targets_.size());
    for (const auto& row : targets_) {
        const auto& destination = row.destination;
        destinations.push_back({demo::RepositoryNames[destination.repo], demo::BranchNames[destination.branch]});
    }
    if (!preview::confirm(window_, palette_, dpi_, checked_.size(), destinations)) {
        return;
    }
    previewStep_ = 0;
    showExecuting();
    appendLog(L"已开始演示，准备示例提交。");
    if (!SetTimer(window_, PreviewTimer, 350, nullptr)) {
        while (executing_) {
            advancePreview();
        }
    }
}

void PreviewWindow::beginRealExecution() {
    if (!realConfigurationReady() || sourceRef_.empty()) {
        return;
    }
    workflow::Plan plan{sourcePath_, sourceRef_, {}, {}};
    std::vector<const CommitRow*> ordered;
    ordered.reserve(selectionOrder_.size());
    for (const auto& hash : selectionOrder_) {
        const auto found = std::find_if(commits_.begin(), commits_.end(),
                                        [&hash](const CommitRow& row) { return row.id == hash; });
        if (found != commits_.end()) ordered.push_back(&*found);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const CommitRow* lhs, const CommitRow* rhs) {
        return lhs->authored < rhs->authored;
    });
    for (const auto* row : ordered) plan.commits.push_back(row->id);
    if (plan.commits.empty()) {
        return;
    }
    std::vector<display::Target> names;
    for (const auto& row : targets_) {
        if (row.path == sourcePath_ && shortBranch(row.ref) == shortBranch(sourceRef_)) {
            MessageBoxW(window_, L"源仓库的当前源分支不能作为同一个工作区的目标。",
                        L"目标分支无效", MB_OK | MB_ICONWARNING);
            return;
        }
        const auto duplicate = std::any_of(plan.targets.begin(), plan.targets.end(),
            [&row](const workflow::Target& existing) {
                return existing.path == row.path && shortBranch(existing.branch) == shortBranch(row.ref);
            });
        if (duplicate) {
            MessageBoxW(window_, L"同一仓库和分支重复添加，请移除重复的目标。",
                        L"重复的目标", MB_OK | MB_ICONWARNING);
            return;
        }
        names.push_back({row.path, shortBranch(row.ref)});
        plan.targets.push_back({row.path, row.ref});
    }
    if (!preview::confirm(window_, palette_, dpi_, plan.commits.size(), names, false)) {
        return;
    }
    showExecuting();
    appendLog(L"开始执行 Cherry-pick。");
    if (!gitExecution_.start(window_, std::move(plan))) {
        finishExecuting();
        appendLog(L"无法启动 Git 执行任务。");
        PostMessageW(window_, reads::Ready, 0, 0);
    }
}

void PreviewWindow::receiveExecution() {
    auto update = gitExecution_.take();
    for (const auto& message : update.log) {
        appendLog(message);
    }
    if (update.decision) {
        gitExecution_.choose(update.decision->applied ? chooseConflict(window_, *update.decision)
                                                       : workflow::FailureChoice::KeepApplied);
    }
    if (update.alreadyApplied) {
        gitExecution_.choose(chooseAlreadyApplied(window_, *update.alreadyApplied));
    }
    if (update.result) {
        finishExecuting();
        std::size_t pushed = 0;
        std::size_t pushFailed = 0;
        std::size_t failed = 0;
        std::size_t recovery = 0;
        std::size_t skipped = 0;
        std::size_t allSkipped = 0;
        bool batchAborted = false;
        for (const auto& row : *update.result) {
            skipped += row.skipped;
            batchAborted = batchAborted || row.batchAborted;
            if (row.pushed) ++pushed;
            else if (row.pushFailed) ++pushFailed;
            else if (row.allSkipped) ++allSkipped;
            else if (!row.batchAborted) ++failed;
            if (row.recoveryRequired) ++recovery;
            const auto label = row.pushed ? L"已推送" : row.pushFailed ? L"推送失败"
                              : row.batchAborted ? L"已中止" : row.allSkipped ? L"无需推送" : L"执行失败";
            appendLog(display::target(row.target.path, shortBranch(row.target.branch)) +
                      L"  ·  " + label + L"。 " + row.detail);
        }
        auto text = L"已推送 " + std::to_wstring(pushed) + L" 个目标，推送失败 " +
                    std::to_wstring(pushFailed) + L" 个，执行失败 " + std::to_wstring(failed) + L" 个。";
        if (skipped) {
            text += L"\n跳过已处理提交 " + std::to_wstring(skipped) + L" 次。";
        }
        if (allSkipped) {
            text += L"\n全部提交已处理而无需推送的目标有 " + std::to_wstring(allSkipped) + L" 个。";
        }
        if (batchAborted) {
            const std::size_t remaining = targets_.size() > update.result->size()
                ? targets_.size() - update.result->size() : 0;
            text = L"本批已中止。当前目标未推送，剩余 " + std::to_wstring(remaining) + L" 个目标未执行。\n" + text;
        }
        if (update.result->empty()) {
            text = L"执行未返回目标结果，请查看日志和实际工作区状态。";
        } else if (pushFailed) {
            text += L"\n推送失败的提交保留在对应本地分支，可检查后手动推送。";
        }
        if (recovery) {
            text += L"\n" + std::to_wstring(recovery) + L" 个目标需要手动检查工作区恢复，详情和暂存标识见日志。";
        }
        MessageBoxW(window_, text.c_str(), L"执行结果",
                    MB_OK | (recovery || batchAborted ? MB_ICONWARNING : MB_ICONINFORMATION));
        PostMessageW(window_, reads::Ready, 0, 0);
    }
}

void PreviewWindow::advancePreview() {
    if (previewStep_ < targets_.size()) {
        const auto& target = targets_[previewStep_++].destination;
        const auto result = display::target(demo::RepositoryNames[target.repo], demo::BranchNames[target.branch]) +
                            L"  ·  模拟成功";
        appendLog(result);
        return;
    }
    KillTimer(window_, PreviewTimer);
    finishExecuting();
    appendLog(L"演示完成，" + std::to_wstring(targets_.size()) + L" 个目标已模拟处理。");
}

void PreviewWindow::command(int id, int notification, HWND sender) {
    if (executing_) {
        return;
    }
    if (notification == CBN_CLOSEUP && (sender == sourceRepo_ || sender == sourceBranch_)) {
        RedrawWindow(window_, &sidebarRect_, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        return;
    }
    if (notification == BN_SETFOCUS) {
        ensureTargetVisible(sender);
        return;
    }
    if (notification == CBN_SELCHANGE) {
        if (id == GroupSelect) {
            selectGroup();
        } else if (id == SourceRepo || id == SourceBranch) {
            if (demo_) {
                loadSamples();
            } else if (id == SourceRepo) {
                activateSource(repositoryAt(sourceRepo_));
            } else {
                setSourceRevision(branchAt(sourceBranch_, sourcePath_));
            }
        } else {
            for (auto& target : targets_) {
                if (sender == target.repo) {
                    if (demo_) {
                        target.destination.repo = currentOption(sender);
                    } else {
                        target.path = repositoryAt(sender);
                        target.ref.clear();
                        populateBranchPicker(target.branch, target.path, {}, false);
                        requestBranches(target.path);
                    }
                }
                if (sender == target.branch) {
                    if (demo_) {
                        target.destination.branch = currentOption(sender);
                    } else if (const auto* branch = branchAt(sender, target.path)) {
                        target.ref = branch->ref;
                    }
                }
            }
        }
        updateStatus();
        return;
    }
    if (id == Search && notification == EN_CHANGE && list_) {
        applyFilter(true);
        return;
    }
    if (notification != BN_CLICKED) {
        return;
    }
    switch (id) {
    case Usage:
        usage::show(window_, palette_, dpi_, demo_);
        return;
    case ToggleTheme:
        dark_ = !dark_;
        applyTheme();
        if (!demo_) {
            preferences_.dark = dark_;
            storePreferences();
        }
        return;
    case AddTarget:
        addTarget({targets_.size() % 2 == 0 ? 1 : 2, 1}, true);
        appendLog(L"已添加一个目标，可在左侧切换仓库和分支。");
        return;
    case SaveGroup:
        saveGroup();
        return;
    case ManageRepos:
        if (!demo_) {
            manageRepositories();
            return;
        }
        MessageBoxW(window_, L"游戏客户端\n美服发布\n国服发布\n\n以上三个仓库仅用于界面演示。",
                    L"管理仓库", MB_OK | MB_ICONINFORMATION);
        return;
    case ManageGroups:
        manageGroups();
        return;
    case Clear:
        checked_.clear();
        selectionOrder_.clear();
        InvalidateRect(list_, nullptr, FALSE);
        updateStatus();
        return;
    case Copy:
        if (demo_) appendLog(L"模拟复制 " + std::to_wstring(checked_.size()) + L" 条完整哈希。");
        else copyChecked();
        return;
    case More:
        if (demo_) {
            loaded_ = (std::min)(loaded_ + PageSize, commits_.size());
            applyFilter(false);
        } else {
            requestCommits(false);
        }
        return;
    case RefreshCommits:
        if (demo_) {
            loaded_ = (std::min)(PageSize, commits_.size());
            applyFilter(true);
        } else {
            requestBranches(sourcePath_);
            requestCommits(true, true);
        }
        return;
    case ClearLog:
        SetWindowTextW(log_, L"");
        SetWindowTextW(logSummary_, L"");
        return;
    case Execute:
        beginPreview();
        return;
    case ToggleLog:
        showLog(!logOpen_);
        if (!demo_) {
            preferences_.logOpen = logOpen_;
            storePreferences();
        }
        return;
    default:
        removeTarget(sender);
    }
}

LRESULT PreviewWindow::notify(NMHDR& header) {
    if (header.hwndFrom != list_) {
        return 0;
    }
    if (header.code == NM_CUSTOMDRAW) {
        auto& draw = reinterpret_cast<NMLVCUSTOMDRAW&>(header);
        if (draw.nmcd.dwDrawStage == CDDS_PREPAINT) {
            prepareCommitPaint();
            return CDRF_NOTIFYPOSTPAINT | (highContrast_ ? CDRF_DODEFAULT : CDRF_NOTIFYITEMDRAW);
        }
        if (draw.nmcd.dwDrawStage == CDDS_ITEMPREPAINT && !highContrast_) {
            paintCommit(draw);
            return CDRF_SKIPDEFAULT;
        }
        if (draw.nmcd.dwDrawStage == CDDS_POSTPAINT) {
            paintEmptyCommitArea(draw.nmcd.hdc);
            return CDRF_DODEFAULT;
        }
    }
    if (header.code == LVN_ITEMCHANGED || header.code == LVN_ODSTATECHANGED) {
        updateTitle();
        return 0;
    }
    if (header.code != LVN_GETDISPINFOW) {
        return 0;
    }
    auto& item = reinterpret_cast<NMLVDISPINFOW&>(header).item;
    if (item.iItem < 0 || static_cast<std::size_t>(item.iItem) >= visible_.size()) {
        return 0;
    }
    const auto& row = commits_[visible_[static_cast<std::size_t>(item.iItem)]];
    if ((item.mask & LVIF_TEXT) && item.cchTextMax > 0 && item.pszText) {
        const std::wstring* fields[] = {&row.shortId, &row.subject, &row.author, &row.time};
        if (item.iSubItem >= 0 && item.iSubItem < 4) {
            lstrcpynW(item.pszText, fields[item.iSubItem]->c_str(), item.cchTextMax);
        }
    }
    if (item.mask & LVIF_STATE) {
        item.stateMask |= LVIS_STATEIMAGEMASK;
        item.state = INDEXTOSTATEIMAGEMASK(checked_.contains(row.id) ? 2 : 1);
    }
    return 0;
}

LRESULT PreviewWindow::handle(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        dpi_ = GetDpiForWindow(window_);
        HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW), 0, nullptr};
        SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
        highContrast_ = (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
        applyTheme();
        createControls();
        controlsReady_ = true;
        applyTheme(false);
        return 0;
    }
    case WM_SIZE:
        layout();
        return 0;
    case WM_EXITSIZEMOVE:
        RedrawWindow(window_, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        return 0;
    case InitReal:
        initReal();
        return 0;
    case reads::Ready:
        if (!executing_) {
            receiveGit();
        }
        return 0;
    case execution::Ready:
        receiveExecution();
        return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = {px(930), px(590)};
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        setFonts();
        applyTheme();
        const auto& suggested = *reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window_, nullptr, suggested.left, suggested.top,
                     suggested.right - suggested.left, suggested.bottom - suggested.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_ERASEBKGND:
        paintBackground(reinterpret_cast<HDC>(wParam));
        return 1;
    case WM_SETCURSOR: {
        if (!executing_ && logOpen_ && LOWORD(lParam) == HTCLIENT) {
            POINT point{};
            GetCursorPos(&point);
            ScreenToClient(window_, &point);
            const RECT splitter = logSplitter();
            if (draggingLog_ || PtInRect(&splitter, point)) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
                return TRUE;
            }
        }
        break;
    }
    case WM_LBUTTONDOWN: {
        if (executing_) {
            return 0;
        }
        const POINT click{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        const RECT splitter = logSplitter();
        if (logOpen_ && PtInRect(&splitter, click)) {
            draggingLog_ = true;
            logHeightChanged_ = false;
            logDragStartY_ = click.y;
            logDragStartHeight_ = layoutLogHeight_;
            SetCapture(window_);
            SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
            InvalidateRect(window_, &splitter, TRUE);
            return 0;
        }
        if (PtInRect(&searchRect_, click)) {
            SetFocus(search_);
            return 0;
        }
        break;
    }
    case WM_MOUSEMOVE:
        if (draggingLog_) {
            dragLogTo(static_cast<short>(HIWORD(lParam)));
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (draggingLog_) {
            dragLogTo(static_cast<short>(HIWORD(lParam)));
            finishLogDrag();
            if (GetCapture() == window_) {
                ReleaseCapture();
            }
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        finishLogDrag();
        break;
    case WM_CTLCOLORSTATIC: {
        const HWND child = reinterpret_cast<HWND>(lParam);
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const bool top = child == groupLabel_ || child == mode_;
        const bool canvas = child == logSummary_;
        const bool field = child == log_ || child == repoLabel_ || child == branchLabel_;
        const bool rail = child == targetsPanel_ || child == sourceTitle_ ||
                          child == targetsTitle_ || child == noTargets_ || child == status_;
        SetBkColor(dc, top ? palette_.toolbar : canvas ? palette_.canvas : field ? palette_.field
                     : rail ? palette_.rail : palette_.pane);
        const bool secondary = child == status_ || child == selectedTitle_ || child == commitsCount_ ||
                               child == logSummary_ || child == noTargets_ || child == groupLabel_ ||
                               child == repoLabel_ || child == branchLabel_;
        SetTextColor(dc, child == mode_ ? palette_.accent : secondary ? palette_.muted : palette_.ink);
        return reinterpret_cast<LRESULT>(top ? toolbarBrush_ : canvas ? canvasBrush_ : field ? fieldBrush_
                                        : rail ? railBrush_ : paneBrush_);
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        SetBkColor(dc, palette_.field);
        SetTextColor(dc, palette_.ink);
        return reinterpret_cast<LRESULT>(fieldBrush_);
    }
    case WM_CTLCOLORBTN: {
        const auto surface = buttonSurface(reinterpret_cast<HWND>(lParam));
        SetBkColor(reinterpret_cast<HDC>(wParam), surface.color);
        return reinterpret_cast<LRESULT>(surface.brush);
    }
    case WM_MEASUREITEM: {
        auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (item.CtlType == ODT_COMBOBOX) {
            item.itemHeight = px(21);
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (item.CtlType == ODT_BUTTON) {
            HDC bufferDc = nullptr;
            if (const HPAINTBUFFER buffer = BeginBufferedPaint(
                    item.hDC, &item.rcItem, BPBF_COMPATIBLEBITMAP, nullptr, &bufferDc)) {
                auto bufferedItem = item;
                bufferedItem.hDC = bufferDc;
                paintButton(bufferedItem);
                EndBufferedPaint(buffer, TRUE);
            } else {
                paintButton(item);
            }
            return TRUE;
        }
        if (item.CtlType == ODT_COMBOBOX) {
            paintCombo(item);
            return TRUE;
        }
        break;
    }
    case WM_NOTIFY:
        return notify(*reinterpret_cast<NMHDR*>(lParam));
    case WM_COMMAND:
        command(LOWORD(wParam), HIWORD(wParam), reinterpret_cast<HWND>(lParam));
        return 0;
    case WM_TIMER:
        if (wParam == PreviewTimer && executing_) {
            advancePreview();
        }
        return 0;
    case WM_CLOSE:
        if (!demo_ && executing_) {
            MessageBoxW(window_, L"Git 操作正在执行或恢复工作区，请等待结果。", L"正在执行",
                        MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        saveWindow();
        break;
    case WM_DESTROY:
        KillTimer(window_, PreviewTimer);
        gitReads_.close();
        gitExecution_.close();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window_, message, wParam, lParam);
}

LRESULT CALLBACK PreviewWindow::procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* app = reinterpret_cast<PreviewWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        app = static_cast<PreviewWindow*>(reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams);
        app->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->handle(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK PreviewWindow::panelProcedure(
    HWND panel, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    auto* app = reinterpret_cast<PreviewWindow*>(data);
    switch (message) {
    case WM_COMMAND:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
    case WM_MEASUREITEM:
    case WM_DRAWITEM:
        return SendMessageW(app->window_, message, wParam, lParam);
    case WM_VSCROLL:
        app->scrollTargets(LOWORD(wParam));
        return 0;
    case WM_MOUSEWHEEL:
        app->scrollTargets(GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? SB_LINEUP : SB_LINEDOWN);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(panel, &paint);
        app->paintTargets(dc);
        EndPaint(panel, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        app->paintTargets(reinterpret_cast<HDC>(wParam));
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCDESTROY:
        RemoveWindowSubclass(panel, panelProcedure, id);
        break;
    }
    return DefSubclassProc(panel, message, wParam, lParam);
}

LRESULT CALLBACK PreviewWindow::listProcedure(
    HWND list, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    auto* app = reinterpret_cast<PreviewWindow*>(data);
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_LBUTTONDBLCLK) {
        LVHITTESTINFO hit{};
        hit.pt = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        ListView_HitTest(list, &hit);
        if (hit.iItem >= 0 && (hit.flags & LVHT_ONITEMSTATEICON)) {
            if (message == WM_LBUTTONDOWN) {
                SetFocus(list);
                ListView_SetItemState(list, hit.iItem, LVIS_SELECTED | LVIS_FOCUSED,
                                      LVIS_SELECTED | LVIS_FOCUSED);
                app->toggleCheck(hit.iItem);
            }
            return 0;
        }
    }
    if (message == WM_KEYDOWN && wParam == VK_SPACE) {
        if (!(lParam & (1L << 30))) {
            app->toggleCheck(ListView_GetNextItem(list, -1, LVNI_FOCUSED));
        }
        return 0;
    }
    if (message == WM_CHAR && wParam == L' ') {
        return 0;
    }
    if (message == WM_DESTROY) {
        replaceCheckImages(list, nullptr);
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(list, listProcedure, id);
    }
    return DefSubclassProc(list, message, wParam, lParam);
}

LRESULT CALLBACK PreviewWindow::headerProcedure(
    HWND header, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    auto* app = reinterpret_cast<PreviewWindow*>(data);
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(header, &paint);
        app->paintHeader(header, dc);
        EndPaint(header, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        app->paintHeader(header, reinterpret_cast<HDC>(wParam));
        return 0;
    }
    if (message == WM_ERASEBKGND) {
        return 1;
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(header, headerProcedure, id);
    }
    return DefSubclassProc(header, message, wParam, lParam);
}

LRESULT CALLBACK PreviewWindow::fieldProcedure(
    HWND field, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    auto* app = reinterpret_cast<PreviewWindow*>(data);
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(field, fieldProcedure, id);
    }
    const LRESULT result = DefSubclassProc(field, message, wParam, lParam);
    if (field == app->search_ && (message == WM_SETFOCUS || message == WM_KILLFOCUS)) {
        InvalidateRect(app->window_, &app->searchRect_, TRUE);
        InvalidateRect(field, nullptr, TRUE);
    }
    if (!app->dark_ || app->highContrast_) {
        return result;
    }
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
        RedrawWindow(field, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
    }
    if (message == WM_NCPAINT && field == app->log_) {
        const HDC dc = GetWindowDC(field);
        if (dc) {
            RECT frame{};
            GetWindowRect(field, &frame);
            OffsetRect(&frame, -frame.left, -frame.top);
            const COLORREF color = GetFocus() == field ? app->palette_.accent : app->palette_.line;
            const HBRUSH border = CreateSolidBrush(color);
            FrameRect(dc, &frame, border);
            InflateRect(&frame, -1, -1);
            FrameRect(dc, &frame, border);
            DeleteObject(border);
            ReleaseDC(field, dc);
        }
    }
    if (field == app->search_) {
        if (message == WM_PAINT) {
            if (const HDC dc = GetDC(field)) {
                app->paintSearchHint(dc);
                ReleaseDC(field, dc);
            }
        } else if (message == WM_PRINTCLIENT) {
            app->paintSearchHint(reinterpret_cast<HDC>(wParam));
        }
    }
    return result;
}

LRESULT CALLBACK PreviewWindow::pickerProcedure(
    HWND picker, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    auto* app = reinterpret_cast<PreviewWindow*>(data);
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(picker, &paint);
        app->paintPicker(picker, dc);
        EndPaint(picker, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        app->paintPicker(picker, reinterpret_cast<HDC>(wParam));
        return 0;
    }
    if (message == WM_ERASEBKGND) {
        return 1;
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(picker, pickerProcedure, id);
    }
    const LRESULT result = DefSubclassProc(picker, message, wParam, lParam);
    if (message == WM_SETFOCUS) {
        app->ensureTargetVisible(picker);
    }
    switch (message) {
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
    case WM_KEYDOWN:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case CB_SETCURSEL:
    case CB_SHOWDROPDOWN:
        InvalidateRect(picker, nullptr, FALSE);
        break;
    }
    return result;
}

LRESULT CALLBACK PreviewWindow::buttonProcedure(
    HWND button, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    if (message == WM_ERASEBKGND) {
        return TRUE;
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(button, buttonProcedure, id);
    }
    return DefSubclassProc(button, message, wParam, lParam);
}

int PreviewWindow::run(int showCommand) {
    INITCOMMONCONTROLSEX controls{sizeof(INITCOMMONCONTROLSEX), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&controls)) {
        return 1;
    }
    struct ClassIcons {
        HICON large = nullptr;
        HICON small = nullptr;
        ~ClassIcons() {
            if (large) DestroyIcon(large);
            if (small) DestroyIcon(small);
        }
    } icons;
    const auto iconResource = MAKEINTRESOURCEW(IDI_BATCHCHERRYPICK);
    LoadIconMetric(instance_, iconResource, LIM_LARGE, &icons.large);
    LoadIconMetric(instance_, iconResource, LIM_SMALL, &icons.small);

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = procedure;
    cls.hInstance = instance_;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = icons.large ? icons.large : LoadIconW(nullptr, IDI_APPLICATION);
    cls.hIconSm = icons.small;
    cls.lpszClassName = WindowClass;
    if (!RegisterClassExW(&cls)) {
        return 1;
    }
    dpi_ = GetDpiForSystem();
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int width = (std::min)(px(1176), static_cast<int>(work.right - work.left));
    const int height = (std::min)(px(702), static_cast<int>(work.bottom - work.top));
    const auto title = applicationTitle();
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, WindowClass, title.c_str(),
                         WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                         width, height, nullptr, nullptr, instance_, this)) {
        UnregisterClassW(WindowClass, instance_);
        return 1;
    }
    layout();
    ShowWindow(window_, showCommand);
    ListView_EnsureVisible(list_, 0, FALSE);
    UpdateWindow(window_);
    if (!demo_) PostMessageW(window_, InitReal, 0, 0);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (executing_ && workspaceClick(message, window_)) {
            continue;
        }
        if (!executing_ && message.message == WM_KEYDOWN && message.wParam == 'F' && GetKeyState(VK_CONTROL) < 0) {
            SetFocus(search_);
            SendMessageW(search_, EM_SETSEL, 0, -1);
            continue;
        }
        if (!executing_ && message.message == WM_KEYDOWN && message.wParam == VK_F5 && IsWindowEnabled(refresh_)) {
            command(RefreshCommits, BN_CLICKED, refresh_);
            continue;
        }
        if (!IsDialogMessageW(window_, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    DeleteObject(regular_);
    DeleteObject(bold_);
    DeleteObject(title_);
    DeleteObject(small_);
    DeleteObject(canvasBrush_);
    DeleteObject(paneBrush_);
    DeleteObject(fieldBrush_);
    DeleteObject(railBrush_);
    DeleteObject(toolbarBrush_);
    UnregisterClassW(WindowClass, instance_);
    return static_cast<int>(message.wParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    bool demo = false;
    std::wstring repo;
    int count = 0;
    if (LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int index = 1; index < count; ++index) {
            const std::wstring_view option(args[index]);
            if (option == L"--demo") demo = true;
            else if (option == L"--repo" && index + 1 < count) repo = args[++index];
        }
        LocalFree(args);
    }
    const HRESULT buffered = BufferedPaintInit();
    const int result = PreviewWindow(instance, demo, std::move(repo)).run(showCommand);
    if (SUCCEEDED(buffered)) {
        BufferedPaintUnInit();
    }
    return result;
}
