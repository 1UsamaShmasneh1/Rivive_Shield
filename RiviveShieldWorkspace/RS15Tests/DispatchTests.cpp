#include "p3_draft.hpp"
#include "PostClaimRevalidation.h"

#include <condition_variable>
#include <iostream>

namespace {
    using namespace rivive::p3_draft;
    using namespace std::chrono_literals;

    const UtcTime at{ 10000ms };
    const ProcessIdentity owned{ "session-test", 3, 42, "fake-creation" };
    const Error unknown{ ErrorCode::OutcomeUncertain, "Injected uncertainty." };
    const Error unsupportedCall{ ErrorCode::Unsupported, "Outside the isolated test." };

    struct MemoryStore final : IncidentRepository {
        IncidentRecord record{};
        bool preparedConfirmed = false;
        bool losePrepareAck = false;
        bool refuseClaim = false;
        bool loseClaimAck = false;
        bool loseReadback = false;
        bool race = false;
        std::optional<DispatchReceipt> archived;
        int claims = 0;
        int commits = 0;
        mutable int postReads = 0;
        std::function<void(IncidentRecord&, DispatchReceipt&)> afterCommit;
        mutable std::mutex mutex;
        std::condition_variable bothClaiming;

        Result<SaveReceipt> save(const IncidentRecord& input, Version expected) override {
            if (expected != record.recordVersion || expected || input.attempts.size() != 1 ||
                input.attempts.back().status != AttemptStatus::Prepared) return unsupportedCall;
            record = input;
            record.recordVersion = expected + 1;
            if (losePrepareAck) return unknown;
            preparedConfirmed = true;
            return SaveReceipt{ record.incident.id, record.recordVersion, at - 1s };
        }
        Result<IncidentRecord> load(const IncidentId& id) const override {
            std::lock_guard<std::mutex> guard(mutex);
            if (id != record.incident.id) return Error{ ErrorCode::NotFound, "No such record." };
            if (!preparedConfirmed) return unknown;
            if (record.incident.status == IncidentStatus::Executing) {
                ++postReads;
                if (loseReadback) return unknown;
            }
            return record;
        }
        Result<DispatchReceipt> claimDispatch(const IncidentId& id, const AttemptId& attempt,
            Version expected, UtcTime time) override {
            std::unique_lock<std::mutex> guard(mutex);
            ++claims;
            if (race) {
                bothClaiming.notify_all();
                if (!bothClaiming.wait_for(guard, 2s, [&] { return claims == 2; })) return unknown;
            }
            if (refuseClaim || !preparedConfirmed || record.recordVersion != expected ||
                record.incident.id != id || record.incident.status != IncidentStatus::AwaitingApproval ||
                record.attempts.empty() || record.attempts.back().id != attempt ||
                record.attempts.back().status != AttemptStatus::Prepared)
                return Error{ ErrorCode::Conflict, "CAS rejected." };
            auto& active = record.attempts.back();
            active.status = AttemptStatus::Dispatching;
            active.dispatchClaimedAt = time;
            record.incident.status = IncidentStatus::Executing;
            ++record.incident.revision;
            ++record.recordVersion;
            ++commits;
            DispatchReceipt receipt{ attempt, id, record.recordVersion, time };
            archived = receipt;
            if (afterCommit) afterCommit(record, receipt);
            if (loseClaimAck) return unknown;
            return receipt;
        }
        Result<std::vector<IncidentRecord>> loadPending() const override { return unsupportedCall; }
        Result<SaveReceipt> terminatePreparedAttempt(const IncidentId&, const AttemptId&, Version,
            UtcTime, const std::string&) override {
            return unsupportedCall;
        }
        Result<std::vector<IncidentRecord>> history(std::size_t, std::size_t) const override { return unsupportedCall; }
    };

    struct ProcessSpy final : OwnedDemoProcess {
        explicit ProcessSpy(MemoryStore& repository) : store(repository) {}
        MemoryStore& store;
        int mutations = 0;
        int stops = 0;
        int reads = 0;
        bool outOfOrder = false;
        bool loseResponse = false;
        ProcessObservation initial{ owned, ProcessState::Running, at,{}, false };
        ProcessObservation finalRead{ owned, ProcessState::Running, at,{}, false };
        ProcessObservation effect{ owned, ProcessState::Exited, at, 1u, true };

        Result<ProcessObservation> observe() override {
            ++reads;
            if (stops) return effect;
            return reads == 1 ? initial : finalRead;
        }
        Result<ProcessIdentity> start(Deadline) override { ++mutations; return unsupportedCall; }
        Status requestGracefulStop(const ProcessIdentity&, Deadline) override { ++mutations; return unsupportedCall; }
        Status forceStop(const ProcessIdentity& id, Deadline deadline) override {
            std::lock_guard<std::mutex> guard(store.mutex);
            ++mutations;
            ++stops;
            if (!store.preparedConfirmed || store.commits != 1 || store.loseClaimAck ||
                store.postReads != 1 || store.loseReadback || reads != 2 ||
                store.record.incident.status != IncidentStatus::Executing ||
                store.record.attempts.back().status != AttemptStatus::Dispatching ||
                deadline <= SteadyTime::clock::now() || id.controllerSessionId != owned.controllerSessionId ||
                id.generation != owned.generation || id.processId != owned.processId ||
                id.creationToken != owned.creationToken) outOfOrder = true;
            if (loseResponse) return unknown;
            return std::monostate{};
        }
    };
} // namespace

int main() {
    using namespace rivive::p3_draft;
    using namespace std::chrono_literals;
    unsigned passed = 0, failed = 0;
    const auto check = [&](const char* name, bool ok) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << '\n';
        ++(ok ? passed : failed);
        };
    const PlanPolicy policy({ "simulated", "fixture-only",{},{},{}, 8080 });
    const Now clock = [] { return at; };
    const auto prepare = [](MemoryStore& store) {
        IncidentRecord r{};
        auto& i = r.incident;
        i.id = "incident";
        i.status = IncidentStatus::AwaitingApproval;
        i.revision = 7;
        i.kind = IncidentKind::Unknown;
        i.detectedAt = at - 5s;
        i.evidence.push_back({ "live", at - 4s, EvidenceKind::Process,
                              ProcessObservation{ owned, ProcessState::Running, at - 4s,{}, false } });
        i.plans.push_back({ "stop", i.id, 2, ActionId::ForceStopOwnedTarget, owned,{ "live" },
                           at - 3s, at + 5s, "Simulated manual stop" });
        i.approvals.push_back({ "approval", "stop", 2, i.id, i.revision, ApprovalDecision::Approve,
                               at - 2s, "test" });
        r.attempts.push_back({ "attempt", i.id, "stop", 2, "approval", AttemptStatus::Prepared, at - 1s,{} });
        const auto saved = store.save(r, 0);
        const auto* receipt = std::get_if<SaveReceipt>(&saved);
        return receipt && receipt->incidentId == i.id && receipt->recordVersion == 1;
        };
    const auto run = [](RepairExecutor& executor) {
        return executor.executeOnce("stop", "approval", "attempt", "incident", SteadyTime::clock::now() + 5s);
        };
    const auto error = [](const auto& result) { return std::holds_alternative<Error>(result); };
    const auto applied = [](const auto& result) {
        const auto* value = std::get_if<ExecutionResult>(&result);
        return value && value->outcome == ExecutionOutcome::Applied && value->attemptId == "attempt" &&
            value->resultingProcess && value->resultingProcess->state == ProcessState::Exited;
        };

    {
        MemoryStore store;
        ProcessSpy spy(store);
        RepairExecutor executor(spy, store, policy, clock);
        check("no preparation", error(run(executor)) && !spy.mutations && !store.claims);
        store.losePrepareAck = true;
        check("unconfirmed Prepared write", !prepare(store) && error(run(executor)) &&
            !spy.mutations && !store.claims);
    }
    const auto deny = [&](const char* name, int claims, int commits, const auto& inject) {
        MemoryStore store;
        ProcessSpy spy(store);
        RepairExecutor executor(spy, store, policy, clock);
        const bool ready = prepare(store);
        inject(store, spy);
        const auto result = run(executor);
        check(name, ready && error(result) && !spy.mutations &&
            store.claims == claims && store.commits == commits);
        };
    deny("missing Prepared", 0, 0, [](auto& s, auto&) { s.record.attempts.clear(); });
    deny("retired Prepared", 0, 0, [](auto& s, auto&) {
        s.record.preparedTerminations.push_back({ "attempt", at, "PlanCancelled" });
        });
    deny("already claimed timestamp", 0, 0, [](auto& s, auto&) { s.record.attempts.back().dispatchClaimedAt = at; });
    deny("unresolved attempt", 0, 0, [](auto& s, auto&) {
        auto other = s.record.attempts.back();
        other.id = "other";
        other.approvalId = "prior";
        other.planId = "prior";
        other.status = AttemptStatus::Uncertain;
        other.dispatchClaimedAt = at - 1s;
        s.record.attempts.insert(s.record.attempts.begin(), other);
        });
    deny("wrong attempt revision", 0, 0, [](auto& s, auto&) { ++s.record.attempts.back().planRevision; });
    deny("another incident's attempt", 0, 0, [](auto& s, auto&) { s.record.attempts.back().incidentId = "other"; });
    deny("duplicate attempt", 0, 0, [](auto& s, auto&) {
        const auto copy = s.record.attempts.back();
        s.record.attempts.push_back(copy);
        });
    deny("rejected approval", 0, 0, [](auto& s, auto&) { s.record.incident.approvals.back().decision = ApprovalDecision::Reject; });
    deny("old approval", 0, 0, [](auto& s, auto&) { --s.record.incident.approvals.back().incidentRevision; });
    deny("expired plan", 0, 0, [](auto& s, auto&) { s.record.incident.plans.back().expiresAt = at; });
    deny("start path disabled", 0, 0, [](auto& s, auto& p) {
        s.record.incident.plans.back().action = ActionId::StartStoppedOwnedTarget;
        p.initial.state = p.finalRead.state = ProcessState::Exited;
        });
    deny("stale controller on reopen", 0, 0, [](auto&, auto& p) { p.initial.identity.controllerSessionId = "new"; });
    deny("CAS lost", 1, 0, [](auto& s, auto&) { s.refuseClaim = true; });
    deny("unavailable post-claim record", 1, 1, [](auto& s, auto&) { s.loseReadback = true; });
    deny("new generation after claim", 1, 1, [](auto&, auto& p) { ++p.finalRead.identity.generation; });
    deny("unknown ownership after claim", 1, 1, [](auto&, auto& p) { p.finalRead.state = ProcessState::Unknown; });
    deny("stale live read", 1, 1, [](auto&, auto& p) { p.finalRead.observedAt -= 1ms; });
    deny("mismatched receipt", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto&, auto& receipt) { receipt.attemptId = "other"; };
        });
    deny("old receipt version", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto&, auto& receipt) { --receipt.recordVersion; };
        });
    deny("receipt without committed Dispatching", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto& record, auto&) { record.attempts.back().status = AttemptStatus::Prepared; };
        });
    deny("receipt has no matching stored claim time", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto& record, auto&) { record.attempts.back().dispatchClaimedAt.reset(); };
        });
    deny("record unexpectedly retired after claim", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto& record, auto&) {
            record.preparedTerminations.push_back({ "attempt", at, "PlanExpired" });
            };
        });
    deny("wrong incident revision after claim", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto& record, auto&) { --record.incident.revision; };
        });
    deny("approval changed after claim", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto& record, auto&) { record.incident.approvals.back().decision = ApprovalDecision::Reject; };
        });
    deny("same key with substituted target and live read", 1, 1, [](auto& s, auto& p) {
        ++p.finalRead.identity.generation;
        s.afterCommit = [](auto& record, auto&) { ++record.incident.plans.back().expectedProcess.generation; };
        });
    deny("plan references replaced", 1, 1, [](auto& s, auto&) {
        s.afterCommit = [](auto& record, auto&) { record.incident.plans.back().evidenceRefs.clear(); };
        });

    {
        MemoryStore store;
        ProcessSpy spy(store);
        RepairExecutor executor(spy, store, policy, clock);
        const bool ready = prepare(store);
        const auto expired = executor.executeOnce("stop", "approval", "attempt", "incident", SteadyTime::clock::now());
        check("expired deadline", ready && error(expired) && !store.claims && !spy.mutations);
        check("one ordered dispatch, no recovery", applied(run(executor)) && !spy.outOfOrder &&
            spy.stops == 1 && spy.mutations == 1 && store.commits == 1 &&
            store.record.incident.status == IncidentStatus::Executing && store.record.verifications.empty());
        check("duplicate caller", error(run(executor)) && spy.mutations == 1 && store.claims == 1);

        MemoryStore reopened;
        reopened.record = store.record;
        reopened.archived = store.archived;
        reopened.preparedConfirmed = true;
        ProcessSpy fresh(reopened);
        RepairExecutor restarted(fresh, reopened, policy, clock);
        check("reopened claimed snapshot", error(run(restarted)) && !fresh.mutations && !reopened.claims);
        if (!reopened.archived) return 1;
        rivive::rs25::PostClaimRevalidationInput replay{
            { reopened.record.incident, reopened.record.recordVersion, 7, reopened.record.attempts, true },
            "attempt", "stop", 2, "approval",{ *reopened.archived, true },{ fresh.finalRead, true }, at };
        const auto original = rivive::rs25::revalidateAfterConfirmedClaim(replay);
        replay.dispatchReceipt.confirmedInCurrentCycle = false;
        const auto historical = rivive::rs25::revalidateAfterConfirmedClaim(replay);
        check("same receipt loses authority on reopen", original.valid && !historical.valid &&
            !historical.validatedTarget && !historical.validatedAction && !fresh.mutations);
    }
    {
        MemoryStore store;
        ProcessSpy spy(store);
        const bool ready = prepare(store);
        RepairExecutor executor(spy, store, policy, [&] { return store.commits ? at + 5s : at; });
        const auto expired = run(executor);
        check("plan expires between claim and dispatch", ready && error(expired) &&
            std::get<Error>(expired).code == ErrorCode::OutcomeUncertain &&
            error(run(executor)) && store.claims == 1 && !spy.mutations);
    }
    {
        MemoryStore store;
        ProcessSpy spy(store);
        RepairExecutor executor(spy, store, policy, clock);
        const bool ready = prepare(store);
        store.loseClaimAck = true;
        const auto result = run(executor);
        store.loseClaimAck = false;
        RepairExecutor restarted(spy, store, policy, clock);
        check("lost claim acknowledgement never replays", ready && error(result) &&
            std::get<Error>(result).code == ErrorCode::OutcomeUncertain && error(run(executor)) &&
            error(run(restarted)) && store.commits == 1 && store.claims == 1 && !spy.mutations);
    }
    const auto uncertain = [&](const char* name, const auto& inject) {
        MemoryStore store;
        ProcessSpy spy(store);
        RepairExecutor executor(spy, store, policy, clock);
        const bool ready = prepare(store);
        inject(spy);
        const auto result = run(executor);
        const auto* value = std::get_if<ExecutionResult>(&result);
        check(name, ready && value && value->outcome == ExecutionOutcome::Uncertain &&
            !value->resultingProcess && error(run(executor)) && spy.mutations == 1 && !spy.outOfOrder &&
            store.claims == 1 && store.record.incident.status == IncidentStatus::Executing);
        };
    uncertain("lost command result", [](auto& p) { p.loseResponse = true; });
    uncertain("command succeeded but still running", [](auto& p) { p.effect = p.initial; });
    uncertain("unrelated exit", [](auto& p) { ++p.effect.identity.generation; });
    uncertain("exit without stop provenance", [](auto& p) { p.effect.controllerRequestedStop = false; });

    {
        MemoryStore store;
        ProcessSpy spy(store);
        RepairExecutor executor(spy, store, policy, clock);
        const bool ready = prepare(store);
        store.afterCommit = [](IncidentRecord& record, DispatchReceipt&) {
            record.incident.plans.back().evidenceRefs = { "live" };
            record.incident.evidence.clear();
            };
        const auto result = run(executor);
        const auto* value = std::get_if<ExecutionResult>(&result);
        check("missing evidence with evidenceRefs after claim is Uncertain without retry",
            ready && value && value->outcome == ExecutionOutcome::Uncertain &&
            !value->resultingProcess && error(run(executor)) && spy.mutations == 1 &&
            !spy.outOfOrder && store.claims == 1 && store.commits == 1);
    }
    {
        MemoryStore store;
        ProcessSpy spy(store);
        RepairExecutor executor(spy, store, policy, clock);
        const bool ready = prepare(store);
        store.afterCommit = [](IncidentRecord& record, DispatchReceipt&) {
            ++record.incident.plans.back().expectedProcess.generation;
            };
        const auto result = run(executor);
        const auto* value = std::get_if<ExecutionResult>(&result);
        check("mutated ProcessIdentity.generation with same id is Uncertain without retry",
            ready && value && value->outcome == ExecutionOutcome::Uncertain &&
            !value->resultingProcess && error(run(executor)) && spy.mutations == 1 &&
            !spy.outOfOrder && store.claims == 1 && store.commits == 1);
    }

    {
        MemoryStore store;
        const bool ready = prepare(store);
        store.race = true;
        ProcessSpy first(store), second(store);
        RepairExecutor a(first, store, policy, clock), b(second, store, policy, clock);
        Result<ExecutionResult> left = unsupportedCall, right = unsupportedCall;
        std::thread one([&] { left = run(a); });
        std::thread two([&] { right = run(b); });
        one.join();
        two.join();
        check("concurrent claimants dispatch once", ready && store.claims == 2 && store.commits == 1 &&
            first.mutations + second.mutations == 1 && !first.outOfOrder && !second.outOfOrder &&
            ((applied(left) && error(right)) || (applied(right) && error(left))));
    }
    std::cout << "Isolated dispatch: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
}
