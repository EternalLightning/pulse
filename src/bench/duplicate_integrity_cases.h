// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

int RunDuplicateIntegrityCases() {
    namespace fs = std::filesystem;
    using namespace pulse::index;
    const auto root = fs::current_path() / L"bench_data" /
        (L"duplicate-integrity-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    fs::create_directories(root);
    const auto a = root / L"a", b = root / L"b";
    Check(WriteBytes(a.wstring(), {'x'}) && WriteBytes(b.wstring(), {'x'}) &&
        CreateHardLinkW((root / L"alias").c_str(), a.c_str(), nullptr), L"prepare two independent files and one hard link");
    ContentSearchRequest request;
    request.mode = ContentSearchMode::Duplicates;
    request.generation = 1;
    request.root = root.wstring();
    request.maximum_hits = 10000;
    ContentSearchProgress final;
    const auto pair = Search(request, final);
    constexpr std::array<uint8_t, 32> sha_x{
        0x2d,0x71,0x16,0x42,0xb7,0x26,0xb0,0x44,0x01,0x62,0x7c,0xa9,0xfb,0xac,0x32,0xf5,
        0xc8,0x53,0x0f,0xb1,0x90,0x3c,0xc4,0xdb,0x02,0x25,0x87,0x17,0x92,0x1a,0x48,0x81};
    auto verified = [&](const ContentHit& hit) {
        HANDLE file = CreateFileW(hit.path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        FILE_ID_INFO identity{};
        FILE_BASIC_INFO basic{};
        const bool valid = GetFileInformationByHandleEx(file, FileIdInfo, &identity, sizeof(identity)) &&
            GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) &&
            hit.size == 1 && hit.modified == static_cast<uint64_t>(basic.LastWriteTime.QuadPart) &&
            hit.duplicate && hit.duplicate->sha256 == sha_x && hit.duplicate->volume == identity.VolumeSerialNumber &&
            !std::memcmp(hit.duplicate->file_id.data(), identity.FileId.Identifier, 16);
        CloseHandle(file);
        return valid;
    };
    Check(final.done && !final.error && pair.size() == 2 && verified(pair[0]) && verified(pair[1]) &&
        pair[0].duplicate->file_id != pair[1].duplicate->file_id, L"distinct file IDs, raw timestamps and SHA-256 match");
    Check(final.scanned_bytes == 3, L"three one-byte files read once each including the hard link");

    DuplicateProof proof{0x123456789abcdef0ull, {}, sha_x};
    proof.file_id[15] = 0xfe;
    ipc::PayloadWriter writer;
    content::PutDuplicateProof(writer, proof);
    ipc::PayloadReader reader(writer.data().data(), writer.data().size());
    DuplicateProof decoded;
    Check(content::GetDuplicateProof(reader, decoded) && !reader.remaining() && decoded.volume == proof.volume &&
        decoded.file_id == proof.file_id && decoded.sha256 == proof.sha256, L"IPC retains high volume and file ID bits");
    ipc::PayloadReader short_reader(writer.data().data(), writer.data().size() - 1);
    Check(!content::GetDuplicateProof(short_reader, decoded), L"incomplete proof is rejected");
    proof.file_id = {};
    ipc::PayloadWriter unknown;
    content::PutDuplicateProof(unknown, proof);
    ipc::PayloadReader unknown_reader(unknown.data().data(), unknown.data().size());
    Check(!content::GetDuplicateProof(unknown_reader, decoded), L"unknown identity is rejected");

    HANDLE locked = CreateFileW(b.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(locked != INVALID_HANDLE_VALUE && Search(request, final).empty() && final.scanned_bytes == 2,
        L"active writer prevents a duplicate proof and contributes no read bytes");
    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
    std::atomic<bool> cancel{false};
    size_t visible = 0;
    RunContentSearch(request, cancel, [&](const auto& state, auto hits) {
        visible += hits.size();
        if (state.phase == ContentSearchPhase::Hashing) cancel = true;
        final = state;
        return true;
    });
    Check(!visible && final.done && final.error == ERROR_CANCELLED, L"cancellation during hashing publishes no partial group");
    cancel = false;
    bool changed = false;
    RunContentSearch(request, cancel, [&](const auto& state, auto hits) {
        visible += hits.size();
        if (!changed && state.phase == ContentSearchPhase::Hashing) {
            const auto original = fs::last_write_time(b);
            fs::last_write_time(b, original - std::chrono::hours(24));
            changed = fs::last_write_time(b) != original;
        }
        return true;
    });
    Check(changed && !visible, L"a changed timestamp rejects even an otherwise identical file");

    bool offline = false;
    auto repeated = request;
    repeated.candidate_paths = {a.wstring(), b.wstring(), b.wstring()};
    RunContentSearch(repeated, cancel, [&](const auto& state, auto hits) {
        if (!offline && state.phase == ContentSearchPhase::Hashing)
            offline = SetFileAttributesW(b.c_str(), FILE_ATTRIBUTE_OFFLINE) != FALSE;
        final = state;
        visible += hits.size();
        return true;
    });
    Check(offline && final.done && !final.error && !visible && final.skipped_cloud == 1 && final.scanned_bytes == 1,
        L"a repeated candidate that went offline after listing is counted once and not read");
    Check(Search(repeated, final).empty() && final.skipped_cloud == 1,
        L"already offline candidate paths are counted once");
    Check(SetFileAttributesW(b.c_str(), FILE_ATTRIBUTE_NORMAL) != FALSE, L"restore local fixture attributes");

    auto sampled = request;
    constexpr size_t sample_bytes = 128 * 1024;
    std::vector<uint8_t> payload(sample_bytes + 1, 'a');
    for (size_t i = 0; i < 4; ++i) {
        const auto path = (root / (L"sampled-" + std::to_wstring(i))).wstring();
        if (i == 2) payload[sample_bytes / 2] = 'b';
        if (i == 3) payload.back() = 'c';
        if (WriteBytes(path, payload)) sampled.candidate_paths.push_back(path);
    }
    const auto matches = Search(sampled, final);
    Check(sampled.candidate_paths.size() == 4 && matches.size() == 2 && !final.error &&
        matches[0].path == sampled.candidate_paths[0] && matches[1].path == sampled.candidate_paths[1] &&
        final.scanned_bytes == 4 * sample_bytes + 3 * payload.size(),
        L"sample bytes and full reads are counted and differing middle bytes prevent false matches");
    for (const auto& path : sampled.candidate_paths) fs::remove(path);

    bool prepared = WriteBytes(b.wstring(), {'x'});
    for (size_t i = 0; prepared && i < 9998; ++i)
        prepared = WriteBytes((root / std::to_wstring(i)).wstring(), {});
    Check(prepared, L"create exactly 10000 unique duplicate files");
    const auto offline_dir = root / L"offline-folder";
    const auto offline_file = root / L"offline-file";
    fs::create_directory(offline_dir);
    Check(WriteBytes((offline_dir / L"hidden").wstring(), {'x'}) && WriteBytes(offline_file.wstring(), {'x'}) &&
        SetFileAttributesW(offline_file.c_str(), FILE_ATTRIBUTE_OFFLINE) &&
        SetFileAttributesW(offline_dir.c_str(), FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE),
        L"prepare offline file and folder with a matching descendant");
    ContentSearchClient client;
    client.Start(nullptr, 0, false);
    client.SearchAsync(request);
    final = {};
    visible = 0;
    size_t checked = 0;
    bool whole = true;
    const auto deadline = GetTickCount64() + 60000;
    while (!final.done && GetTickCount64() < deadline) {
        ContentSearchUpdate update;
        if (!client.TakeUpdate(update)) {
            Sleep(10);
            continue;
        }
        final = update.progress;
        if (update.hits.empty()) continue;
        whole &= update.hits.size() == 9998 || update.hits.size() == 2;
        visible += update.hits.size();
        for (const auto& hit : update.hits) {
            whole &= hit.duplicate != nullptr && hit.group == update.hits.front().group;
            if (hit.size == 1 && verified(hit)) ++checked;
        }
    }
    client.Stop();
    if (final.error || !final.done)
        wprintf(L"Agent done=%d error=%lu rows=%zu\n", final.done, final.error, visible);
    Check(final.done && !final.error && !final.truncated && visible == 10000 && checked == 2 && whole,
        L"exact 10000 via IPC reassembles large groups with proofs and no truncation");
    Check(final.skipped_cloud == 2 && final.scanned_bytes == 3,
        L"IPC reports one skipped file and one folder, excluding unlisted descendants and their bytes");
    SetFileAttributesW(offline_dir.c_str(), FILE_ATTRIBUTE_DIRECTORY);
    SetFileAttributesW(offline_file.c_str(), FILE_ATTRIBUTE_NORMAL);
    fs::remove(offline_dir / L"hidden");
    fs::remove(offline_dir);
    fs::remove(offline_file);
    Check(WriteBytes((root / L"c").wstring(), {'y','y'}) && WriteBytes((root / L"d").wstring(), {'y','y'}) &&
        Search(request, final).size() == 10000 && final.done && !final.error && final.truncated,
        L"a further complete group marks truncation at 10000");
    Check(WriteBytes((root / L"e").wstring(), {'x'}) && Search(request, final).size() == 9998 &&
        final.done && !final.error && final.truncated, L"an overflowing three-file group is omitted in full");
    if (!failed) fs::remove_all(root);
    else wprintf(L"Fixture retained at %s\n", root.c_str());
    wprintf(L"%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
