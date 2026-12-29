// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../app/file_check_hash.h"
#include "../app/file_check_gpg.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    namespace fs = std::filesystem;
    using namespace pulse;
    const auto root = fs::path(L"bench_data") / (L"hash_test_" + std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directories(root)) return 1;
    const auto input = root / L"样 本.txt";
    const auto sidecar = root / L"file.sha265";
    std::atomic_bool cancel = false;
    int failures = 0;
    const auto check = [&](bool pass, const char* name) {
        std::cout << (pass ? "[PASS] " : "[FAIL] ") << name << '\n';
        if (!pass) ++failures;
    };
    const std::string good = "[GNUPG:] GOODSIG 1234 Name [GNUPG:] VALIDSIG AABBCCDD text\r\n";
    const auto status = good + "[GNUPG:] VALIDSIG 0123456789ABCDEF0123456789ABCDEF01234567 2026-01-01\r\n";
    const auto verified = FileCheckVerificationResult(true, status, true);
    check(verified.ends_with(L"\r\n0123456789ABCDEF0123456789ABCDEF01234567") &&
          verified.find(L"AABBCCDD") == verified.npos, "only display fingerprints from status records");
    check(FileCheckVerificationResult(true, good, true).starts_with(L"Could not verify") &&
          FileCheckVerificationResult(false, status, true).starts_with(L"Could not verify") &&
          FileCheckVerificationResult(true, good + "[GNUPG:] VALIDSIG ABC! 1\n", true).starts_with(L"Could not verify"),
          "require successful verification and a valid fingerprint record");
    check(FileCheckVerificationResult(true, status + "[GNUPG:] ERRSIG 1\n", true).starts_with(L"Could not verify") &&
        FileCheckVerificationResult(false, status + "[GNUPG:] ERRSIG 1\n[GNUPG:] NO_PUBKEY 1\n", true) == L"Missing public key." &&
        FileCheckVerificationResult(true, status + "[GNUPG:] BADSIG 1\n", true) == L"Signature mismatch.",
        "a later failure takes precedence over earlier valid signature records");
    std::ofstream(input, std::ios::binary) << "abc";
    const auto hashes = RunFileCheckHash(input, L"", true, cancel);
    for (int i = 0; i < 5; ++i) {
        std::array<std::wstring, 5> expected{};
        expected[i] = hashes.values[i];
        const auto selected = RunFileCheckHash(input, L"", true, cancel, i);
        check(selected.ok && selected.values == expected, "selected algorithm only");
        check(RunFileCheckHash(input, expected[i], true, cancel, i).ok, "manual hash with chosen algorithm");
        check(!RunFileCheckHash(input, expected[i], true, cancel, (i + 1) % 5).ok, "reject wrong hash type");
    }
    check(hashes.ok && hashes.values == std::array<std::wstring, 5>{
        L"900150983cd24fb0d6963f7d28e17f72",
        L"a9993e364706816aba3e25717850c26c9cd0d89d",
        L"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        L"cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7",
        L"ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"
    }, "abc known digests");
    check(SaveFileCheckHash(input, sidecar, hashes.values[2], true) == L"Checksum saved.", "save");
    check(SaveFileCheckHash(input, sidecar, std::wstring(64, L'0'), true) == L"File already exists." &&
          RunFileCheckHash(input, sidecar, false, cancel).ok, "no overwrite and sha265 alias");
    const auto verify = [&](const std::string& text) {
        std::ofstream(sidecar, std::ios::binary) << text;
        return RunFileCheckHash(input, sidecar, true, cancel);
    };
    const std::string sha = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD";
    check(verify(sha).ok, "bare uppercase");
    check(RunFileCheckHash(input, L"  " + std::wstring(sha.begin(), sha.end()) + L"\r\n", true, cancel, 2).ok,
        "pasted uppercase hash");
    check(RunFileCheckHash(input, std::wstring(64, L'z'), true, cancel, 2).message.find(L"64") != std::wstring::npos,
        "invalid hex reports length");
    check(RunFileCheckHash(input, std::wstring(64, L'0'), true, cancel, 2).message == L"SHA256 checksum mismatch.",
        "manual mismatch");
    check(RunFileCheckHash(input, sidecar, false, cancel, 0).ok, "checksum file detects its own type");
    check(verify("\xef\xbb\xbf# hashes\r\n" + std::string(64, 'a') + " *other\r\n" +
                 sha + "  ./样 本.txt\r\n").ok, "GNU multi-file BOM");
    check(verify("SHA-256 (样 本.txt) = " + sha).ok, "BSD");
    check(!verify("MD5 (样 本.txt) = " + sha).ok, "wrong BSD label");
    check(!verify(sha + " *other").ok, "wrong filename");
    check(!verify(sha + " *other/样 本.txt").ok, "same filename in another directory");
    check(verify(std::string(64, '0') + " *other/样 本.txt\n" + sha + " *./样 本.txt").ok,
          "resolve relative entries against checksum file");
    check(!verify(sha + "   样 本.txt").ok, "GNU filename with leading space");
    const auto named = sha + " *样 本.txt";
    check(verify(sha + "\n" + named).ok && verify(named + "\n" + sha).ok,
          "bare digest cannot shadow a named checksum");
    check(!verify(sha + " *").ok, "missing binary filename");
    check(!verify(sha + " *样 本.txt\n" + std::string(64, 'a') + " *样 本.txt").ok, "conflict");
    const auto mismatch = verify(std::string(64, '0'));
    check(!mismatch.ok && mismatch.values[2] == hashes.values[2], "mismatch retains actual");
    cancel = true;
    check(!RunFileCheckHash(input, L"", true, cancel).ok, "cancel");
    cancel = false;
    std::ofstream(input, std::ios::binary) << std::string(2000000, 'a');
    check(verify("bcf7f9d1b4311c3352e60502255ce09a6744df84e8f2c89f79c4b5d74933a95a").ok, "multiple chunks");
    std::ofstream(input, std::ios::binary).close();
    check(RunFileCheckHash(input, L"", false, cancel).values[0] == L"d41d8cd98f00b204e9800998ecf8427e", "empty");
    fs::remove(sidecar);
    fs::remove(input);
    fs::remove(root);
    check(!RunFileCheckHash(input, L"", false, cancel).ok, "missing");
    return failures ? 1 : 0;
}
