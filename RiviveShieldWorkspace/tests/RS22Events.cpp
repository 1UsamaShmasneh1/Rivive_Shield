// Keep the test fixture in one translation unit. No change to the RS-13 test
// executable or the product. Only the owned process is simulated in this test.
#define main rs22_unused_rs13_entry
#include "../Diagnosis/PlanPolicyIntegrationTests.cpp"
#undef main

int main() {
    try {
        const auto dir = fs::temp_directory_path() /
            ("rs22-events-" + std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
        require(fs::create_directory(dir), "Fresh directory unavailable");
        const auto path = (dir / "incident.sqlite").u8string();
        const auto booking = dir / "booking.sqlite";
        createFixture(booking, false);
        {
            const TargetConfiguration config{"demo", "fixture.exe", {}, ".", booking.u8string(), 18090};
            const ProcessIdentity original{"session", 7, 3500, "old"};
            const auto at = utc() - 250ms;
            Target target({path, 1s, SqliteOpenMode::OpenExisting},
                          {original, ProcessState::Running, at, {}, false});
            target.scenario = Scenario::success;
            const Now clock = [at] { return at; };
            const PlanPolicy policy(config);
            const DatabaseVerifier db;
            SqliteIncidentRepository store({path, 1s, SqliteOpenMode::InitializeNew});
            DiagnosticAgent agent(policy, clock);
            RepairExecutor executor(target, store, policy, clock);
            RecoveryVerifier verifier(target, db, config, clock);
            const IncidentStateMachine machine;
            IncidentOrchestrator core(store, agent, executor, verifier, machine, clock, 8);
            take(core.reconcileAfterRestart());
            const auto send = [&](const char* id, Version expected, const auto& value) {
                take(core.enqueue({id, "incident", expected, at, value}));
                require(take(core.processPending(1, deadline())) == 1, id);
            };
            const auto refuse = [&](const char* id, Version rev, const auto& payload, ErrorCode code) {
                take(core.enqueue({id, "incident", rev, at, payload}));
                const auto r = core.processPending(1, deadline());
                const auto* e = std::get_if<Error>(&r);
                if (e) std::cout << id << " " << e->sanitizedMessage << "\n";
                require(e && e->code == code, id);
            };
            const FlowKey flow{"127.0.0.1", 54000, "127.0.0.1", config.loopbackPort};
            const auto response = [&](const char* key, std::uint64_t n) {
                return Evidence{key, at, EvidenceKind::Http, HttpObservation{
                    flow, n, HttpMethod::Get, HttpOutcome::Completed, 503u, 25ms, at, false,
                    ConnectionSnapshot{flow, at, at, original, Attribution::SnapshotCandidate}}};
            };
            send("one", 0, response("a", 1));
            send("two", 1, Evidence{"running", at, EvidenceKind::Process, target.current});
            send("three", 2, response("b", 2));
            send("diagnose", 3, ControlEvent{ControlEventKind::BeginDiagnosis, {}, "review"});
            const auto before = target.reopen().incident;
            const std::vector<EvidenceId> refs{"a", "b"};
            const auto diagnosis = take(rivive::rs25::buildProposal(
                {before, original, config.loopbackPort, config.bookingDatabasePath, at - 5s, at, refs, false, 2},
                "stop", 1, at + 1min,
                [&](const auto& p, const auto& i, auto t) { return policy.validate(p, i, t); }));
            require(diagnosis.proposedPlan.has_value(), "Positive control missing");
            const auto plan = *diagnosis.proposedPlan;
            take(policy.validate(plan, before, at));
            auto invalid = plan;
            invalid.action = static_cast<ActionId>(99);
            const auto result = policy.validate(invalid, before, at);
            require(denied(result) && std::get<Error>(result).code == ErrorCode::Unsupported,
                    "Unknown action not rejected");
            send("proposal", 4, diagnosis);
            const auto waiting = target.reopen();
            require(waiting.recordVersion == 5 && waiting.incident.status == S::AwaitingApproval,
                    "Not awaiting approval");
            const Approval yes{"vote", plan.id, plan.revision, "incident", 5, ApprovalDecision::Approve,
                               at, "operator"};
            take(policy.revalidate(plan, yes, waiting.incident, target.current, at));
            auto replaced = target.current;
            replaced.identity.creationToken = "same-pid-other-process";
            require(denied(policy.revalidate(plan, yes, waiting.incident, replaced, at)), "Reused PID");
            require(denied(policy.revalidate(plan, yes, waiting.incident, target.current, plan.expiresAt)),
                    "Expired plan");
            auto stale = yes;
            ++stale.planRevision;
            refuse("wrong-plan-version", 5, stale, ErrorCode::Conflict);
            refuse("late-at-wait", 4, diagnosis, ErrorCode::Stale);
            refuse("replayed-proposal", 5, diagnosis, ErrorCode::Conflict);
            require(target.reopen().recordVersion == 5 && target.reopen().incident.approvals.empty(),
                    "Stale input wrote state");
            std::cout << "PASS T05 unsupported action, replaced process, expiry and mismatched plan\n";
            auto no = yes;
            no.decision = ApprovalDecision::Reject;
            send("decline", 5, no);
            refuse("duplicate-decision", 5, no, ErrorCode::NotFound);
            refuse("opposite-decision", 5, yes, ErrorCode::NotFound);
            refuse("late-after-closure", 4, diagnosis, ErrorCode::NotFound);
            take(core.reconcileAfterRestart());
            refuse("late-after-reload", 4, diagnosis, ErrorCode::NotFound);
            const auto last = target.reopen();
            require(last.recordVersion == 6 && last.incident.revision == 6 &&
                    last.incident.status == S::Declined && last.incident.plans.size() == 1 &&
                    last.incident.approvals.size() == 1 &&
                    last.incident.approvals.front().decision == ApprovalDecision::Reject &&
                    last.attempts.empty() && last.executions.empty() && take(store.loadPending()).empty() &&
                    !target.starts && !target.stops && !target.reads, "Terminal state changed");
            std::cout << "PASS T11 v5 awaiting -> v6 declined; duplicate, opposite vote and late diagnosis "
                         "before/after reload refused; zero calls, attempts or pending incidents\n";
        }
        require(fs::remove(dir / "incident.sqlite") && fs::remove(booking) && fs::remove(dir),
                "Unexpected fixture output");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL RS-22 " << e.what() << "\n";
        return 1;
    }
}
