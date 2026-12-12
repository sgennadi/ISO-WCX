#pragma once
#ifdef _WIN32
#include "iso_wcx/update_transaction.hpp"
#include <cstdint>
#include <memory>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iso_wcx::update {
using MemberBytes=std::optional<std::vector<std::uint8_t>>;

// Development-only Windows file primitive. Caller must hold an exclusive
// installation lock, own a trusted local NTFS directory and prevent any
// outside process from changing paths, including ancestors. Authenticate
// all payloads and durably retain verified old/new bytes separately first.
// This does not authorize installation or stop/restart any TC process.
// ReplaceFileW preserves destination security metadata; no ignore-ACL
// flags or reboot-time fallback are used. Process interruption and
// unexpected-byte detection are tested separately from power-loss safety.
MemberBytes read_offline_member(const std::filesystem::path& directory,
                               std::wstring_view name);
void change_offline_member(const std::filesystem::path& directory,
                           std::wstring_view name,
                           const MemberBytes& expected,
                           const MemberBytes& desired);

// Exclusive installation-wide lock. Persist the empty lock file, but
// hold a share-denied handle only while a worker is active. Never unlink a
// lock file (unlink/recreate can split the lock across competing workers).
// Pin the normalized local NTFS installation and its ancestor directories
// against rename/deletion for this object's lifetime. This is coordination,
// NOT a security boundary against arbitrary writers in a writable folder.
class WindowsInstallationLock {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit WindowsInstallationLock(const std::filesystem::path& install);
    ~WindowsInstallationLock();
    // Identity of the pinned NTFS directory, not an unchecked path string.
    std::string identity() const;
    WindowsInstallationLock(const WindowsInstallationLock&)=delete;
    WindowsInstallationLock& operator=(const WindowsInstallationLock&)=delete;
};

// Phase journal in a dedicated trusted, already-created NTFS workspace.
// An optional immutable binding ties the journal to a specific installation
// and independently verified old/new plan. Empty bindings are reserved for
// phase-only tests; production package transactions always supply one.
// Caller must hold an installation-wide exclusive lock and retain separately
// authenticated, durable old/new member records before creating the journal.
// This class serializes access to THIS journal, not all TC installations.
// Never treat a journal marker as package authentication or proof of power-
// loss durability. No live WCX installation code invokes this class yet.
class WindowsUpdateJournal {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    enum class Open { create, recover };
    WindowsUpdateJournal(const std::filesystem::path& workspace, Open mode,
                         std::string_view binding = {});
    ~WindowsUpdateJournal();
    WindowsUpdateJournal(const WindowsUpdateJournal&)=delete;
    WindowsUpdateJournal& operator=(const WindowsUpdateJournal&)=delete;
    UpdatePhase phase() const;
    void persist(UpdatePhase next);
};
}
#endif
