// SPDX-License-Identifier: Apache-2.0
#include "file_check_gpg.h"
#include "../common/command_line.h"
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <type_traits>
#include <vector>

namespace pulse {
namespace {

struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

std::filesystem::path FindGpg() {
    for (const bool git : {false, true}) {
        for (const auto view : {RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY}) {
            wchar_t folder[32768]{};
            DWORD bytes = sizeof(folder);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, git ? L"SOFTWARE\\GitForWindows" : L"SOFTWARE\\GnuPG",
                    git ? L"InstallPath" : L"Install Directory", RRF_RT_REG_SZ | view,
                    nullptr, folder, &bytes) != ERROR_SUCCESS) continue;
            auto path = std::filesystem::path(folder) / (git ? L"usr\\bin\\gpg.exe" : L"bin\\gpg.exe");
            std::error_code ec;
            if (path.is_absolute() && std::filesystem::is_regular_file(path, ec)) return path;
        }
    }
    return {};
}

bool RunGpg(const std::filesystem::path& exe, const std::wstring& file, const std::wstring& signature,
    bool sign, const std::atomic_bool& cancel, std::string& output) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle input{CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, &security, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    Handle error{CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
        OPEN_EXISTING, 0, nullptr)};
    Handle reader, writer;
    if (input.value == INVALID_HANDLE_VALUE || error.value == INVALID_HANDLE_VALUE ||
        !CreatePipe(&reader.value, &writer.value, &security, 0) ||
        !SetHandleInformation(reader.value, HANDLE_FLAG_INHERIT, 0)) return false;

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return false;
    std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
        attributes(list, DeleteProcThreadAttributeList);
    HANDLE inherited[]{input.value, error.value, writer.value};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inherited, sizeof(inherited), nullptr, nullptr)) return false;

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.value;
    startup.StartupInfo.hStdOutput = writer.value;
    startup.StartupInfo.hStdError = error.value;
    startup.lpAttributeList = list;
    std::wstring command = QuoteWindowsArgument(exe.native()) + L" --batch --no-tty";
    if (sign) {
        command += L" --armor --output - --detach-sign -- -";
    } else {
        command += L" --no-auto-key-retrieve --status-fd 1 --verify -- " + QuoteWindowsArgument(signature) + L" -";
    }
    PROCESS_INFORMATION process{};
    if (cancel || !CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, exe.parent_path().c_str(),
            &startup.StartupInfo, &process)) return false;
    Handle child{process.hProcess}, thread{process.hThread};
    // Keep the parent's writer open so an empty pipe is distinguishable from an I/O error.
    bool exited = false;
    while (!cancel) {
        DWORD available = 0;
        if (!PeekNamedPipe(reader.value, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available) {
            char buffer[8192];
            DWORD bytes = 0;
            if (!ReadFile(reader.value, buffer, std::min<DWORD>(available, sizeof(buffer)), &bytes, nullptr)
                || !bytes || output.size() + bytes > 1024 * 1024) break;
            output.append(buffer, bytes);
        } else if (exited) {
            DWORD code = 0;
            return GetExitCodeProcess(child.value, &code) && code == 0;
        } else {
            const DWORD wait = WaitForSingleObject(child.value, 30);
            if (wait == WAIT_FAILED) break;
            exited = wait == WAIT_OBJECT_0;
        }
    }
    TerminateProcess(child.value, ERROR_CANCELLED);
    WaitForSingleObject(child.value, 2000);
    return false;
}

} // namespace

std::wstring FileCheckVerificationResult(bool ok, std::string_view status, bool english) {
    bool good = false, missing = false, expired = false;
    std::wstring fingerprints;
    constexpr std::string_view marker = "[GNUPG:] ";
    while (!status.empty()) {
        const auto end = status.find('\n');
        auto line = status.substr(0, end);
        status.remove_prefix(end == status.npos ? status.size() : end + 1);
        if (!line.starts_with(marker)) continue;
        line.remove_prefix(marker.size());
        const auto split = line.find(' ');
        if (split == line.npos) continue;
        const auto tag = line.substr(0, split);
        if (tag == "BADSIG") return english ? L"Signature mismatch." : L"签名与文件不匹配。";
        if (tag == "NO_PUBKEY") missing = true;
        else if (tag == "EXPSIG" || tag == "EXPKEYSIG" || tag == "REVKEYSIG") expired = true;
        else if (tag == "ERRSIG") ok = false;
        else if (tag == "GOODSIG") good = true;
        if (tag != "VALIDSIG") continue;
        line.remove_prefix(split + 1);
        const auto fingerprint = line.substr(0, line.find(' '));
        if ((fingerprint.size() != 32 && fingerprint.size() != 40 && fingerprint.size() != 64) ||
            fingerprint.find_first_not_of("0123456789ABCDEFabcdef") != line.npos)
            ok = false;
        else {
            fingerprints += L"\r\n";
            fingerprints.append(fingerprint.begin(), fingerprint.end());
        }
    }
    if (missing) return english ? L"Missing public key." : L"缺少验签所需的公钥。";
    if (expired) return english ? L"Signature or key expired, or key revoked." : L"签名或密钥已过期，或密钥已吊销。";
    if (!ok || !good || fingerprints.empty())
        return english ? L"Could not verify the detached signature." : L"无法验证分离签名。";
    return (english ? L"Valid signature. Confirm the signing key fingerprint independently."
                    : L"签名有效。请另行核对签名密钥指纹，确认签名者身份。") + fingerprints;
}

std::wstring RunFileCheckGpg(const std::wstring& file, const std::wstring& signature,
    bool sign, bool english, const std::atomic_bool& cancel) {
    const auto cancelled = english ? L"Cancelled." : L"已取消。";
    const auto exists = english ? L"Signature file already exists." : L"签名文件已存在。";
    if (cancel) return cancelled;
    if (!std::filesystem::path(signature).is_absolute() || signature.find(L'\0') != std::wstring::npos ||
        file.find(L'\0') != std::wstring::npos)
        return english ? L"Invalid file path." : L"文件路径无效。";
    if (sign && GetFileAttributesW(signature.c_str()) != INVALID_FILE_ATTRIBUTES) return exists;
    const auto exe = FindGpg();
    if (exe.empty()) return english ? L"Install GnuPG or Git for Windows to use OpenPGP."
                                   : L"请安装 GnuPG 或 Git for Windows 以使用 OpenPGP。";
    std::string output;
    const bool ok = RunGpg(exe, file, signature, sign, cancel, output);
    if (cancel) return cancelled;
    if (!sign) return FileCheckVerificationResult(ok, output, english);
    if (!ok || !output.starts_with("-----BEGIN PGP SIGNATURE-----"))
        return english ? L"Signing failed. Check the file and your default GnuPG secret key."
                       : L"签名失败，请检查文件和 GnuPG 默认私钥。";

    Handle target{CreateFileW(signature.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (target.value == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_EXISTS) return exists;
    if (target.value != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        if (WriteFile(target.value, output.data(), static_cast<DWORD>(output.size()), &written, nullptr)
            && written == output.size() && FlushFileBuffers(target.value) && !cancel)
            return (english ? L"Signature saved to " : L"签名已保存至 ") + signature;
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(target.value, FileDispositionInfo, &disposition, sizeof(disposition));
    }
    if (cancel) return cancelled;
    return english ? L"Cannot save signature." : L"无法保存签名。";
}

} // namespace pulse
