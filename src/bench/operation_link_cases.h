// SPDX-License-Identifier: Apache-2.0
#pragma once

void TransferLinks(const fs::path& root, HWND owner) {
    Session session(root, owner);
    const auto real = root / L"real", alternate = root / L"alternate";
    const auto source = root / L"source", destination = root / L"destination";
    const auto link = destination / L"tree";
    for (const auto& path : {source, destination, real, alternate}) fs::create_directories(path);
    const auto redirected = [](const fs::path& path) {
        const auto attrs = GetFileAttributesW(path.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
    };
    const auto junction = [](const fs::path& path, const fs::path& target) {
        if (CreateFileSystemLink(LinkType::Junction, path.native(), target.native()) != ERROR_SUCCESS)
            throw std::runtime_error("junction fixture creation failed");
    };
    Write(real / L"marker", "original");
    Write(alternate / L"marker", "untouched");
    Write(source / L"tree/marker", "replacement");
    junction(link, real);
    size_t links = 0, collisions = 0;
    bool retargeted = false;
    const auto copy = [&](bool accept, bool change) {
        uint64_t answered = 0;
        links = collisions = 0;
        return session.Run(Request(OpType::Copy, {source / L"tree"}, destination), [&] {
            const auto conflict = session.manager.PendingConflict();
            if (!conflict || conflict->token == answered) return;
            answered = conflict->token;
            if (conflict->link_confirmation) {
                ++links;
                if (change) {
                    retargeted = MoveFileW(link.c_str(), (destination / L"old").c_str()) != FALSE;
                    if (retargeted) junction(link, alternate);
                }
                session.manager.ResolveConflict(answered, accept ? ConflictChoice::Continue : ConflictChoice::Cancel, false);
            } else {
                ++collisions;
                session.manager.ResolveConflict(answered, ConflictChoice::Replace, false);
            }
        });
    };
    auto status = copy(false, false);
    Check(status.phase == OpPhase::Cancelled && links == 1 && !collisions && Read(real / L"marker") == "original",
        "declining a directory link writes nothing");
    status = copy(true, false);
    Check(status.phase == OpPhase::Completed && links == 1 && collisions == 1 && redirected(link) &&
        Read(real / L"marker") == "replacement", "confirmed junction merge applies the separate file replacement");
    Write(source / L"move-me/item", "moved");
    links = 0;
    status = session.Run(Request(OpType::Move, {source / L"move-me"}, link), [&] {
        const auto conflict = session.manager.PendingConflict();
        if (conflict && conflict->link_confirmation) {
            ++links;
            session.manager.ResolveConflict(conflict->token, ConflictChoice::Continue, false);
        }
    });
    Check(status.phase == OpPhase::Completed && links == 1 && redirected(link) &&
        !fs::exists(source / L"move-me") && Read(real / L"move-me/item") == "moved",
        "confirmed move through a junction can add a directory to the pinned target");
    Write(source / L"tree/marker", "later");
    status = copy(true, true);
    Check(status.phase == OpPhase::Failed && links == 1 && retargeted && Read(real / L"marker") == "replacement" &&
        Read(alternate / L"marker") == "untouched", "retargeting during confirmation cannot redirect a write");

    const auto nested = source / L"nested";
    fs::create_directory(nested);
    junction(nested / L"child", real);
    Write(nested / L"plain", "sibling");
    status = session.Run(Request(OpType::Copy, {nested}, destination));
    Check(status.phase == OpPhase::Completed && redirected(destination / L"nested/child") &&
        Read(destination / L"nested/child/marker") == "replacement" && Read(destination / L"nested/plain") == "sibling",
        "copying a directory preserves its nested junction and ordinary sibling");

    const auto hard = destination / L"hard", alias = destination / L"alias";
    Write(hard, "existing");
    fs::create_hard_link(hard, alias);
    pulse::ipc::ShellOperationRequest replace;
    replace.kind = pulse::ipc::ShellOperationKind::Copy;
    replace.collision = pulse::ipc::ShellCollisionPolicy::Replace;
    replace.items.push_back({(nested / L"plain").native(), hard.native(), {}, {}});
    auto& item = replace.items.front();
    if (!pulse::ReadPathFileIdentity(item.source, item.expected_identity) ||
        !pulse::ReadPathFileIdentity(item.destination, item.expected_destination_identity))
        throw std::runtime_error("hard link identities unavailable");
    pulse::shell::FileOperationCallbacks callbacks;
    callbacks.cancelled = [&] { return !fs::exists(hard); };
    const auto interrupted = pulse::shell::ExecuteFileOperation(replace, callbacks);
    Check(interrupted.cancelled && fs::equivalent(hard, alias) && Read(hard) == "existing" &&
        std::none_of(fs::directory_iterator(destination), fs::directory_iterator{}, [](const auto& entry) {
            return entry.path().filename().wstring().starts_with(L"pulse-replace-");
        }), "cancellation during hard link replacement restores the approved name and leaves no staging file");

    for (auto type : {LinkType::Junction, LinkType::DirectorySymbolic, LinkType::FileSymbolic}) {
        const auto name = std::to_wstring(static_cast<int>(type));
        const auto original = source / name, product = destination / name;
        const bool file = type == LinkType::FileSymbolic;
        const DWORD error = CreateFileSystemLink(type, original.native(), (file ? real / L"marker" : real).native());
        if (type != LinkType::Junction && error == ERROR_PRIVILEGE_NOT_HELD) {
            std::printf("[SKIP] symbolic link fixture requires privilege (%lu)\n", error);
            continue;
        }
        if (error != ERROR_SUCCESS) throw std::runtime_error("source link fixture creation failed");
        status = session.Run(Request(OpType::Copy, {original}, destination));
        Check(status.phase == OpPhase::Completed && redirected(product) && redirected(original) &&
            Read(file ? product : product / L"marker") == "replacement", "copy preserves the source link as a link");
        status = session.Run(Request(OpType::RealDelete, {original}), [&] { session.ConfirmFixtureDelete(); });
        Check(status.phase == OpPhase::Completed && !redirected(original) && Read(real / L"marker") == "replacement",
            "permanent deletion removes the link alone");
    }
    status = session.Run(Request(OpType::RealDelete, {destination}), [&] { session.ConfirmFixtureDelete(); });
    Check(status.phase == OpPhase::Completed && !fs::exists(destination) && Read(real / L"marker") == "replacement" &&
        Read(alternate / L"marker") == "untouched", "deleting a tree stops at its nested links");
}
