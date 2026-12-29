#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sqlite3.h>

#include "OwnedDiagnosisBridge.h"
#include "PlanPolicyTestProof.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace rivive::p3_draft;
using namespace rivive::rs25;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

UtcTime now() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
}

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

template<class T>
T value(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->sanitizedMessage);
    return std::get<T>(std::move(result));
}

using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

Connection openDatabase(const fs::path& path, int flags) {
    sqlite3* raw = nullptr;
    const auto status = sqlite3_open_v2(path.u8string().c_str(), &raw, flags, nullptr);
    Connection connection(raw, sqlite3_close);
    require(status == SQLITE_OK, "Cannot open the temporary test database");
    return connection;
}

void createFixture(const fs::path& path, bool brokenReference) {
    const auto writer = openDatabase(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    const char* schema =
        "PRAGMA foreign_keys=OFF;"
        "CREATE TABLE rooms(id INTEGER PRIMARY KEY);"
        "CREATE TABLE bookings(room_id INTEGER REFERENCES rooms(id));"
        "INSERT INTO rooms VALUES(1);";
    require(sqlite3_exec(writer.get(), schema, nullptr, nullptr, nullptr) == SQLITE_OK, "Fixture schema failed");
    const char* row = brokenReference ? "INSERT INTO bookings VALUES(2)" : "INSERT INTO bookings VALUES(1)";
    require(sqlite3_exec(writer.get(), row, nullptr, nullptr, nullptr) == SQLITE_OK, "Fixture insert failed");
}

std::string readFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "Cannot inspect the fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// These checks exercise the bridge with a real, closed, single-writer fixture.
// Full repository dispatch and the application verifier have separate owners.
DatabaseCheck inspectFixture(const fs::path& path, const ProcessObservation& stopped) {
    require(stopped.controllerRequestedStop && stopped.state == ProcessState::Exited, "Target still active");
    const auto bytes = readFile(path);
    const auto db = openDatabase(path, SQLITE_OPEN_READONLY);
    require(sqlite3_db_readonly(db.get(), "main") == 1, "SQLite opened a writable connection");
    sqlite3_stmt* raw = nullptr;
    require(sqlite3_prepare_v2(db.get(), "PRAGMA integrity_check", -1, &raw, nullptr) == SQLITE_OK,
            "Cannot prepare integrity check");
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
    require(sqlite3_step(stmt.get()) == SQLITE_ROW && sqlite3_column_type(stmt.get(), 0) == SQLITE_TEXT &&
            std::string(reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0))) == "ok" &&
            sqlite3_step(stmt.get()) == SQLITE_DONE, "Integrity check failed");
    stmt.reset();
    require(sqlite3_prepare_v2(db.get(), "PRAGMA foreign_key_check", -1, &raw, nullptr) == SQLITE_OK,
            "Cannot prepare foreign key check");
    stmt.reset(raw);
    const int status = sqlite3_step(stmt.get());
    require(status == SQLITE_ROW || status == SQLITE_DONE, "Foreign key check failed to run");
    require(bytes == readFile(path), "Fixture contents changed during read-only inspection");
    return {CheckOutcome::Passed, status == SQLITE_DONE ? CheckOutcome::Passed : CheckOutcome::Failed,
            true, now(), "fixture", stopped.identity, path.u8string()};
}

void verifyPostStop(const fs::path& directory, bool brokenReference) {
    std::vector<wchar_t> buffer(32768);
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    require(length && length < buffer.size(), "Missing test executable");
    const auto path = directory / (brokenReference ? "invalid.sqlite" : "valid.sqlite");
    createFixture(path, brokenReference);
    const auto key = path.u8string();
    const auto worker = fs::path(std::wstring(buffer.data(), length)).u8string();
    const TargetConfiguration config{"RS25 fixture", worker, {"--worker"}, directory.u8string(), key, 18089};
    WindowsOwnedDemoProcess owner(config, "test-controller");
    WindowsConnectionObserver connections;
    PlanPolicy policy(config);
    OwnedDiagnosisBridge bridge(owner, connections, policy);
    const auto target = value(owner.start(SteadyTime::clock::now() + 5s));
    const auto running = value(owner.observe());
    require(running.state == ProcessState::Running, "Missing live worker");
    const auto created = running.observedAt;
    RepairPlan stop{"stop", "fixture", 1, ActionId::ForceStopOwnedTarget, target,
                          {"running"}, created, created + 1min, "fixture stop"};
    const Approval approval{"stop-ok", stop.id, 1, stop.incidentId, 4, ApprovalDecision::Approve,
                            created, "test operator"};
    Incident incident{stop.incidentId, 4, IncidentStatus::AwaitingApproval, IncidentKind::HttpErrorResponse,
                      created, {Evidence{"running", running.observedAt, EvidenceKind::Process, running}},
                      {stop}, {approval}, {}};
    // A live process alone cannot justify this automatic P02 proposal.
    const auto incomplete = policy.revalidate(stop, approval, incident, running, now());
    require(std::holds_alternative<Error>(incomplete) && std::get<Error>(incomplete).code == ErrorCode::Stale,
            "Process-only evidence permitted a stop");
    rs13_test::supplyProof(incident, stop, config.loopbackPort);
    incident.plans.back() = stop;
    const auto beforeStop = value(owner.observe());
    value(policy.revalidate(stop, approval, incident, beforeStop, now()));
    // The fixture owns this child and stops it to establish the test precondition.
    value(owner.forceStop(target, SteadyTime::clock::now() + 5s));
    const auto stopped = value(owner.observe());
    require(stopped.state == ProcessState::Exited && stopped.controllerRequestedStop, "Stop unconfirmed");
    incident.status = IncidentStatus::NeedsReview;
    incident.revision = 6;
    incident.evidence.push_back({"stopped", stopped.observedAt, EvidenceKind::Process, stopped});
    const auto audit = inspectFixture(path, stopped);
    const auto proposeFromRecord = [&](const Incident& source, const DatabaseCheck& check,
                                       bool writersStopped = true, Version revision = 2) {
        const auto at = now();
        return bridge.proposePostStopStart(source, target, key, check, writersStopped, created - 1s,
                                           at, "restart", revision, at + 1min);
    };
    const auto propose = [&](Incident source, const DatabaseCheck& check,
                             bool writersStopped = true, Version revision = 2) {
        source.evidence.push_back({"audit", check.checkedAt, EvidenceKind::Database, check});
        return proposeFromRecord(source, check, writersStopped, revision);
    };
    if (brokenReference) {
        require(audit.foreignKeys == CheckOutcome::Failed && std::holds_alternative<Error>(propose(incident, audit)),
                "Foreign key violation permitted restart");
    } else {
        require(audit.foreignKeys == CheckOutcome::Passed, "Valid fixture failed");
        for (const auto outcome : {CheckOutcome::Failed, CheckOutcome::Inconclusive, CheckOutcome::NotRun}) {
            auto bad = audit;
            bad.integrity = outcome;
            require(std::holds_alternative<Error>(propose(incident, bad)), "Incomplete audit permitted restart");
        }
        auto mismatch = audit;
        mismatch.checkedGeneration.creationToken += "-wrong";
        require(std::holds_alternative<Error>(propose(incident, mismatch)), "Wrong generation permitted restart");
        mismatch = audit;
        mismatch.configuredDatabaseKey += "-wrong";
        require(std::holds_alternative<Error>(propose(incident, mismatch)), "Wrong DB permitted restart");
        mismatch = audit;
        mismatch.checkedAt = stopped.observedAt - 1ms;
        require(std::holds_alternative<Error>(propose(incident, mismatch)), "Pre-stop audit permitted restart");
        require(std::holds_alternative<Error>(propose(incident, audit, false)), "Possible writer permitted restart");
        require(std::holds_alternative<Error>(propose(incident, audit, true, 1)), "Reused plan revision accepted");
        auto missing = incident;
        missing.evidence.pop_back();
        require(std::holds_alternative<Error>(propose(missing, audit)), "Missing stop confirmation accepted");
        missing = incident;
        missing.approvals.clear();
        require(std::holds_alternative<Error>(propose(missing, audit)), "Missing stop approval accepted");
        require(std::holds_alternative<Error>(proposeFromRecord(incident, audit)),
                "Unrecorded database check permitted restart");
        incident.evidence.push_back({"audit", audit.checkedAt, EvidenceKind::Database, audit});
        auto changed = incident;
        std::get<DatabaseCheck>(changed.evidence.back().observation).configuredDatabaseKey += "-wrong";
        require(std::holds_alternative<Error>(proposeFromRecord(changed, audit)),
                "Stored check for another database permitted restart");
        changed = incident;
        changed.evidence.back().observedAt -= 1ms;
        require(std::holds_alternative<Error>(proposeFromRecord(changed, audit)),
                "Conflicting stored timestamp permitted restart");
        changed = incident;
        std::iter_swap(changed.evidence.end() - 1, changed.evidence.end() - 2);
        require(std::holds_alternative<Error>(proposeFromRecord(changed, audit)),
                "Audit recorded before stop evidence permitted restart");
        changed = incident;
        auto later = audit;
        later.foreignKeys = CheckOutcome::Failed;
        changed.evidence.push_back({"later", later.checkedAt, EvidenceKind::Database, later});
        require(std::holds_alternative<Error>(proposeFromRecord(changed, audit)),
                "Superseded positive check permitted restart");
        changed = incident;
        changed.evidence.back().id = "stopped";
        require(std::holds_alternative<Error>(proposeFromRecord(changed, audit)),
                "Ambiguous evidence IDs permitted restart");
        for (const auto state : {IncidentStatus::Detected, IncidentStatus::Diagnosing,
                                 IncidentStatus::AwaitingApproval, IncidentStatus::Executing,
                                 IncidentStatus::Verifying, IncidentStatus::Recovered,
                                 IncidentStatus::Declined, IncidentStatus::Unresolved}) {
            changed = incident;
            changed.status = state;
            require(std::holds_alternative<Error>(proposeFromRecord(changed, audit)),
                    "Post-stop start proposed outside NeedsReview");
        }
        const auto start = value(proposeFromRecord(incident, audit));
        require(start.action == ActionId::StartStoppedOwnedTarget && start.id != stop.id &&
                start.evidenceRefs == std::vector<EvidenceId>{"stopped", "audit"}, "Invalid restart proposal");
        incident.status = IncidentStatus::AwaitingApproval;
        ++incident.revision;
        incident.plans.push_back(start);
        require(std::holds_alternative<Error>(policy.revalidate(start, approval, incident, stopped, now())),
                "Original approval authorized a different action");
        Approval fresh{"start-ok", start.id, start.revision, incident.id, incident.revision,
                       ApprovalDecision::Approve, now(), "test operator"};
        auto recycled = fresh;
        recycled.id = approval.id;
        require(std::holds_alternative<Error>(policy.revalidate(start, recycled, incident, stopped, now())),
                "Recycled approval identity accepted");
        const auto beforeStart = value(owner.observe());
        value(policy.revalidate(start, fresh, incident, beforeStart, now()));
        changed = incident;
        changed.evidence.push_back({"later", later.checkedAt, EvidenceKind::Database, later});
        ++changed.revision;
        auto renewed = fresh;
        renewed.incidentRevision = changed.revision;
        renewed.decidedAt = now();
        require(std::holds_alternative<Error>(policy.revalidate(start, renewed, changed, stopped, now())),
                "Later failed database check did not invalidate the awaiting plan");
        changed = incident;
        changed.evidence.pop_back();
        require(std::holds_alternative<Error>(policy.revalidate(start, fresh, changed, stopped, now())),
                "Approval without the stored database evidence passed pre-claim revalidation");
    }
    const auto finalObservation = value(owner.observe());
    require(finalObservation.state == ProcessState::Exited &&
            finalObservation.identity.generation == target.generation, "Unexpected automatic start");
    std::cout << "PASS read-only SQLite " << (brokenReference ? "foreign key refusal" : "fresh approval gate")
              << ", worker remains stopped\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--worker") {
        std::this_thread::sleep_for(std::chrono::seconds{15});
        return 0;
    }
    if (argc != 1) return 2;
    try {
        const auto dir = fs::temp_directory_path() /
            ("rs25-post-stop-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
        require(fs::create_directory(dir), "Cannot create a unique fixture directory");
        verifyPostStop(dir, false);
        verifyPostStop(dir, true);
        fs::remove(dir / "valid.sqlite");
        fs::remove(dir / "invalid.sqlite");
        fs::remove(dir);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
