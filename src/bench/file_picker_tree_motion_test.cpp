// SPDX-License-Identifier: Apache-2.0
#include "../common/localization.h"
#include "../common/windows_compat.h"
#include "../ui/animation_clock.h"
#include "../ui/file_picker_tree.h"
#include "../ui/ui_renderer.h"
#include "animation_snapshot.h"

#include <cstdio>
#include <filesystem>
#include <ole2.h>

namespace {

bool RunTreeMotion(const std::filesystem::path& fixture, const std::filesystem::path& output) {
    using namespace pulse::ui;
    const auto branch = fixture / L"branch";
    const auto child = branch / L"child";
    const auto following = fixture / L"following";
    std::filesystem::create_directories(child);
    std::filesystem::create_directory(following);
    std::filesystem::create_directories(output);
    SetEnvironmentVariableW(L"PULSE_TEST_HIDDEN_SHOT", L"1");
    const HWND window = CreateWindowExW(0, L"STATIC", L"Picker tree motion fixture", WS_POPUP,
        0, 0, 360, 360, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return false;
    bool passed = true;
    const auto check = [&](bool ok, const char* label) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
        passed &= ok;
    };
    {
        FilePickerTree tree;
        const auto listing = [&](bool animate) {
            const auto end = GetTickCount64() + 3000;
            MSG message{};
            do {
                if (PeekMessageW(&message, window, kPickerListingReady, kPickerListingReady, PM_REMOVE))
                    return tree.ApplyListing(message.wParam, animate);
                Sleep(1);
            } while (GetTickCount64() < end);
            return false;
        };
        tree.Initialize(window, {}, false, [&](const auto&) {
            PickerPlaces places;
            places.onedrive.push_back({L"Branch", branch.wstring(), L"\xE8B7"});
            places.onedrive.push_back({L"Following", following.wstring(), L"\xE8B7"});
            return places;
        });
        tree.Layout(D2D1::RectF(0, 0, 360, 360), 1.0f, false);
        const auto click = [&](float x, float y, bool animate = true) {
            tree.MouseDown(x, y, false);
            return tree.MouseUp(x, y, animate);
        };
        const auto picks = [](const std::optional<FilePickerTree::Target>& result, const std::filesystem::path& path) {
            return result && result->directory == path.wstring();
        };
        const auto tick = [&](uint64_t elapsed) { tree.Tick(AnimationTimeMs() + elapsed, true); };
        const auto settle = [&] { tick(static_cast<uint64_t>(BinaryTransition::kDisclosureMs)); };
        const auto toggle = [&](bool animate = true) { click(10, 15, animate); };
        check(listing(false) && listing(false) && picks(click(60, 48), following), "tree starts with the branch closed");

        toggle();
        check(!tree.Pending() && listing(true) && tree.Pending(), "lazy branch starts motion when its children arrive");
        tick(35);
        check(tree.Pending() && picks(click(60, 39), child) && picks(click(60, 58), following),
            "mid-expansion hit testing follows the clipped child and the moving sibling");

        Compositor compositor;
        if (compositor.Init(window, true)) {
            compositor.RecreateTextFormats(1.0f);
            MainRenderer renderer;
            renderer.SetCompositor(&compositor);
            fluent::Painter painter(&compositor);
            painter.SetScale(1.0f);
            const auto theme = MakeTheme(true, HexColor(0x0078D4));
            const auto paint = [&](const wchar_t* name) {
                auto* dc = compositor.Dc();
                dc->BeginDraw();
                dc->Clear(theme.surface_card);
                painter.BeginFrame(theme);
                tree.Draw(compositor, renderer, painter, theme, true, true, false, {}, AnimationTimeMs(), true);
                return SUCCEEDED(dc->EndDraw()) && WriteAnimationSnapshot(compositor, output / name);
            };
            check(paint(L"tree-expanding.png"), "draw the clipped tree at mid-expansion");
            settle();
            check(paint(L"tree-expanded.png"), "draw the settled expanded tree");
            toggle();
            tick(15);
            check(paint(L"tree-collapsing.png"), "draw the clipped tree at mid-collapse");
            renderer.SetCompositor(nullptr);
        } else {
            check(false, "initialize the tree renderer");
            settle();
            toggle();
            tick(15);
        }
        check(tree.Pending() && !click(60, 36) && picks(click(60, 58), following),
            "departing children are inactive and the following row tracks the current layout");
        settle();
        check(!tree.Pending() && picks(click(60, 48), following), "collapse settles and stops requesting frames");

        toggle();
        tree.Key(VK_RIGHT, true);
        check(picks(tree.Key(VK_RETURN, true), child), "keyboard can activate the child while it is appearing");
        Sleep(35);
        tree.Key(VK_LEFT, true);
        tree.Key(VK_LEFT, true);
        check(tree.Pending(), "keyboard reversal retains the partially open branch for collapse");
        settle();
        check(!tree.Pending() && picks(click(60, 48), following), "rapid keyboard reversal returns to the closed layout");

        toggle();
        tree.Tick(AnimationTimeMs(), false);
        check(!tree.Pending() && picks(click(60, 48), child), "disabling animation finishes the current branch immediately");
        toggle(false);
        check(!tree.Pending() && picks(click(60, 48), following), "reduced motion collapses immediately");
        toggle();
        tree.Stop();
        check(!tree.Pending() && picks(click(60, 48), child), "stopping the tree snaps the layout and cancels motion");
    }
    DestroyWindow(window);
    return passed;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("Usage: pulse_file_picker_tree_motion_test <snapshot directory>\n");
        return 2;
    }
    pulse::compat::EnableDpiAwareness();
    if (FAILED(OleInitialize(nullptr))) return 2;
    pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"en-US");
    const auto fixture = std::filesystem::temp_directory_path() /
        (L"Pulse-picker-tree-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    const bool passed = RunTreeMotion(fixture, argv[1]);
    std::error_code error;
    std::filesystem::remove_all(fixture, error);
    OleUninitialize();
    return passed ? 0 : 1;
}
