#include "p3_draft.hpp"
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace rivive::p3_draft;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Store = SqliteIncidentRepository;
using Status = IncidentStatus;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class T>
T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->sanitizedMessage);
    return std::get<T>(std::move(result));
}

void conflict(const Result<SaveReceipt>& result) {
    const auto* error = std::get_if<Error>(&result);
    check(error && error->code == ErrorCode::Conflict, "Expected Conflict without a receipt");
}

SqliteConfiguration config(const fs::path& path, SqliteOpenMode mode = SqliteOpenMode::OpenExisting) {
    return {path.u8string(), 2s, mode};
}

UtcTime now() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
}

IncidentRecord seed(const std::string& id) {
    IncidentRecord r{};
    r.recordVersion = 1;
    auto& i = r.incident;
    i.id = id;
    i.revision = 1;
    i.status = Status::Detected;
    i.kind = IncidentKind::ProcessExited;
    i.detectedAt = now() - 3s;
    i.evidence.push_back({id + "-obs", i.detectedAt, EvidenceKind::Process,
        ProcessObservation{{"synthetic", 2, 3, "token"}, ProcessState::Exited, i.detectedAt, 1u, false}});
    r.acceptedEventIds.push_back(id + "-event");
    return r;
}

void append(Store& store, IncidentRecord& r, const char* event) {
    const auto v = r.recordVersion++;
    r.acceptedEventIds.push_back(event);
    auto receipt = take(store.save(r, v));
    check(receipt.incidentId == r.incident.id && receipt.recordVersion == v + 1, "Wrong append receipt");
}

void race(const fs::path& path, const fs::path& other) {
    std::string winner;
    {
        Store left(config(path, SqliteOpenMode::InitializeNew));
        Store right(config(other));
        check(fs::equivalent(path, other), "Distinct database files");
        // Hold both independent writers at the start of save.
        std::promise<void> ready, start;
        const auto go = start.get_future().share();
        const auto a = seed("left"), b = seed("right");
        auto writer = std::async(std::launch::async, [&] {
            ready.set_value();
            go.wait();
            return left.save(a, 0);
        });
        ready.get_future().wait();
        start.set_value();
        const auto y = right.save(b, 0);
        const auto x = writer.get();
        const bool first = std::holds_alternative<SaveReceipt>(x);
        const auto receipt = take(first ? x : y);
        conflict(first ? y : x);
        winner = first ? "left" : "right";
        check(receipt.incidentId == winner && receipt.recordVersion == 1, "Wrong insert receipt");
    }
    Store reopened(config(path));
    const auto active = take(reopened.loadPending());
    const auto history = take(reopened.history(0, 10));
    check(active.size() == 1 && history.size() == 1 && active[0].incident.id == winner &&
          history[0].incident.id == winner && history[0].recordVersion == 1 &&
          history[0].acceptedEventIds == std::vector<EventId>{winner + "-event"}, "Partial or duplicate insert");
    const auto loser = reopened.load(winner == "left" ? "right" : "left");
    check(std::holds_alternative<Error>(loser) && std::get<Error>(loser).code == ErrorCode::NotFound,
          "Losing incident persisted");
}

void lifecycle(const fs::path& path, const fs::path& other, std::string_view scenario) {
    {
        Store store(config(path, SqliteOpenMode::InitializeNew));
        auto r = seed("inc");
        auto& i = r.incident;
        const auto t = i.detectedAt;
        take(store.save(r, 0));
        i.status = Status::Diagnosing;
        ++i.revision;
        append(store, r, "diagnose");
        i.ruleAudits.push_back({"fixture", "RS25-R1", {"inc-obs"}, t + 1ms});
        ++i.revision;
        if (scenario == "closed") {
            i.status = Status::Unresolved;
            append(store, r, "close");
        } else {
            i.plans.push_back({"start", "inc", 1, ActionId::StartStoppedOwnedTarget,
                {"synthetic", 2, 3, "token"}, {"inc-obs"}, t + 1ms, t + 3min, "synthetic"});
            i.status = Status::AwaitingApproval;
            append(store, r, "plan");
            i.approvals.push_back({"approved", "start", 1, "inc", i.revision, ApprovalDecision::Approve,
                                   t + 2ms, "review"});
            r.attempts.push_back({"attempt", "inc", "start", 1, "approved", AttemptStatus::Prepared, t + 2ms, {}});
            append(store, r, "prepare");
            Store second(config(path));
            conflict(second.save(seed("while-prepared"), 0));
            take(store.claimDispatch("inc", "attempt", 4, now()));
            conflict(second.save(seed("while-dispatching"), 0));
            // Record a synthetic result only. This test never invokes an executor.
            auto executing = take(store.load("inc"));
            const bool uncertain = scenario == "uncertain";
            executing.incident.status = Status::NeedsReview;
            ++executing.incident.revision;
            executing.attempts[0].status = uncertain ? AttemptStatus::Uncertain : AttemptStatus::Failed;
            executing.executions.push_back({"attempt", uncertain ? ExecutionOutcome::Uncertain :
                ExecutionOutcome::KnownFailure, {}, Error{uncertain ? ErrorCode::OutcomeUncertain :
                ErrorCode::InternalError, "synthetic"}, now()});
            append(store, executing, "result");
        }
    }
    {
        Store second(config(other));
        auto next = second.save(seed("next"), 0);
        if (scenario == "closed") {
            const auto receipt = take(next);
            check(receipt.incidentId == "next" && receipt.recordVersion == 1, "New incident after closure");
        } else {
            conflict(next);
        }
    }
    Store reopened(config(path));
    const auto pending = take(reopened.loadPending());
    const auto history = take(reopened.history(0, 10));
    const auto prior = take(reopened.load("inc"));
    check(pending.size() == 1, "Incorrect active count");
    if (scenario == "closed") {
        check(prior.incident.status == Status::Unresolved && prior.recordVersion == 3 &&
              pending[0].incident.id == "next" && history.size() == 4, "Closed history or new incident lost");
    } else {
        const auto expected = scenario == "uncertain" ? AttemptStatus::Uncertain : AttemptStatus::Failed;
        check(prior.incident.status == Status::NeedsReview && prior.recordVersion == 6 &&
              prior.attempts.size() == 1 && prior.attempts[0].status == expected &&
              pending[0].incident.id == "inc" && history.size() == 6, "Review blocker lost");
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2) return 2;
        const std::string_view mode(argv[1]);
        if (mode != "same" && mode != "alias" && mode != "review" && mode != "uncertain" && mode != "closed")
            return 2;
        const auto dir = fs::temp_directory_path() / ("rs24-w16-" + std::string(mode) + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        check(fs::create_directory(dir), "Temporary directory unavailable");
        const auto path = dir / "incident.sqlite";
        const auto alias = dir / "." / path.filename();
        check(path.u8string() != alias.u8string(), "Alias lost its dot segment");
        if (mode == "same" || mode == "alias") race(path, mode == "same" ? path : alias);
        else lifecycle(path, alias, mode);
        fs::remove(path);
        fs::remove(dir);
        std::cout << "PASS W16 " << mode << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "W16 failed: " << e.what() << '\n';
        return 1;
    }
}
