#pragma once
#include <cstddef>
#include <string>

namespace iso_wcx::update {

// One durable transaction, opened under an exclusive installation lock.
// No code here loads a DLL, modifies TC's INI or starts/stops a process.
// A production backend must prove the package trust policy and exact flat
// member allowlist, verify that all TC hosts have exited, and reject
// reparse points, unexpected file identities and concurrent writers.
// It must durably stage and verify all replacement and backup bytes
// BEFORE recording "prepared". Retain the verified copies and journal
// until the caller has independently accepted the finished installation.
enum class UpdatePhase { prepared, applying, committed, rolled_back };
enum class MemberState { original, replacement, identical, unexpected };
enum class UpdateOutcome { committed, rolled_back, recovery_required };
struct UpdateResult {
    UpdateOutcome outcome;
    std::string detail;
};

class OfflineUpdateBackend {
public:
    virtual ~OfflineUpdateBackend() = default;
    virtual std::size_t member_count() const = 0;
    // Re-read and validate the durable journal, never just a cached phase.
    virtual UpdatePhase phase() = 0;
    // Persist the next phase atomically before returning. May throw even
    // after it was persisted (for example after a lost acknowledgement).
    virtual void persist(UpdatePhase next) = 0;
    // "original" includes a recorded originally absent file; "identical"
    // means both old and new bytes/identity expectations match.
    virtual MemberState observe(std::size_t member) = 0;
    // Each operation must independently check expected state, retain the
    // backup/staged originals, atomically change only that one member and
    // durably flush. May throw before OR after the individual change.
    virtual void replace(std::size_t member) = 0;
    virtual void restore(std::size_t member) = 0;
};

// Start only a prepared transaction. On any failure inspect the durable
// journal and recover without assuming the failed operation had no effect.
// A multi-file replacement is not a single filesystem atomic operation.
UpdateResult apply_offline_update(OfflineUpdateBackend& backend);

// Run under the same exclusive lock after interrupted execution. Never
// roll forward a partial upgrade. A durable committed phase is terminal:
// if it does not match the installed bytes, preserve recovery data and
// report recovery_required rather than overwriting unknown files.
UpdateResult recover_offline_update(OfflineUpdateBackend& backend);

} // namespace iso_wcx::update
