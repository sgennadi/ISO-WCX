#include "iso_wcx/update_transaction.hpp"
#include <array>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

using namespace iso_wcx::update;
namespace {
void require(bool v) {
    if(!v)throw std::runtime_error("transaction test assertion failed");
}
struct Injected : std::runtime_error {
    Injected():std::runtime_error("injected interruption"){}
};
using Slot=std::optional<std::string>;
struct FakeBackend final : OfflineUpdateBackend {
    // Include a missing optional file and an identical old/new file.
    static constexpr std::size_t n=5;
    const std::array<Slot,n> original={"old-x86","old-x64","old-wimlib",
                                         std::nullopt,"same"};
    const std::array<Slot,n> replacement={"new-x86","new-x64","new-wimlib",
                                            "new-notice","same"};
    std::array<Slot,n> installed=original;
    UpdatePhase durable=UpdatePhase::prepared;
    unsigned operation=0;
    unsigned fail_at=0;
    unsigned restore_calls=0;
    unsigned replace_calls=0;
    bool after_effect=false;
    bool persistent_failure=false;
    bool crashed=false;
    bool lie_on_replace=false;
    bool fail_restore=false;
    std::size_t member_count() const override {return n;}
    void before() {
        if(crashed)throw Injected{};
        ++operation;
        if(operation==fail_at && !after_effect) {
            if(persistent_failure)crashed=true;
            throw Injected{};
        }
    }
    void after() {
        if(operation==fail_at && after_effect) {
            if(persistent_failure)crashed=true;
            throw Injected{};
        }
    }
    UpdatePhase phase() override {
        before();const auto p=durable;after();return p;
    }
    void persist(UpdatePhase next) override {
        before();
        require((durable==UpdatePhase::prepared &&
                (next==UpdatePhase::applying || next==UpdatePhase::rolled_back)) ||
                (durable==UpdatePhase::applying &&
                (next==UpdatePhase::committed || next==UpdatePhase::rolled_back)));
        durable=next;
        after();
    }
    MemberState observe(std::size_t i) override {
        before();
        const bool a=installed.at(i)==original.at(i);
        const bool b=installed.at(i)==replacement.at(i);
        const auto s=a?(b?MemberState::identical:MemberState::original):
                       (b?MemberState::replacement:MemberState::unexpected);
        after();
        return s;
    }
    void replace(std::size_t i) override {
        before();
        require(durable==UpdatePhase::applying && installed.at(i)==original.at(i));
        ++replace_calls;
        if(!lie_on_replace)installed.at(i)=replacement.at(i);
        after();
    }
    void restore(std::size_t i) override {
        before();
        require(durable==UpdatePhase::applying && installed.at(i)==replacement.at(i));
        if(fail_restore)throw Injected{};
        ++restore_calls;
        installed.at(i)=original.at(i);
        after();
    }
};
void terminal(FakeBackend& b,UpdateResult r) {
    if(r.outcome==UpdateOutcome::committed)
        require(b.installed==b.replacement && b.durable==UpdatePhase::committed);
    else {
        require(r.outcome==UpdateOutcome::rolled_back);
        require(b.installed==b.original && b.durable==UpdatePhase::rolled_back);
    }
}
}

int main() {
    try {
        FakeBackend success;
        terminal(success,apply_offline_update(success));
        require(success.durable==UpdatePhase::committed && success.replace_calls==4);
        const auto operations=success.operation;
        // Every forward operation, before and after its effect, including
        // lost acknowledgement after durable commit. Restart recovery
        // using the retained journal, not the previous call stack.
        for(bool after:{false,true})for(bool crash:{false,true})
            for(unsigned i=1;i<=operations;++i) {
                FakeBackend b;
                b.fail_at=i;b.after_effect=after;b.persistent_failure=crash;
                auto result=apply_offline_update(b);
                if(crash) {
                    require(result.outcome==UpdateOutcome::recovery_required);
                    b.crashed=false;b.fail_at=0;
                    result=recover_offline_update(b);
                }
                terminal(b,result);
                const auto replace=b.replace_calls,restore=b.restore_calls;
                terminal(b,recover_offline_update(b));
                require(b.replace_calls==replace && b.restore_calls==restore);
            }
        // Every individual rollback operation, before and after its effect.
        FakeBackend baseline;
        baseline.durable=UpdatePhase::applying;
        baseline.installed=baseline.replacement;
        terminal(baseline,recover_offline_update(baseline));
        require(baseline.restore_calls==4);
        for(bool after:{false,true})for(unsigned i=1;i<=baseline.operation;++i) {
            FakeBackend b;
            b.durable=UpdatePhase::applying;b.installed=b.replacement;
            b.fail_at=i;b.after_effect=after;
            require(recover_offline_update(b).outcome==UpdateOutcome::recovery_required);
            b.fail_at=0;
            terminal(b,recover_offline_update(b));
            require(b.installed==b.original && b.restore_calls==4);
        }
        FakeBackend foreign;
        foreign.durable=UpdatePhase::applying;
        foreign.installed=foreign.replacement;
        foreign.installed[0]="unrelated bytes";
        const auto before=foreign.installed;
        require(recover_offline_update(foreign).outcome==UpdateOutcome::recovery_required);
        require(foreign.installed==before && foreign.restore_calls==0);
        FakeBackend committed_foreign;
        committed_foreign.durable=UpdatePhase::committed;
        committed_foreign.installed=committed_foreign.replacement;
        committed_foreign.installed[1]="unrelated bytes";
        require(recover_offline_update(committed_foreign).outcome==UpdateOutcome::recovery_required);
        require(committed_foreign.restore_calls==0);
        FakeBackend lying;
        lying.lie_on_replace=true;
        terminal(lying,apply_offline_update(lying));
        require(lying.durable==UpdatePhase::rolled_back);
        FakeBackend failed_restore;
        failed_restore.durable=UpdatePhase::applying;
        failed_restore.installed=failed_restore.replacement;
        failed_restore.fail_restore=true;
        require(recover_offline_update(failed_restore).outcome==UpdateOutcome::recovery_required);
        require(failed_restore.durable==UpdatePhase::applying);
        failed_restore.fail_restore=false;
        terminal(failed_restore,recover_offline_update(failed_restore));
        std::cout<<"PASS: "<<operations*4+baseline.operation*2
                 <<" before/after failure cases; interrupted apply, rollback, "
                   "lost commit acknowledgement, unexpected bytes and idempotence\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<e.what()<<'\n';return 1;
    }
}
