// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ui/file_operation_dialog.h"
#include "../common/localization.h"
#include "../common/windows_compat.h"
#include <filesystem>
#include <cstdio>
#include <algorithm>

namespace {
using namespace pulse;
using Choice = ui::LockedItemChoice;
enum class Action { Default, Retry, EndAndRetry, Stale, Escape, Close, Refused };
struct Case { Action action; int dpi; bool dark; bool narrow = false; };

int failures = 0;
Case current{};
bool plain, many, valid, captured;
std::filesystem::path output;

void Check(bool ok, const char* label) {
    if (!ok) {
        std::printf("[FAIL] %ls %s\n", output.filename().c_str(), label);
        ++failures;
    }
}

BOOL CALLBACK FindDialog(HWND hwnd, LPARAM parameter) {
    wchar_t name[80]{};
    GetClassNameW(hwnd, name, ARRAYSIZE(name));
    if (std::wstring(name) != L"PulseConfirmWindow") return TRUE;
    *reinterpret_cast<HWND*>(parameter) = hwnd;
    return FALSE;
}
void CALLBACK DriveDialog(HWND, UINT, UINT_PTR timer, DWORD) {
    HWND dialog = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), FindDialog, reinterpret_cast<LPARAM>(&dialog));
    if (!dialog) return;
    KillTimer(nullptr, timer);
    if (current.action == Action::Refused) {
        Check(false, "unexpected retry prompt");
        SendMessageW(dialog, WM_CLOSE, 0, 0);
        return;
    }
    RECT rect{};
    GetWindowRect(dialog, &rect);
    const int dpi = current.dpi;
    SendMessageW(dialog, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&rect));
    if (current.narrow) SetWindowPos(dialog, nullptr, 0, 0, 280 * dpi / 96, 480 * dpi / 96,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    UpdateWindow(dialog);
    ui::ConfirmDialogInspection info;
    const auto inspect = [&] {
        return SendMessageW(dialog, ui::kConfirmInspectMessage, 0, reinterpret_cast<LPARAM>(&info)) != 0;
    };
    if (plain) {
        Check(inspect() && info.row_count == 1 && info.alternate.right <= info.alternate.left &&
            info.content.bottom <= std::min(info.primary.top, info.cancel.top),
            "plain retry must show one bounded path without an end-process option");
    }
    if (many) {
        Check(inspect(), "inspect owner list");
        const float before = info.scroll;
        SendMessageW(dialog, WM_KEYDOWN, VK_END, 0);
        Check(inspect() && info.row_count == 12 && info.scroll > before && info.scroll == info.max_scroll &&
            info.content.bottom <= std::min(info.primary.top, info.cancel.top), "all twelve owners remain reachable");
    }
    captured = SendMessageW(dialog, ui::kConfirmSnapshotMessage, 0, reinterpret_cast<LPARAM>(output.c_str())) != 0;
    switch (current.action) {
    case Action::Escape: SendMessageW(dialog, WM_KEYDOWN, VK_ESCAPE, 0); break;
    case Action::Close: SendMessageW(dialog, WM_CLOSE, 0, 0); break;
    case Action::Stale: valid = false; SendMessageW(dialog, WM_TIMER, 1, 0); break;
    default:
        if (current.action != Action::Default) SendMessageW(dialog, WM_KEYDOWN, VK_TAB, 0);
        if (current.action == Action::EndAndRetry) SendMessageW(dialog, WM_KEYDOWN, VK_TAB, 0);
        SendMessageW(dialog, WM_KEYDOWN, VK_RETURN, 0);
    }
}
}

int wmain(int argc, wchar_t** argv) {
    using namespace pulse;
    compat::EnableDpiAwareness();
    OleInitialize(nullptr);
    const std::wstring_view mode = argc > 1 ? argv[1] : L"";
    const bool rename = mode == L"--rename";
    const bool transfer = mode == L"--transfer-no-owners";
    const int path_arg = rename || transfer ? 2 : 1;
    const std::filesystem::path directory = argc > path_arg ? argv[path_arg] : L"bench_data";
    std::filesystem::create_directories(directory);
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    ui::LockedItemDialogText text;
    using I = l10n::StringId;
    text.title = l10n::Get(I::LockedItemTitle); text.message = l10n::Get(I::LockedItemMessage);
    text.close_hint = l10n::Get(I::LockedItemCloseHint); text.end_hint = l10n::Get(I::LockedItemEndHint);
    text.retry = l10n::Get(I::LockedItemRetry); text.end_retry = l10n::Get(I::LockedItemEndRetry);
    text.cancel = l10n::Get(I::Cancel);
    ops::OpStatus status;
    auto run = [&](Case test, const std::wstring& name, bool initially_valid = true) {
        current = test;
        valid = initially_valid;
        captured = false;
        plain = status.lock_owners.empty();
        many = status.lock_owners.size() > 1;
        output = directory / (name + L".png");
        const auto timer = SetTimer(nullptr, 0, 250, DriveDialog);
        if (!timer) { Check(false, "start input timer"); return; }
        const auto active = [] { return valid; };
        const auto accent = D2D1::ColorF(0x0078D4);
        const auto result = rename
            ? (ui::ShowRenameLockedDialog(nullptr, status, test.dark, accent, active) ? Choice::Retry : Choice::Cancel)
            : ui::ShowLockedItemDialog(nullptr, status, text, test.dark, accent, active);
        KillTimer(nullptr, timer);
        const auto expected = test.action == Action::Retry ? Choice::Retry :
            test.action == Action::EndAndRetry ? Choice::EndAndRetry : Choice::Cancel;
        Check(captured == (test.action != Action::Refused), "dialog visibility or capture");
        Check(result == expected, "unexpected action");
    };
    if (rename) {
        status.type = ops::OpType::Rename;
        status.failed_path = L"E:\\fixture\\" + std::wstring(80, L'长') + L"file.txt";
        constexpr Case cases[] = {
            {Action::Default, 96, false}, {Action::Retry, 144, true}, {Action::Escape, 144, false},
            {Action::Close, 96, true}, {Action::Stale, 96, false},
        };
        for (const auto* language : {L"zh-CN", L"en-US"}) {
            l10n::Initialize(GetModuleHandleW(nullptr), language);
            for (auto test : cases)
                run(test, std::wstring(language) + (test.dark ? L"-dark-" : L"-light-") +
                    std::to_wstring(test.dpi) + L"-" + std::to_wstring(static_cast<int>(test.action)));
        }
    } else if (transfer) {
        using Type = ops::OpType;
        status.phase = ops::OpPhase::Failed;
        status.task_id = 1;
        status.lock_retry_available = true;
        status.failed_path = L"C:\\fixture\\长名称的正在占用的项目文件.txt";
        constexpr Case refuse{Action::Refused, 96, false};
        for (const auto type : {Type::Copy, Type::Move, Type::RecycleDelete, Type::RealDelete}) {
            status.type = type;
            const bool dark = type == Type::Move || type == Type::RealDelete;
            const auto name = L"plain-retry-" + std::to_wstring(static_cast<int>(type));
            run({Action::Retry, dark ? 144 : 96, dark, dark}, name);
            status.lock_retry_available = false;
            run(refuse, name + L"-unavailable");
            status.lock_retry_available = true;
            run(refuse, name + L"-stale", false);
        }
        status.type = Type::CreateFolder;
        run(refuse, L"unsupported");
    } else {
        status.locked_path = L"C:\\fixture\\长名称的正在占用的项目文件.txt";
        ops::LockOwner owner;
        owner.pid = 4242; owner.app_name = L"Fixture 文本编辑器";
        owner.image_path = L"C:\\fixture\\TextEditor.exe"; owner.can_terminate = true;
        status.lock_owners.push_back(owner);
        constexpr Case cases[] = {
            {Action::Default, 96, false}, {Action::EndAndRetry, 96, true},
            {Action::Retry, 120, false, true}, {Action::Stale, 120, true},
            {Action::EndAndRetry, 144, false}, {Action::Default, 144, true},
            {Action::Stale, 96, false}, {Action::Retry, 144, true, true},
        };
        for (auto test : cases)
            run(test, L"locked_prompt_" + std::to_wstring(test.dpi) +
                (test.dark ? L"_dark_" : L"_light_") + std::to_wstring(static_cast<int>(test.action)));
        status.lock_owners.front().can_terminate = false;
        run({Action::Retry, 96, false}, L"locked_protected_retry");

        status.lock_owners.clear();
        for (DWORD index = 0; index < 12; ++index) {
            auto process = owner;
            process.pid = 4242 + index;
            process.app_name = L"Owner " + std::to_wstring(index + 1);
            process.image_path = L"C:\\fixture\\" + std::wstring(80, L'长') + L"\\Editor" + std::to_wstring(index + 1) + L".exe";
            status.lock_owners.push_back(std::move(process));
        }
        run({Action::Close, 144, true, true}, L"locked_many_close");
        run({Action::Escape, 144, true, true}, L"locked_many_escape");
    }
    std::printf("[%s] %s lock dialog choices and layout\n", failures ? "FAIL" : "PASS",
        rename ? "rename" : transfer ? "ownerless" : "owner and protected process");
    OleUninitialize();
    return failures ? 1 : 0;
}
