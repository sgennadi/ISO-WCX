#include "iso_wcx/update_transaction.hpp"
#include <stdexcept>

namespace iso_wcx::update {
namespace {
void need(bool value,const char* message) {
    if(!value)throw std::runtime_error(message);
}
std::size_t count(OfflineUpdateBackend& b) {
    const auto n=b.member_count();
    need(n>0 && n<=32,"invalid transaction member count");
    return n;
}
bool old_state(MemberState s) {
    return s==MemberState::original || s==MemberState::identical;
}
bool new_state(MemberState s) {
    return s==MemberState::replacement || s==MemberState::identical;
}
void verify(OfflineUpdateBackend& b,std::size_t n,bool replacement) {
    for(std::size_t i=0;i<n;++i) {
        const auto s=b.observe(i);
        need(replacement?new_state(s):old_state(s),
             replacement?"replacement readback mismatch":"original readback mismatch");
    }
}
UpdateResult recover(OfflineUpdateBackend& b) {
    const auto n=count(b);
    switch(b.phase()) {
    case UpdatePhase::committed:
        verify(b,n,true);
        return {UpdateOutcome::committed,"committed journal and replacement readback verified"};
    case UpdatePhase::rolled_back:
        verify(b,n,false);
        return {UpdateOutcome::rolled_back,"rollback journal and original readback verified"};
    case UpdatePhase::prepared:
        // No changes are permitted before the durable applying marker.
        verify(b,n,false);
        b.persist(UpdatePhase::rolled_back);
        need(b.phase()==UpdatePhase::rolled_back,"rollback marker not persisted");
        return {UpdateOutcome::rolled_back,"prepared transaction cancelled without installed changes"};
    case UpdatePhase::applying:
        // Do not overwrite unexpected bytes (including after a concurrent
        // change). Inspect every member before making any rollback write.
        for(std::size_t i=0;i<n;++i) {
            const auto s=b.observe(i);
            need(old_state(s) || new_state(s),
                 "unexpected installed bytes; preserve backup and journal");
        }
        for(std::size_t i=n;i>0;--i) {
            const auto s=b.observe(i-1);
            if(s==MemberState::replacement) {
                b.restore(i-1);
                need(old_state(b.observe(i-1)),"restored member readback mismatch");
            } else {
                need(old_state(s),"unexpected member during rollback");
            }
        }
        verify(b,n,false);
        b.persist(UpdatePhase::rolled_back);
        need(b.phase()==UpdatePhase::rolled_back,"rollback marker not persisted");
        return {UpdateOutcome::rolled_back,"all original members restored and verified"};
    }
    throw std::runtime_error("unknown durable transaction phase");
}
}

UpdateResult recover_offline_update(OfflineUpdateBackend& b) {
    try {
        return recover(b);
    } catch(const std::exception& e) {
        return {UpdateOutcome::recovery_required,e.what()};
    } catch(...) {
        return {UpdateOutcome::recovery_required,"unknown recovery failure"};
    }
}

UpdateResult apply_offline_update(OfflineUpdateBackend& b) {
    try {
        const auto n=count(b);
        // Never turn a resumed transaction into a fresh forward upgrade.
        if(b.phase()!=UpdatePhase::prepared)
            return recover_offline_update(b);
        verify(b,n,false);
        b.persist(UpdatePhase::applying);
        need(b.phase()==UpdatePhase::applying,"apply marker not persisted");
        for(std::size_t i=0;i<n;++i) {
            const auto s=b.observe(i);
            if(s==MemberState::original) {
                b.replace(i);
                need(new_state(b.observe(i)),"installed member readback mismatch");
            } else {
                need(s==MemberState::identical,"unexpected member before replacement");
            }
        }
        verify(b,n,true);
        b.persist(UpdatePhase::committed);
        need(b.phase()==UpdatePhase::committed,"commit marker not persisted");
        verify(b,n,true);
        return {UpdateOutcome::committed,"all replacement members verified and committed"};
    } catch(...) {
        // Both an atomic replacement and journal persistence can report an
        // error AFTER their durable effect. Inspect reality, not a counter
        // of which calls returned success. In particular never roll back a
        // transaction whose durable commit marker is already recorded.
        auto result=recover_offline_update(b);
        return result;
    }
}
} // namespace iso_wcx::update
