// SPDX-License-Identifier: Apache-2.0
#include "archive_compress_dialog.h"
#include "../common/file_name.h"
#include "../common/localization.h"
#include "../common/windows_compat.h"
#include "../ui/animation_clock.h"
#include "../ui/binary_transition.h"
#include "../ui/content_reveal_animation.h"
#include "../ui/dialog_keyboard.h"
#include "../ui/dialog_style.h"
#include "../ui/edit_frame_scheduler.h"
#include "../ui/edit_host.h"
#include "../ui/fluent_menu.h"
#include "../ui/typography.h"
#include "../ui/window_helpers.h"

#include <commctrl.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>

namespace pulse::app {
namespace {
using namespace ui;
using l10n::Pick;
using ops::ArchiveCompressionOptions;
using ops::ArchiveFormat;

constexpr wchar_t kWindowClass[] = L"PulseArchiveCompressDialog";
constexpr float kWidth = 574.0f;
constexpr float kTopPadding = 8.0f;
constexpr float kAdditionalRowGap = 6.0f;
constexpr float kBasicHeight = 368.0f + 4 * kAdditionalRowGap + kTopPadding;
constexpr float kExpandedHeight = 484.0f + 6 * kAdditionalRowGap + kTopPadding;
constexpr float kMinimumWidth = 480.0f;
constexpr float kMinimumHeight = 320.0f + kTopPadding;
constexpr UINT_PTR kFrameTimer = 2;
constexpr uint64_t kMiB = uint64_t{1} << 20;
constexpr unsigned kPasswordLimit = 256;
constexpr unsigned kZipAesPasswordLimit = 99;
constexpr auto kNonSolid = (std::numeric_limits<unsigned>::max)();

enum ControlId {
    kDestination = 100, kBrowse, kFormat, kLevel, kVolume, kPassword, kConfirmation, kEncrypt,
    kDetails, kMethod, kDictionary, kWord, kSolid, kThreads, kMemory, kClose, kControlEnd
};

enum Method : unsigned { kAutomatic, kLzma2, kLzma, kPpmd, kBzip2, kCopy, kDeflate, kDeflate64 };
constexpr std::array<std::wstring_view, 8> kMethodNames{
    L"", L"LZMA2", L"LZMA", L"PPMd", L"BZip2", L"Copy", L"Deflate", L"Deflate64"
};

std::wstring EnsureArchiveExtension(std::wstring value, ArchiveFormat format) {
    const auto name = path::FileNameOf(value);
    if (!path::IsValidFileName(name) || value.ends_with(L'\\') || value.ends_with(L'/')) return value;
    const std::wstring_view extension = format == ArchiveFormat::Zip ? L".zip" : L".7z";
    const auto dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot != 0) {
        const auto suffix = std::wstring_view(name).substr(dot);
        if (path::EqualInsensitive(suffix, extension)) return value;
        if (path::EqualInsensitive(suffix, L".zip") || path::EqualInsensitive(suffix, L".7z"))
            value.resize(value.size() - suffix.size());
    }
    value.append(extension);
    return value;
}

constexpr std::wstring_view TrimSpaces(std::wstring_view value) {
    const auto first = value.find_first_not_of(L" \t");
    if (first == std::wstring_view::npos) return {};
    return value.substr(first, value.find_last_not_of(L" \t") - first + 1);
}

constexpr std::optional<uint64_t> ParseVolume(std::wstring_view value) {
    value = TrimSpaces(value);
    if (value.empty()) return 0;
    uint64_t amount = 0;
    constexpr auto max = (std::numeric_limits<uint64_t>::max)();
    size_t pos = 0;
    while (pos < value.size() && value[pos] >= L'0' && value[pos] <= L'9') {
        const auto digit = static_cast<unsigned>(value[pos++] - L'0');
        if (amount > (max - digit) / 10) return {};
        amount = amount * 10 + digit;
    }
    if (!pos) return {};
    constexpr std::array<std::wstring_view, 5> suffixes{L"b", L"k", L"m", L"g", L"t"};
    auto suffix = TrimSpaces(value.substr(pos));
    unsigned exponent = 20;
    if (!suffix.empty()) {
        const auto lower = [](wchar_t c) { return c >= L'A' && c <= L'Z' ? c + (L'a' - L'A') : c; };
        if (lower(suffix[0]) == L'b' && suffix.size() != 1) return {};
        if (suffix.size() == 2 && lower(suffix[1]) == L'b') suffix = suffix.substr(0, 1);
        if (suffix.size() == 3 && lower(suffix[1]) == L'i' && lower(suffix[2]) == L'b')
            suffix = suffix.substr(0, 1);
        if (suffix.size() != 1) return {};
        const auto match = std::ranges::find(suffixes, lower(suffix[0]), [](auto unit) { return unit[0]; });
        if (match == suffixes.end()) return {};
        exponent = static_cast<unsigned>(match - suffixes.begin()) * 10;
    }
    if (!amount || amount > (max >> exponent)) return {};
    return amount << exponent;
}

static_assert(ParseVolume(L"") == 0 && ParseVolume(L" 2 GiB ") == (2 * kMiB << 10));
static_assert(ParseVolume(L"250") == 250 * kMiB && ParseVolume(L"1048576b") == kMiB);
static_assert(!ParseVolume(L"-1") && !ParseVolume(L"1 byte") && !ParseVolume(L"18446744073709551615m"));

std::wstring SizeInMiB(uint64_t bytes) {
    return std::to_wstring((bytes + kMiB - 1) / kMiB) + L" MiB";
}

struct Choice {
    unsigned value;
    std::wstring text;
};

struct Control {
    D2D1_RECT_F bounds{};
    BinaryTransition hover;
    HWND edit = nullptr;
    const wchar_t* label = L"";
    bool visible = true;
    bool enabled = true;
};

class ArchiveCompressWindow {
public:
    ArchiveCompressWindow(bool dark, COLORREF accent, const ArchiveCompressionOptions& options,
        const std::function<bool(HWND, std::wstring&)>& picker)
        : options_(options), picker_(picker), accent_(ChildEditColor(accent)), dark_(dark) {}

    ~ArchiveCompressWindow() {
        if (hwnd_) DestroyWindow(hwnd_);
        if (font_) DeleteObject(font_);
        if (edit_brush_) DeleteObject(edit_brush_);
    }

    bool Show(HWND owner, std::wstring& destination, ArchiveCompressionOptions& options) {
        const HWND anchor = owner ? owner : GetDesktopWindow();
        UpdateMonitor(MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST), compat::WindowDpi(anchor) / 96.0f);
        destination_ = destination;
        WNDCLASSEXW window_class{sizeof(window_class)};
        window_class.hInstance = GetModuleHandleW(nullptr);
        window_class.lpfnWndProc = WndProc;
        window_class.lpszClassName = kWindowClass;
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!GetClassInfoExW(window_class.hInstance, kWindowClass, &window_class) &&
            !RegisterClassExW(&window_class)) return false;
        if (!CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW, kWindowClass, Title(),
            WS_POPUP | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT, Pixels(width_), Pixels(Height()),
            owner, nullptr, window_class.hInstance, this)) return false;
        CenterOwnedWindow(hwnd_, owner, Pixels(width_), Pixels(Height()));
        ModalOwnerScope modal(owner);
        modal_owner_ = modal.DisabledOwner();
        ShowDialogWithFade(hwnd_);
        Layout();
        SetForegroundWindow(hwnd_);
        SetFocus(At(kDestination).edit);
        SelectDestinationName();

        MSG message{};
        while (!done_ && hwnd_ && GetModalMessage(message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (hwnd_) Complete(false);
        if (!accepted_) return false;
        destination = std::move(destination_);
        options = std::move(options_);
        return true;
    }

private:
    static const wchar_t* Title() { return Pick(L"创建压缩包", L"Create archive"); }
    static const wchar_t* ConfirmText() { return Pick(L"压缩", L"Compress"); }
    static const std::wstring& CancelText() { return l10n::Get(l10n::StringId::Cancel); }
    static std::wstring BrowseText() {
        auto text = l10n::Get(l10n::StringId::DupBrowse);
        if (!text.ends_with(L'…')) text += L'…';
        return text;
    }
    const wchar_t* EncryptLabel() const {
        return IsZip() ? Pick(L"使用 ZipCrypto（旧版兼容）", L"Use ZipCrypto (legacy compatibility)")
                       : Pick(L"加密文件名", L"Encrypt file names");
    }
    const wchar_t* DetailsLabel() const {
        if (AdvancedPage()) return Pick(L"基本设置", L"Basic settings");
        return expanded_ ? Pick(L"收起高级设置", L"Hide advanced settings")
                         : Pick(L"高级设置", L"Advanced settings");
    }
    const wchar_t* DetailsGlyph() const {
        return AdvancedPage() ? L"\xE72B" : expanded_ ? L"\xE70E" : L"\xE70D";
    }
    bool UsesPages() const { return work_height_ < kExpandedHeight; }
    bool AdvancedPage() const { return UsesPages() && expanded_; }
    float Height() const {
        return UsesPages() ? (std::min)(kBasicHeight, work_height_) :
            std::lerp(kBasicHeight, kExpandedHeight, disclosure_.value);
    }
    float FooterTop() const { return static_cast<float>(compositor_.Height()) - dialog_style::kFooterHeight * scale_; }
    float PageOpacity() const { return page_reveal_.pending ? page_reveal_.opacity : 1.0f; }
    D2D1_RECT_F DisclosureClip() const {
        const float top = At(kDetails).bounds.bottom;
        return D2D1::RectF(0, top, static_cast<float>(compositor_.Width()),
            (std::max)(top, FooterTop() - 23.0f * scale_));
    }
    int Pixels(float dip) const { return static_cast<int>(std::lround(dip * scale_)); }
    D2D1_RECT_F Rect(float x, float y, float width, float height) const {
        return DipRect(scale_, x, y, width, height);
    }
    Control& At(int id) { return controls_[id - kDestination]; }
    const Control& At(int id) const { return controls_[id - kDestination]; }
    bool IsZip() const { return options_.format == ArchiveFormat::Zip; }
    Method MethodIndex() const {
        const auto found = std::ranges::find(kMethodNames, options_.method);
        return found == kMethodNames.end() ? kAutomatic : static_cast<Method>(found - kMethodNames.begin());
    }
    Method EffectiveMethod() const {
        if (options_.level == 0) return kCopy;
        const auto method = MethodIndex();
        return method == kAutomatic ? (IsZip() ? kDeflate : kLzma2) : method;
    }
    bool UsesLzmaTuning() const { return EffectiveMethod() == kLzma || EffectiveMethod() == kLzma2; }
    static std::wstring EditText(HWND edit) {
        const auto length = GetWindowTextLengthW(edit);
        std::wstring result(static_cast<size_t>(length) + 1, L'\0');
        result.resize(GetWindowTextW(edit, result.data(), length + 1));
        return result;
    }
    void SetText(int id, const std::wstring& text) const { SetWindowTextW(At(id).edit, text.c_str()); }
    void SelectDestinationName() const {
        const auto edit = At(kDestination).edit;
        const auto value = EditText(edit);
        const auto filename = value.find_last_of(L"\\/") + 1;
        const auto dot = value.find_last_of(L'.');
        SendMessageW(edit, EM_SETSEL, filename, dot != std::wstring::npos && dot > filename ? dot : value.size());
    }
    auto Foreground() const { return ChildEditColor(ChildEditTextColor(dark_)); }
    auto Background() const { return ChildEditColor(ChildEditBackColor(dark_)); }

    unsigned ThreadsLimit() const {
        if (EffectiveMethod() == kCopy) return 0;
        if (IsZip()) return 128;
        if (EffectiveMethod() == kLzma) return 2;
        if (EffectiveMethod() == kPpmd) return 0;
        return EffectiveMethod() == kBzip2 ? 64 : 256;
    }
    void RefreshState() {
        At(kBrowse).enabled = static_cast<bool>(picker_);
        At(kEncrypt).enabled = GetWindowTextLengthW(At(kPassword).edit) > 0;
        At(kMethod).enabled = options_.level > 0;
        At(kDictionary).enabled = At(kWord).enabled = UsesLzmaTuning();
        At(kSolid).enabled = !IsZip() && EffectiveMethod() != kCopy;
        At(kThreads).enabled = ThreadsLimit() > 0;
        At(kMemory).enabled = At(kThreads).enabled;
        error_ = Validate();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void UpdateVisibility() {
        const HWND focused = GetFocus();
        for (int id = kDestination; id <= kMemory; ++id) {
            auto& control = At(id);
            control.visible = id < kDetails ? !AdvancedPage() : id == kDetails || expanded_;
            if (control.visible) continue;
            const bool was_focused = control.edit ? focused == control.edit : focused == hwnd_ && focus_ == id;
            if (was_focused) {
                focus_ = kDetails;
                SetFocus(hwnd_);
            }
        }
    }
    const wchar_t* Validate() const {
        const auto destination = EditText(At(kDestination).edit);
        if (!std::filesystem::path(destination).is_absolute() || destination.ends_with(L'\\') ||
            destination.ends_with(L'/') || !path::IsValidFileName(path::FileNameOf(destination)))
            return Pick(L"请输入压缩包的完整路径和有效文件名。", L"Enter a full path with a valid archive name.");
        if (!ParseVolume(EditText(At(kVolume).edit)))
            return Pick(L"请输入有效的分卷大小，例如 64M 或 2G。", L"Enter a valid volume size, such as 64M or 2G.");
        const auto password = EditText(At(kPassword).edit);
        if (std::ranges::any_of(password, [this](wchar_t ch) {
            return IsZip() ? ch < 32 || ch > 126 : ch == L'\r' || ch == L'\n' || ch == L'\0';
        })) return IsZip() ?
            Pick(L"ZIP 密码只能使用可打印的 ASCII 字符。", L"ZIP passwords can only contain printable ASCII characters.") :
            Pick(L"密码不能包含换行符或空字符。", L"Passwords cannot contain line breaks or null characters.");
        if (IsZip() && !options_.zip_legacy_encryption && password.size() > kZipAesPasswordLimit)
            return Pick(L"ZIP AES 密码最多 99 个字符。", L"ZIP AES passwords can contain up to 99 characters.");
        if (password != EditText(At(kConfirmation).edit))
            return Pick(L"两次输入的密码必须一致。", L"The two passwords must match.");
        return L"";
    }

    std::vector<Choice> Choices(int id) const {
        switch (id) {
        case kFormat: return {{0, L"ZIP"}, {1, L"7z"}};
        case kLevel: return {
            {0, Pick(L"仅存储", L"Store")}, {1, Pick(L"最快", L"Fastest")}, {3, Pick(L"快速", L"Fast")},
            {5, Pick(L"标准", L"Normal")}, {7, Pick(L"最大", L"Maximum")}, {9, Pick(L"极限", L"Ultra")}
        };
        default: break;
        }
        std::vector<Choice> choices{{0, Pick(L"自动", L"Automatic")}};
        switch (id) {
        case kMethod:
            if (IsZip()) {
                for (const auto method : {kDeflate, kDeflate64, kBzip2, kCopy})
                    choices.push_back({method, std::wstring(kMethodNames[method])});
            } else {
                for (const auto method : {kLzma2, kLzma, kPpmd, kBzip2, kCopy})
                    choices.push_back({method, std::wstring(kMethodNames[method])});
            }
            break;
        case kDictionary:
            for (unsigned mib : {1, 2, 4, 8, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024})
                choices.push_back({mib, SizeInMiB(mib * kMiB)});
            break;
        case kWord:
            for (unsigned size : {16, 24, 32, 48, 64, 96, 128, 192, 256, 273})
                choices.push_back({size, std::to_wstring(size)});
            break;
        case kSolid:
            choices.push_back({kNonSolid, Pick(L"非固实", L"Non-solid")});
            for (unsigned mib : {1, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384})
                choices.push_back({mib, SizeInMiB(mib * kMiB)});
            break;
        case kThreads: {
            const unsigned cap = (std::min)(ThreadsLimit(),
                (std::max)(options_.threads, static_cast<unsigned>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS))));
            for (unsigned count = 1; count <= cap; ++count) choices.push_back({count, std::to_wstring(count)});
            break;
        }
        case kMemory:
            for (unsigned percent : {10, 20, 30, 40, 50, 60, 70, 80, 90, 100})
                choices.push_back({percent, std::to_wstring(percent) + L"%"});
            break;
        }
        return choices;
    }
    unsigned Selected(int id) const {
        switch (id) {
        case kFormat: return IsZip() ? 0 : 1;
        case kLevel: return static_cast<unsigned>(options_.level);
        case kMethod: return MethodIndex();
        case kDictionary: return options_.dictionary_mib;
        case kWord: return options_.word_size;
        case kSolid: return options_.disable_solid ? kNonSolid : static_cast<unsigned>(options_.solid_bytes / kMiB);
        case kThreads: return options_.threads;
        case kMemory: return options_.memory_limit_percent;
        }
        return 0;
    }
    void CommitChoice(int id, unsigned value) {
        switch (id) {
        case kFormat: {
            const auto format = value == 0 ? ArchiveFormat::Zip : ArchiveFormat::SevenZip;
            if (format != options_.format) {
                options_.format = format;
                options_.method.clear();
                options_.dictionary_mib = options_.word_size = options_.threads = 0;
                SetText(kDestination, EnsureArchiveExtension(EditText(At(kDestination).edit), format));
            }
            break;
        }
        case kLevel: options_.level = static_cast<int>(value); break;
        case kMethod:
            options_.method = kMethodNames[value];
            options_.threads = (std::min)(options_.threads, ThreadsLimit());
            break;
        case kDictionary: options_.dictionary_mib = value; break;
        case kWord: options_.word_size = value; break;
        case kSolid:
            options_.disable_solid = value == kNonSolid;
            options_.solid_bytes = options_.disable_solid ? 0 : value * kMiB;
            break;
        case kThreads: options_.threads = value; break;
        case kMemory: options_.memory_limit_percent = value; break;
        }
        RefreshState();
    }

    std::wstring MemoryEstimate() const {
        if (IsZip() || !UsesLzmaTuning()) return {};
        const auto level = options_.level;
        const uint64_t dict = options_.dictionary_mib ? options_.dictionary_mib * kMiB :
            uint64_t{1} << (level <= 4 ? level * 2 + 16 : (std::min)(level, 8) + 20);
        const auto unpack = SizeInMiB(dict + 2 * kMiB);
        const auto threads = options_.threads;
        const unsigned per_encoder = level >= 5 && threads != 1 ? 2u : 1u;
        // Automatic or multi-block LZMA2 buffering depends on the source and available memory.
        if (EffectiveMethod() == kLzma2 && (!threads || threads >= 2 * per_encoder))
            return Pick(L"预计解压内存约 ", L"Estimated extraction memory: ~") + unpack;

        // LZMA match finder (hash table, chains/tree and input window), plus encoder buffers.
        auto hash_slots = std::bit_ceil(dict) / 2;
        if (hash_slots > (uint64_t{1} << 24)) hash_slots /= 2;
        hash_slots = (std::max)(hash_slots, uint64_t{level >= 5 ? 64u : 256u} << 10);
        const auto window = dict + (uint64_t{1} << 16) + (per_encoder - 1) * kMiB;
        const auto encoder = 4 * hash_slots + (level >= 5 ? 8 : 4) * dict +
            2 * kMiB + (per_encoder - 1) * 6 * kMiB + window + window / 2;
        return Pick(L"预计内存  压缩约 ", L"Estimated memory: ~") + SizeInMiB(encoder) +
            Pick(L"  ·  解压约 ", L" compression · ~") + unpack + Pick(L"", L" extraction");
    }

    void Complete(bool accepted) {
        if (done_) return;
        if (accepted) {
            RefreshState();
            if (*error_) return;
            destination_ = EnsureArchiveExtension(EditText(At(kDestination).edit), options_.format);
            options_.volume_bytes = *ParseVolume(EditText(At(kVolume).edit));
            options_.password = EditText(At(kPassword).edit);
            options_.encrypt_names = !IsZip() && !options_.password.empty() && options_.encrypt_names;
            options_.zip_legacy_encryption = IsZip() && !options_.password.empty() && options_.zip_legacy_encryption;
            if (!At(kDictionary).enabled) options_.dictionary_mib = options_.word_size = 0;
            if (!At(kSolid).enabled) { options_.solid_bytes = 0; options_.disable_solid = false; }
            if (!At(kThreads).enabled) options_.threads = options_.memory_limit_percent = 0;
            if (!At(kMethod).enabled) options_.method.clear();
        }
        accepted_ = accepted;
        done_ = true;
        CancelFrame();
        HideComposedDialog(hwnd_, modal_owner_);
        DestroyWindow(hwnd_);
    }

    void Layout() {
        if (!compositor_.Dc() || done_) return;
        UpdateVisibility();
        constexpr float margin = dialog_style::kMargin;
        constexpr float gap = 12.0f;
        constexpr float control_height = dialog_style::kControlHeight;
        const float width = width_ - 2 * margin;
        const float third = (width - 2 * gap) / 3;
        const float half = (width - gap) / 2;
        const bool tight = Height() < kBasicHeight;
        const float browse = (std::max)(80.0f, painter_.MeasureButtonWidth(BrowseText()) / scale_);
        const float details = (std::max)(148.0f, painter_.MeasureButtonWidth(DetailsLabel(), DetailsGlyph()) / scale_);
        const auto place = [&](int id, float x, float y, float w) {
            At(id).bounds = Rect(x, y, w, control_height);
        };
        const float path_y = (tight ? 65.0f : 70.0f) + kTopPadding;
        const float field_pitch = tight ? 51.0f : 55.0f + kAdditionalRowGap;
        const float format_y = path_y + field_pitch;
        const float password_y = format_y + field_pitch;
        const float encrypt_y = password_y + 34.0f + (tight ? 0.0f : kAdditionalRowGap);
        const float details_y = encrypt_y + control_height + kAdditionalRowGap;
        place(kDestination, margin, path_y, width - browse - dialog_style::kGap);
        place(kBrowse, width_ - margin - browse, path_y, browse);
        for (int id : {kFormat, kLevel, kVolume})
            place(id, margin + (id - kFormat) * (third + gap), format_y, third);
        place(kPassword, margin, password_y, half);
        place(kConfirmation, margin + half + gap, password_y, half);
        place(kEncrypt, margin, encrypt_y, tight ? width - details - gap : width);
        if (AdvancedPage()) place(kDetails, margin, 52, details);
        else if (tight) place(kDetails, width_ - margin - details, encrypt_y, details);
        else place(kDetails, margin, details_y, details);
        const float advanced_y = AdvancedPage() ? 111.0f : details_y + 58.0f + kAdditionalRowGap;
        const float advanced_pitch = 54.0f + kAdditionalRowGap;
        for (int id = kMethod; id <= kMemory; ++id)
            place(id, margin + ((id - kMethod) % 3) * (third + gap),
                advanced_y + ((id - kMethod) / 3) * advanced_pitch, third);
        LayoutChrome();
        for (const auto& control : controls_) if (control.edit) {
            if (!control.visible) {
                ShowWindow(control.edit, SW_HIDE);
                continue;
            }
            const auto& bounds = control.bounds;
            compositor_.SetEditOpacity(control.edit, PageOpacity());
            const int line_height = EditLineHeight(control.edit, font_, Pixels(control_height));
            SetWindowPos(control.edit, HWND_TOP, static_cast<int>(std::lround(bounds.left + 8 * scale_)),
                static_cast<int>(std::lround((bounds.top + bounds.bottom - line_height) / 2)),
                static_cast<int>(std::lround(bounds.right - bounds.left - 16 * scale_)), line_height,
                SWP_NOACTIVATE | SWP_SHOWWINDOW);
            PresentChildEdit(compositor_, compositor_.TextFormat(), Foreground(), Background(), control.edit);
        }
    }
    void LayoutChrome() {
        const float width = static_cast<float>(compositor_.Width());
        At(kClose).bounds = DialogCloseRect(width, scale_);
        LayoutDialogActions(painter_, scale_, width, static_cast<float>(compositor_.Height()) - 16.0f * scale_,
            ConfirmText(), CancelText(), primary_, cancel_);
    }
    void UpdateMonitor(HMONITOR monitor, float dpi_scale) {
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(monitor, &info)) return;
        monitor_ = monitor;
        work_ = info.rcWork;
        const auto width = static_cast<float>(work_.right - work_.left);
        const auto height = static_cast<float>(work_.bottom - work_.top);
        if (width <= 0 || height <= 0) return;
        const float old_scale = scale_;
        const bool used_pages = UsesPages();
        // Very small work areas use the largest scale at which a complete page fits.
        scale_ = (std::min)({dpi_scale, width / kMinimumWidth, height / kMinimumHeight});
        width_ = (std::min)(kWidth, width / scale_);
        work_height_ = height / scale_;
        if (used_pages != UsesPages()) {
            disclosure_.Tick(expanded_ && !UsesPages(), AnimationTimeMs(), false, BinaryTransition::kDisclosureMs);
            page_reveal_.Reset();
        }
        if (scale_ != old_scale && compositor_.Dc()) {
            compositor_.RecreateTextFormats(scale_);
            painter_.SetScale(scale_);
            RecreateFont();
        }
    }
    void FitToWorkArea(RECT bounds, bool disclosure_frame = false) {
        const int width = Pixels(width_), height = Pixels(Height());
        const int x = std::clamp(static_cast<int>(bounds.left), static_cast<int>(work_.left),
            (std::max)(static_cast<int>(work_.left), static_cast<int>(work_.right) - width));
        const int y = std::clamp(static_cast<int>(bounds.top), static_cast<int>(work_.top),
            (std::max)(static_cast<int>(work_.top), static_cast<int>(work_.bottom) - height));
        const bool same_size = width == static_cast<int>(compositor_.Width()) &&
            height == static_cast<int>(compositor_.Height());
        if (!same_size || x != bounds.left || y != bounds.top) {
            resizing_disclosure_ = disclosure_frame;
            SetWindowPos(hwnd_, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
            resizing_disclosure_ = false;
        }
        if (same_size && !disclosure_frame) Layout();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void RefreshMotion() {
        BOOL enabled = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
        motion_enabled_ = enabled && !IsHighContrast();
    }
    bool Animate() const { return motion_enabled_ && !done_ && IsWindowVisible(hwnd_); }
    void CancelFrame() {
        frame_.Cancel();
        if (hwnd_) KillTimer(hwnd_, kFrameTimer);
    }
    void TickHovers(uint64_t now, bool animate) {
        for (int id = kDestination; id < kControlEnd; ++id) {
            auto& control = At(id);
            control.hover.TickHover(control.visible && control.enabled && hover_ == id, now, animate);
        }
        primary_hover_.TickHover(!*error_ && hover_ == IDOK, now, animate);
        cancel_hover_.TickHover(hover_ == IDCANCEL, now, animate);
    }
    void TickFrame(bool animate) {
        const auto now = AnimationTimeMs();
        const float before = disclosure_.value;
        disclosure_.Tick(expanded_ && !UsesPages(), now, animate, BinaryTransition::kDisclosureMs);
        if (disclosure_.value != before) {
            RECT bounds{};
            GetWindowRect(hwnd_, &bounds);
            FitToWorkArea(bounds, true);
        }
        const float previous_opacity = PageOpacity();
        page_reveal_.Sample(now, animate);
        if (!AdvancedPage() && PageOpacity() != previous_opacity)
            for (const auto& control : controls_) if (control.edit)
                compositor_.SetEditOpacity(control.edit, PageOpacity());
        TickHovers(now, animate);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void ScheduleFrame() {
        const bool pending = disclosure_.Pending() || page_reveal_.pending || primary_hover_.Pending() ||
            cancel_hover_.Pending() || std::ranges::any_of(controls_, [](const Control& control) {
                return control.hover.Pending();
            });
        if (!pending || !Animate()) CancelFrame();
        else if (frame_.Request(hwnd_)) KillTimer(hwnd_, kFrameTimer);
        else if (!SetTimer(hwnd_, kFrameTimer, USER_TIMER_MINIMUM, nullptr)) TickFrame(false);
    }
    void SetHover(int hit) {
        if (hover_ == hit) return;
        hover_ = hit;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void Choose(int id) {
        auto choices = Choices(id);
        const auto selected = Selected(id);
        std::vector<FluentMenuItem> items;
        for (size_t i = 0; i < choices.size(); ++i) {
            auto& item = items.emplace_back();
            item.command = static_cast<int>(i) + 1;
            item.text = std::move(choices[i].text);
            item.checked = choices[i].value == selected;
        }
        const auto bounds = At(id).bounds;
        RECT anchor{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top),
            static_cast<LONG>(bounds.right), static_cast<LONG>(bounds.bottom)};
        MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
        FluentMenu menu;
        if (!menu.Create(hwnd_, &compositor_, scale_)) return;
        menu.SetTheme(dark_, accent_);
        const int command = menu.TrackDropdown(anchor, std::move(items));
        if (command > 0 && hwnd_) CommitChoice(id, choices[static_cast<size_t>(command - 1)].value);
    }
    void Invoke(int id) {
        if (id == IDOK) { Complete(true); return; }
        if (id == IDCANCEL || id == kClose) { Complete(false); return; }
        if (id < kDestination || id >= kControlEnd || !At(id).enabled || !At(id).visible) return;
        if (id == kEncrypt) {
            bool& checked = IsZip() ? options_.zip_legacy_encryption : options_.encrypt_names;
            checked = !checked;
            RefreshState();
        } else if (id == kDetails) {
            expanded_ = !expanded_;
            if (UsesPages()) {
                page_reveal_.Reset();
                page_reveal_.Tick(true, AnimationTimeMs(), Animate());
            }
            Layout();
            RefreshState();
            TickFrame(Animate());
        } else if (id == kBrowse) {
            auto path = EnsureArchiveExtension(EditText(At(kDestination).edit), options_.format);
            if (picker_(hwnd_, path) && hwnd_) {
                SetText(kDestination, EnsureArchiveExtension(std::move(path), options_.format));
                SelectDestinationName();
            }
            if (hwnd_) SetFocus(At(kDestination).edit);
        } else if (!At(id).edit) {
            Choose(id);
        }
    }
    void MoveFocus(bool backwards) {
        std::vector<DialogFocusTarget> targets;
        for (int id = kDestination; id < kClose; ++id)
            if (At(id).enabled && At(id).visible &&
                (id < kMethod || UsesPages() || At(id).bounds.top < DisclosureClip().bottom))
                targets.push_back({id, At(id).edit});
        targets.push_back({IDCANCEL});
        if (!*error_) targets.push_back({IDOK});
        targets.push_back({kClose});
        MoveDialogFocus(hwnd_, focus_, targets, backwards);
    }
    int Hit(float x, float y) const {
        if (ContainsRect(primary_, x, y)) return *error_ ? 0 : IDOK;
        if (ContainsRect(cancel_, x, y)) return IDCANCEL;
        for (int id = kDestination; id < kControlEnd; ++id)
            if (At(id).visible && At(id).enabled && ContainsRect(At(id).bounds, x, y) &&
                (id < kMethod || id == kClose || UsesPages() || ContainsRect(DisclosureClip(), x, y))) return id;
        return 0;
    }
    fluent::ControlState State(int id) const {
        fluent::ControlState state{};
        state.hovered = hover_ == id;
        state.pressed = pressed_ == id && hover_ == id;
        state.keyboard_focus = GetFocus() == hwnd_ && focus_ == id;
        if (id >= kDestination && id < kControlEnd) {
            state.enabled = At(id).enabled;
            state.focused = At(id).edit && GetFocus() == At(id).edit;
            state.hover_progress = At(id).hover.value;
        } else {
            state.hover_progress = id == IDOK ? primary_hover_.value : cancel_hover_.value;
        }
        return state;
    }
    void Render() {
        if (compositor_.NeedsRecovery()) {
            if (!compositor_.Recover()) return;
            compositor_.RecreateTextFormats(scale_);
            painter_.SetCompositor(&compositor_);
            painter_.SetScale(scale_);
            Layout();
        }
        if (!compositor_.Dc()) return;
        TickHovers(AnimationTimeMs(), Animate());
        const bool high_contrast = IsHighContrast();
        const auto theme = high_contrast ? MakeHighContrastTheme() : MakeTheme(dark_, accent_);
        BeginSurface(compositor_, painter_, theme, dark_, high_contrast, backdrop_, scale_);
        DrawDialogHeader(compositor_, painter_, theme, scale_, Title(), L"\xE8B7", State(kClose));
        const auto footer = FooterTop();
        const auto label_height = (Height() < kBasicHeight ? 18.0f : 23.0f) * scale_;
        DrawDialogFooter(compositor_, painter_, theme, footer);
        const auto draw_control = [&](int id) {
            const auto& control = At(id);
            const auto state = State(id);
            const auto bounds = control.bounds;
            if (*control.label) {
                painter_.DrawText(control.label,
                    D2D1::RectF(bounds.left, bounds.top - label_height, bounds.right, bounds.top - 2 * scale_),
                    compositor_.TextFormat(), state.enabled ? theme.text : theme.text_disabled);
            }
            if (control.edit) {
                painter_.DrawTextFieldFrame(bounds, state, true);
                if (state.enabled && !state.focused && state.hover_progress > 0.0f) {
                    auto stroke = high_contrast ? theme.text : theme.stroke_input_bottom;
                    stroke.a *= state.hover_progress;
                    painter_.StrokeRoundedRect(bounds, theme.radius_control * scale_, stroke);
                }
            } else if (id == kEncrypt) {
                auto check = state;
                check.checked = check.enabled && (IsZip() ? options_.zip_legacy_encryption : options_.encrypt_names);
                painter_.DrawCheckBox(bounds, EncryptLabel(), check);
            } else if (id == kBrowse) {
                const auto text = BrowseText();
                painter_.DrawButton({bounds, text, {}, fluent::ButtonKind::Standard, state});
            } else if (id == kDetails) {
                painter_.DrawButton({bounds, DetailsLabel(), DetailsGlyph(), fluent::ButtonKind::Transparent, state});
            } else {
                const auto choices = Choices(id);
                const auto selected = std::ranges::find(choices, Selected(id), &Choice::value);
                const auto& text = state.enabled && selected != choices.end() ? selected->text : choices.front().text;
                auto button = fluent::ButtonSpec{bounds, text, {}, fluent::ButtonKind::Toggle, state};
                button.drop_down = true;
                painter_.DrawButton(button);
            }
        };
        auto* dc = compositor_.Dc();
        const auto draw_layer = [&](D2D1_RECT_F clip, float opacity, auto draw) {
            if (opacity <= 0.0f || clip.bottom <= clip.top) return;
            dc->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
            if (opacity < 1.0f) dc->PushLayer(D2D1::LayerParameters1(clip, nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity), nullptr);
            draw();
            if (opacity < 1.0f) dc->PopLayer();
            dc->PopAxisAlignedClip();
        };
        if (UsesPages()) {
            draw_layer(D2D1::RectF(0, dialog_style::kTitleHeight * scale_,
                static_cast<float>(compositor_.Width()), footer), PageOpacity(), [&] {
                for (int id = kDestination; id < kClose; ++id) if (At(id).visible) draw_control(id);
            });
        } else {
            for (int id = kDestination; id <= kDetails; ++id) draw_control(id);
            draw_layer(DisclosureClip(), disclosure_.value, [&] {
                for (int id = kMethod; id <= kMemory; ++id) draw_control(id);
            });
        }
        const float detail_opacity = UsesPages() ? (AdvancedPage() ? PageOpacity() : 0.0f) : disclosure_.value;
        const auto status = *error_ ? std::wstring(error_) : detail_opacity > 0.0f ? MemoryEstimate() : std::wstring{};
        if (!status.empty()) {
            auto color = *error_ ? theme.danger : theme.text_secondary;
            if (!*error_) color.a *= detail_opacity;
            painter_.DrawText(status, Rect(20, footer / scale_ - 23, width_ - 40, 21),
                compositor_.SmallFormat(), color);
        }
        painter_.DrawButton({cancel_, CancelText(), {}, fluent::ButtonKind::Standard, State(IDCANCEL)});
        auto primary = State(IDOK);
        primary.enabled = !*error_;
        painter_.DrawButton({primary_, ConfirmText(), {}, fluent::ButtonKind::Primary, primary});
        EndSurface(compositor_);
        ScheduleFrame();
    }

    bool CreateEdit(int id, const std::wstring& initial, size_t limit, bool password = false,
        const wchar_t* cue = nullptr) {
        auto edit = CreateChildEdit(hwnd_, initial.c_str(), password ? ES_PASSWORD : 0);
        if (!edit) return false;
        At(id).edit = edit;
        SetWindowLongPtrW(edit, GWLP_ID, id);
        SetWindowTheme(edit, L"", L"");
        SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SendMessageW(edit, EM_SETLIMITTEXT, limit, 0);
        SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
        if (password) SendMessageW(edit, EM_SETPASSWORDCHAR, L'\x25CF', 0);
        if (cue) SendMessageW(edit, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(cue));
        return SetWindowSubclass(edit, EditProc, 1, reinterpret_cast<DWORD_PTR>(this)) != FALSE;
    }
    void RecreateFont() {
        const auto next = typography::CreateEditFont(scale_);
        if (!next) return;
        for (const auto& control : controls_) if (control.edit)
            SendMessageW(control.edit, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        if (font_) DeleteObject(font_);
        font_ = next;
    }
    bool Init() {
        if (!compositor_.Init(hwnd_)) return false;
        RefreshMotion();
        compositor_.RecreateTextFormats(scale_);
        painter_.SetCompositor(&compositor_);
        painter_.SetScale(scale_);
        backdrop_ = ApplyBackdrop(hwnd_, dark_);
        RecreateFont();
        edit_brush_ = CreateSolidBrush(ChildEditBackColor(dark_));
        At(kDestination).label = Pick(L"压缩包路径", L"Archive path");
        At(kFormat).label = Pick(L"压缩格式", L"Format");
        At(kLevel).label = Pick(L"压缩级别", L"Compression level");
        At(kVolume).label = Pick(L"分卷大小", L"Volume size");
        At(kPassword).label = Pick(L"密码（可选）", L"Password (optional)");
        At(kConfirmation).label = Pick(L"确认密码", L"Confirm password");
        At(kMethod).label = Pick(L"压缩方法", L"Compression method");
        At(kDictionary).label = Pick(L"字典大小", L"Dictionary size");
        At(kWord).label = Pick(L"单词大小", L"Word size");
        At(kSolid).label = Pick(L"固实块大小", L"Solid block size");
        At(kThreads).label = Pick(L"线程数", L"Threads");
        At(kMemory).label = Pick(L"内存上限", L"Memory limit");
        const auto volume = options_.volume_bytes ? std::to_wstring(options_.volume_bytes) + L"b" : L"";
        if (!CreateEdit(kDestination, destination_, 32767) ||
            !CreateEdit(kVolume, volume, 32, false, Pick(L"留空不分卷", L"No split when blank")) ||
            !CreateEdit(kPassword, options_.password, kPasswordLimit, true) ||
            !CreateEdit(kConfirmation, options_.password, kPasswordLimit, true)) return false;
        RefreshState();
        Layout();
        return true;
    }
    static LRESULT CALLBACK EditProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR, DWORD_PTR reference) {
        auto& self = *reinterpret_cast<ArchiveCompressWindow*>(reference);
        const auto id = static_cast<int>(GetWindowLongPtrW(edit, GWLP_ID));
        if (message == WM_MOUSEMOVE) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, edit, 0};
            TrackMouseEvent(&track);
            self.SetHover(id);
        } else if (message == WM_MOUSELEAVE && self.hover_ == id) {
            self.SetHover(0);
        }
        TrackDialogEditComposition(edit, message);
        if (!DialogEditComposing(edit)) {
            if (message == WM_KEYDOWN) {
                if (wparam == VK_RETURN || wparam == VK_ESCAPE) {
                    self.Complete(wparam == VK_RETURN);
                    return 0;
                }
                if (wparam == VK_TAB) { self.MoveFocus(GetKeyState(VK_SHIFT) < 0); return 0; }
            }
            if (message == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_TAB)) return 0;
        }
        LRESULT result = 0;
        if (HandleChildEditMessage(self.compositor_, self.compositor_.TextFormat(), self.Foreground(),
            self.Background(), ChildEditBackBrush(self.edit_brush_), edit, message, wparam, lparam, result))
            return result;
        return DefPresentedChildEditProc(self.compositor_, self.compositor_.TextFormat(),
            self.Foreground(), self.Background(), edit, message, wparam, lparam);
    }
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<ArchiveCompressWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<ArchiveCompressWindow*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return self ? self->Handle(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
    }
    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == EditMotionFrameMessage()) {
            if (frame_.Consume(hwnd_, wparam)) TickFrame(Animate());
            return 0;
        }
        switch (message) {
        case WM_CREATE: return Init() ? 0 : -1;
        case WM_NCCALCSIZE: return 0;
        case WM_NCHITTEST:
            return BorderlessHitTest(hwnd_, lparam, dialog_style::kTitleHeight * scale_, At(kClose).bounds);
        case WM_SIZE:
            if (compositor_.Dc()) {
                compositor_.Resize(LOWORD(lparam), HIWORD(lparam));
                if (resizing_disclosure_) LayoutChrome();
                else Layout();
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_DPICHANGED: {
            const auto& bounds = *reinterpret_cast<const RECT*>(lparam);
            UpdateMonitor(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), HIWORD(wparam) / 96.0f);
            FitToWorkArea(bounds);
            return 0;
        }
        case WM_MOVE:
        case WM_DISPLAYCHANGE: {
            const auto monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
            compositor_.UpdateTextRenderingParams(monitor);
            if (IsWindowVisible(hwnd_) && !done_ && (monitor != monitor_ || message == WM_DISPLAYCHANGE)) {
                RECT bounds{};
                GetWindowRect(hwnd_, &bounds);
                UpdateMonitor(monitor, compat::WindowDpi(hwnd_) / 96.0f);
                FitToWorkArea(bounds);
            }
            return 0;
        }
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
            RefreshMotion();
            if (message == WM_SETTINGCHANGE && wparam == SPI_SETWORKAREA && !done_) {
                RECT bounds{};
                GetWindowRect(hwnd_, &bounds);
                UpdateMonitor(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), compat::WindowDpi(hwnd_) / 96.0f);
                FitToWorkArea(bounds);
            }
            backdrop_ = ApplyBackdrop(hwnd_, dark_);
            if (edit_brush_) DeleteObject(edit_brush_);
            edit_brush_ = CreateSolidBrush(ChildEditBackColor(dark_));
            for (const auto& control : controls_) if (control.edit) {
                SynchronizeChildEditBackend(compositor_, control.edit);
                InvalidateRect(control.edit, nullptr, TRUE);
            }
            TickFrame(Animate());
            return 0;
        case WM_SHOWWINDOW:
            if (!wparam) { CancelFrame(); hover_ = 0; }
            else if (!done_ && compositor_.Dc()) TickFrame(false);
            break;
        case WM_TIMER:
            if (wparam == kFrameTimer) {
                KillTimer(hwnd_, kFrameTimer);
                TickFrame(Animate());
                return 0;
            }
            break;
        case WM_CTLCOLOREDIT:
            SetBkColor(reinterpret_cast<HDC>(wparam), ChildEditBackColor(dark_));
            SetTextColor(reinterpret_cast<HDC>(wparam), ChildEditTextColor(dark_));
            return reinterpret_cast<LRESULT>(ChildEditBackBrush(edit_brush_));
        case WM_COMMAND:
            if (!lparam) Invoke(LOWORD(wparam));
            else if (HIWORD(wparam) == EN_CHANGE && At(kConfirmation).edit) RefreshState();
            else if (HIWORD(wparam) == EN_SETFOCUS || HIWORD(wparam) == EN_KILLFOCUS)
                InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_KEYDOWN:
            if (wparam == VK_TAB) MoveFocus(GetKeyState(VK_SHIFT) < 0);
            else if (wparam == VK_ESCAPE) Complete(false);
            else if ((wparam == VK_RETURN || wparam == VK_SPACE) && !(lparam & (1L << 30)))
                Invoke(focus_ ? focus_ : IDOK);
            else if ((wparam == VK_UP || wparam == VK_DOWN) && focus_ >= kFormat &&
                focus_ <= kMemory && focus_ != kEncrypt && focus_ != kDetails && !At(focus_).edit)
                Invoke(focus_);
            return 0;
        case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
        case WM_MOUSEMOVE: {
            const int hit = Hit(static_cast<float>(GET_X_LPARAM(lparam)), static_cast<float>(GET_Y_LPARAM(lparam)));
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&track);
            SetHover(hit);
            return 0;
        }
        case WM_MOUSELEAVE:
            SetHover(0);
            return 0;
        case WM_LBUTTONDOWN: {
            SetHover(Hit(static_cast<float>(GET_X_LPARAM(lparam)), static_cast<float>(GET_Y_LPARAM(lparam))));
            if (!hover_) return 0;
            focus_ = hover_;
            const HWND edit = hover_ >= kDestination ? At(hover_).edit : nullptr;
            SetFocus(edit ? edit : hwnd_);
            if (!edit) { pressed_ = hover_; SetCapture(hwnd_); }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            const int pressed = pressed_;
            pressed_ = 0;
            if (GetCapture() == hwnd_) ReleaseCapture();
            const int hit = Hit(static_cast<float>(GET_X_LPARAM(lparam)), static_cast<float>(GET_Y_LPARAM(lparam)));
            SetHover(hit);
            if (pressed && pressed == hit) Invoke(pressed);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
            pressed_ = 0;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_CLOSE: Complete(false); return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(hwnd_, &paint);
            Render();
            EndPaint(hwnd_, &paint);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_NCDESTROY: {
            CancelFrame();
            const auto hwnd = hwnd_;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        }
        return DefWindowProcW(hwnd_, message, wparam, lparam);
    }

    HWND hwnd_ = nullptr, modal_owner_ = nullptr;
    HMONITOR monitor_ = nullptr;
    RECT work_{};
    Compositor compositor_;
    fluent::Painter painter_;
    EditFrameScheduler frame_;
    BinaryTransition disclosure_, primary_hover_, cancel_hover_;
    ContentRevealAnimation page_reveal_;
    std::array<Control, kControlEnd - kDestination> controls_{};
    ArchiveCompressionOptions options_;
    const std::function<bool(HWND, std::wstring&)>& picker_;
    std::wstring destination_;
    D2D1_COLOR_F accent_{};
    D2D1_RECT_F primary_{}, cancel_{};
    HFONT font_ = nullptr;
    HBRUSH edit_brush_ = nullptr;
    const wchar_t* error_ = L"";
    float scale_ = 1.0f, width_ = kWidth, work_height_ = kExpandedHeight;
    int hover_ = 0, pressed_ = 0, focus_ = 0;
    bool dark_ = false, backdrop_ = false, expanded_ = false, done_ = false, accepted_ = false;
    bool motion_enabled_ = false, resizing_disclosure_ = false;
};
} // namespace

bool ShowArchiveCompressDialog(HWND owner, bool dark, COLORREF accent, std::wstring& destination,
    ArchiveCompressionOptions& options, const std::function<bool(HWND, std::wstring&)>& pick_destination) {
    return ArchiveCompressWindow(dark, accent, options, pick_destination).Show(owner, destination, options);
}
} // namespace pulse::app
