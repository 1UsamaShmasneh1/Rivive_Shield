#include "IncidentJsonCodecInternal.h"
#include "IncidentSqliteOpenValidation.h"
#include "IncidentSqliteTestSchema.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace codec = ::rivive::rs24::incident_codec_detail;
namespace sqlite_testing = ::rivive::rs24::incident_sqlite_testing;
namespace p3 = ::rivive::p3_draft;
namespace {

void Require(bool condition, const char* message) {
	if (!condition) throw std::runtime_error(message);
}

class TemporaryDirectory final {
public:
	TemporaryDirectory() {
		const auto base = std::filesystem::temp_directory_path();
		std::random_device random;
		for (int attempt = 0; attempt != 64; ++attempt) {
			path_ = base / ("rs24-incident-history-roundtrip-" +
				std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
				"-" + std::to_string(random()));
			std::error_code error;
			if (std::filesystem::create_directory(path_, error)) return;
			if (error && error != std::errc::file_exists) {
				throw std::filesystem::filesystem_error("create isolated history test directory", path_, error);
			}
		}
		throw std::runtime_error("could not create unique temporary history test directory");
	}

	~TemporaryDirectory() {
		std::error_code error;
		std::filesystem::remove_all(path_, error);
	}

	const std::filesystem::path& path() const noexcept { return path_; }

private:
	std::filesystem::path path_;
};

[[noreturn]] void ThrowSqlite(sqlite3* database, const char* operation, int result) {
	const char* detail = database ? sqlite3_errmsg(database) : sqlite3_errstr(result);
	throw std::runtime_error(std::string(operation) + ": " + (detail ? detail : "unknown SQLite error"));
}

void CheckSqlite(sqlite3* database, int result, const char* operation) {
	if (result != SQLITE_OK) ThrowSqlite(database, operation, result);
}

class Statement final {
public:
	Statement(sqlite3* database, const char* sql) : database_(database) {
		const int result = sqlite3_prepare_v2(database_, sql, -1, &statement_, nullptr);
		if (result != SQLITE_OK) {
			if (statement_) sqlite3_finalize(statement_);
			statement_ = nullptr;
			ThrowSqlite(database_, "prepare test statement", result);
		}
	}

	~Statement() {
		if (statement_) sqlite3_finalize(statement_);
	}

	Statement(const Statement&) = delete;
	Statement& operator=(const Statement&) = delete;

	sqlite3_stmt* get() const noexcept { return statement_; }

	void BindText(int index, std::string_view value) {
		CheckSqlite(database_, sqlite3_bind_text(statement_, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT),
			"bind test text");
	}

	void BindInt64(int index, sqlite3_int64 value) {
		CheckSqlite(database_, sqlite3_bind_int64(statement_, index, value), "bind test integer");
	}

private:
	sqlite3* database_;
	sqlite3_stmt* statement_ = nullptr;
};

class Transaction final {
public:
	explicit Transaction(sqlite3* database) : database_(database) {
		char* error = nullptr;
		const int result = sqlite3_exec(database_, "BEGIN IMMEDIATE", nullptr, nullptr, &error);
		if (result != SQLITE_OK) {
			const std::string detail = error ? error : sqlite3_errmsg(database_);
			sqlite3_free(error);
			throw std::runtime_error("begin synthetic history transaction: " + detail);
		}
	}

	~Transaction() {
		if (active_ && sqlite3_get_autocommit(database_) == 0) {
			sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
		}
	}

	void Commit() {
		char* error = nullptr;
		const int result = sqlite3_exec(database_, "COMMIT", nullptr, nullptr, &error);
		if (result != SQLITE_OK) {
			const std::string detail = error ? error : sqlite3_errmsg(database_);
			sqlite3_free(error);
			throw std::runtime_error("commit synthetic history transaction: " + detail);
		}
		Require(sqlite3_get_autocommit(database_) != 0, "COMMIT did not end the history transaction");
		active_ = false;
	}

private:
	sqlite3* database_;
	bool active_ = true;
};

int StepDone(sqlite3* database, Statement& statement, const char* operation) {
	const int result = sqlite3_step(statement.get());
	if (result != SQLITE_DONE) ThrowSqlite(database, operation, result);
	return result;
}

p3::UtcTime At(std::int64_t milliseconds) {
	return p3::UtcTime{std::chrono::milliseconds{milliseconds}};
}

p3::IncidentRecord SyntheticRecord(std::uint64_t version) {
	const std::string incidentId = "incident-roundtrip-01";
	const p3::ProcessIdentity process{"session-test", 4, 812, "creation-test-token"};
	const auto processEvidenceTime = At(1740000000100);
	const p3::Evidence evidenceZeta{
		"evidence-zeta", processEvidenceTime, p3::EvidenceKind::Process,
		p3::ProcessObservation{process, p3::ProcessState::Exited, processEvidenceTime, std::uint32_t{17}, false}};
	const p3::Evidence evidenceAlpha{
		"evidence-alpha", At(1740000000200), p3::EvidenceKind::Failure,
		p3::Error{p3::ErrorCode::StorageUnavailable, "synthetic storage observation"}};
	const p3::Evidence evidenceMu{
		"evidence-mu", At(1740000000300), p3::EvidenceKind::Failure,
		p3::Error{p3::ErrorCode::LimitExceeded, "synthetic observation limit"}};

	p3::RepairPlan planZeta{
		"plan-zeta", incidentId, 3, p3::ActionId::StartStoppedOwnedTarget, process,
		{"evidence-mu", "evidence-zeta"}, At(1740000000400), At(1740000600400), "synthetic plan zeta"};
	p3::RepairPlan planAlpha{
		"plan-alpha", incidentId, 1, p3::ActionId::ForceStopOwnedTarget, process,
		{"evidence-alpha", "evidence-mu"}, At(1740000000500), At(1740000600500), "synthetic plan alpha"};

	p3::Approval approvalZeta{
		"approval-zeta", "plan-zeta", 3, incidentId, 1, p3::ApprovalDecision::Approve,
		At(1740000000600), "synthetic operator zeta"};
	p3::Approval approvalAlpha{
		"approval-alpha", "plan-alpha", 1, incidentId, 1, p3::ApprovalDecision::Reject,
		At(1740000000700), "synthetic operator alpha"};

	p3::RuleAudit auditZeta{"rules-zeta", std::string("rule-zeta"),
		{"evidence-mu", "evidence-alpha", "evidence-zeta"}, At(1740000000800)};
	p3::RuleAudit auditAlpha{"rules-alpha", std::nullopt,
		{"evidence-zeta", "evidence-mu"}, At(1740000000900)};

	p3::Incident incident{
		incidentId, version, p3::IncidentStatus::NeedsReview, p3::IncidentKind::DatabaseCheckFailed,
		At(1740000000000), {evidenceZeta, evidenceAlpha, evidenceMu},
		{planZeta, planAlpha}, {approvalZeta, approvalAlpha}, {auditZeta, auditAlpha}};

	p3::VerificationBatch verification{
		"attempt-synthetic", p3::CheckOutcome::Inconclusive, p3::CheckOutcome::Failed,
		p3::CheckOutcome::NotRun, {evidenceMu, evidenceAlpha, evidenceZeta}};
	return {version, std::move(incident), {}, {}, {}, {std::move(verification)}, {"event-zeta", "event-alpha"}};
}

sqlite_testing::TestOnlySchemaIdentity SchemaIdentity() {
	return sqlite_testing::CreateTestOnlySchemaIdentity(sqlite_testing::kReviewSchemaSqlForTesting, 1);
}

void InsertParent(sqlite3* database, const p3::IncidentRecord& record) {
	Statement insert(database,
		"INSERT INTO incidents(incident_id, target_key, record_version, incident_revision, status, kind, detected_at_ms, closed_at_ms, unresolved_effects) "
		"VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, NULL, 0)");
	insert.BindText(1, record.incident.id);
	insert.BindText(2, "synthetic-target-key");
	insert.BindInt64(3, static_cast<sqlite3_int64>(record.recordVersion));
	insert.BindInt64(4, static_cast<sqlite3_int64>(record.incident.revision));
	insert.BindText(5, "NeedsReview");
	insert.BindText(6, "DatabaseCheckFailed");
	insert.BindInt64(7, record.incident.detectedAt.time_since_epoch().count());
	StepDone(database, insert, "insert synthetic Incident parent");
	Require(sqlite3_changes(database) == 1, "Incident parent insert did not affect exactly one row");
}

void InsertHistory(sqlite3* database, std::string_view incidentId, std::uint64_t version,
	std::int64_t committedAt, std::string_view bytes) {
	Statement insert(database,
		"INSERT INTO record_history(incident_id, record_version, committed_at_ms, canonical_record_json) "
		"VALUES(?1, ?2, ?3, ?4)");
	insert.BindText(1, incidentId);
	insert.BindInt64(2, static_cast<sqlite3_int64>(version));
	insert.BindInt64(3, committedAt);
	insert.BindText(4, bytes);
	StepDone(database, insert, "insert immutable synthetic record_history snapshot");
	Require(sqlite3_changes(database) == 1, "history insert did not affect exactly one row");
}

void UpdateParentVersion(sqlite3* database, std::string_view incidentId) {
	Statement update(database,
		"UPDATE incidents SET record_version=2, incident_revision=2 WHERE incident_id=?1 AND record_version=1");
	update.BindText(1, incidentId);
	StepDone(database, update, "advance synthetic Incident parent version");
	Require(sqlite3_changes(database) == 1, "parent version update did not match exactly one version-1 row");
}

struct HistoryRow final {
	std::string incidentId;
	sqlite3_int64 version = 0;
	sqlite3_int64 committedAt = 0;
	std::string bytes;
};

std::string ColumnText(sqlite3_stmt* statement, int column) {
	Require(sqlite3_column_type(statement, column) == SQLITE_TEXT, "expected SQLite TEXT column");
	const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(statement, column));
	const int length = sqlite3_column_bytes(statement, column);
	Require(data != nullptr || length == 0, "SQLite text pointer is unexpectedly null");
	return std::string(data ? data : "", static_cast<std::size_t>(length));
}

std::vector<HistoryRow> ReadHistory(sqlite3* database) {
	Statement query(database,
		"SELECT incident_id, record_version, committed_at_ms, canonical_record_json "
		"FROM record_history ORDER BY record_version");
	std::vector<HistoryRow> rows;
	for (;;) {
		const int result = sqlite3_step(query.get());
		if (result == SQLITE_DONE) break;
		if (result != SQLITE_ROW) ThrowSqlite(database, "read ordered history snapshots", result);
		Require(sqlite3_column_type(query.get(), 1) == SQLITE_INTEGER &&
			sqlite3_column_type(query.get(), 2) == SQLITE_INTEGER, "history version/timestamp storage type is not INTEGER");
		rows.push_back({ColumnText(query.get(), 0), sqlite3_column_int64(query.get(), 1),
			sqlite3_column_int64(query.get(), 2), ColumnText(query.get(), 3)});
	}
	return rows;
}

void VerifyNestedOrder(const p3::IncidentRecord& record) {
	Require(record.incident.evidence.size() == 3 && record.incident.evidence[0].id == "evidence-zeta" &&
		record.incident.evidence[1].id == "evidence-alpha" && record.incident.evidence[2].id == "evidence-mu",
		"Incident evidence order changed");
	Require(record.incident.plans.size() == 2 && record.incident.plans[0].id == "plan-zeta" &&
		record.incident.plans[1].id == "plan-alpha", "plan vector order changed");
	Require(record.incident.plans[0].evidenceRefs == std::vector<p3::EvidenceId>{"evidence-mu", "evidence-zeta"},
		"first plan evidenceRefs ordering changed");
	Require(record.incident.plans[1].evidenceRefs == std::vector<p3::EvidenceId>{"evidence-alpha", "evidence-mu"},
		"second plan evidenceRefs ordering changed");
	Require(record.incident.approvals.size() == 2 && record.incident.approvals[0].id == "approval-zeta" &&
		record.incident.approvals[1].id == "approval-alpha", "approval vector order changed");
	Require(record.incident.ruleAudits.size() == 2 && record.incident.ruleAudits[0].rulesetVersion == "rules-zeta" &&
		record.incident.ruleAudits[1].rulesetVersion == "rules-alpha", "rule audit vector order changed");
	Require(record.incident.ruleAudits[0].evidenceRefs ==
		std::vector<p3::EvidenceId>{"evidence-mu", "evidence-alpha", "evidence-zeta"},
		"first rule audit evidenceRefs ordering changed");
	Require(record.incident.ruleAudits[1].evidenceRefs ==
		std::vector<p3::EvidenceId>{"evidence-zeta", "evidence-mu"}, "second rule audit evidenceRefs ordering changed");
	Require(record.verifications.size() == 1 && record.verifications[0].evidence.size() == 3 &&
		record.verifications[0].evidence[0].id == "evidence-mu" &&
		record.verifications[0].evidence[1].id == "evidence-alpha" &&
		record.verifications[0].evidence[2].id == "evidence-zeta", "nested verification evidence order changed");
	Require(record.acceptedEventIds.size() >= 2 && record.acceptedEventIds[0] == "event-zeta" &&
		record.acceptedEventIds[1] == "event-alpha", "accepted event vector order changed");
}

void TestHistoryRoundTrip() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "history-roundtrip.sqlite";
	const auto identity = SchemaIdentity();
	sqlite_testing::InitializeNewForTesting(path, identity, sqlite_testing::kReviewSchemaSqlForTesting);

	auto versionOne = SyntheticRecord(1);
	auto versionTwo = versionOne;
	versionTwo.recordVersion = 2;
	versionTwo.incident.revision = 2;
	versionTwo.acceptedEventIds.push_back("event-added-in-version-2");
	VerifyNestedOrder(versionOne);
	VerifyNestedOrder(versionTwo);
	const std::string bytesOne = codec::Encode(versionOne);
	const std::string bytesTwo = codec::Encode(versionTwo);
	Require(bytesOne != bytesTwo, "versioned records did not produce distinct canonical snapshots");

	{
		auto database = sqlite_testing::OpenExisting(path, identity);
		sqlite3* handle = database.nativeHandle();
		{
			Transaction transaction(handle);
			InsertParent(handle, versionOne);
			InsertHistory(handle, versionOne.incident.id, versionOne.recordVersion, 1740000001000, bytesOne);
			transaction.Commit();
		}
		const auto firstCommitRows = ReadHistory(handle);
		Require(firstCommitRows.size() == 1 && firstCommitRows[0].incidentId == versionOne.incident.id &&
			firstCommitRows[0].version == 1 && firstCommitRows[0].committedAt == 1740000001000 &&
			firstCommitRows[0].bytes == bytesOne, "first confirmed history COMMIT did not persist exact snapshot 1");
		{
			Transaction transaction(handle);
			UpdateParentVersion(handle, versionOne.incident.id);
			InsertHistory(handle, versionTwo.incident.id, versionTwo.recordVersion, 1740000002000, bytesTwo);
			transaction.Commit();
		}
		const auto rowsAfterSecondCommit = ReadHistory(handle);
		Require(rowsAfterSecondCommit.size() == 2 && rowsAfterSecondCommit[0].incidentId == firstCommitRows[0].incidentId &&
			rowsAfterSecondCommit[0].version == firstCommitRows[0].version &&
			rowsAfterSecondCommit[0].committedAt == firstCommitRows[0].committedAt &&
			rowsAfterSecondCommit[0].bytes == firstCommitRows[0].bytes,
			"second committed version modified the immutable first snapshot");
	}

	{
		auto reopened = sqlite_testing::OpenExisting(path, identity);
		const auto rows = ReadHistory(reopened.nativeHandle());
		Require(rows.size() == 2, "reopened history did not contain exactly two rows");
		Require(rows[0].incidentId == versionOne.incident.id && rows[0].version == 1 &&
			rows[0].committedAt == 1740000001000 && rows[0].bytes == bytesOne,
			"reopened version-1 snapshot identity, time, or bytes changed");
		Require(rows[1].incidentId == versionTwo.incident.id && rows[1].version == 2 &&
			rows[1].committedAt == 1740000002000 && rows[1].bytes == bytesTwo,
			"reopened version-2 snapshot identity, time, or bytes changed");
		const auto decodedOne = codec::Decode(rows[0].bytes);
		const auto decodedTwo = codec::Decode(rows[1].bytes);
		Require(codec::Encode(decodedOne) == bytesOne && codec::Encode(decodedTwo) == bytesTwo,
			"stored history did not survive exact Codec decode/encode round-trip");
		Require(decodedOne.recordVersion == 1 && decodedOne.incident.id == "incident-roundtrip-01" &&
			decodedTwo.recordVersion == 2 && decodedTwo.incident.id == "incident-roundtrip-01",
			"decoded history IDs or versions changed");
		VerifyNestedOrder(decodedOne);
		VerifyNestedOrder(decodedTwo);
		Require(decodedTwo.acceptedEventIds.size() == 3 && decodedTwo.acceptedEventIds[2] == "event-added-in-version-2",
			"version-2-only synthetic change was not retained");
	}
}

struct CorruptSnapshot final {
	std::string incidentId;
	sqlite3_int64 recordVersion = 0;
	sqlite3_int64 committedAt = 0;
	std::string bytes;
	bool operator==(const CorruptSnapshot& other) const {
		return incidentId == other.incidentId && recordVersion == other.recordVersion &&
			committedAt == other.committedAt && bytes == other.bytes;
	}
};

CorruptSnapshot ReadCorruptSnapshot(sqlite3* database) {
	Statement query(database,
		"SELECT incident_id, record_version, committed_at_ms, canonical_record_json FROM record_history");
	Require(sqlite3_step(query.get()) == SQLITE_ROW, "corrupt snapshot row is missing");
	Require(sqlite3_column_type(query.get(), 1) == SQLITE_INTEGER && sqlite3_column_type(query.get(), 2) == SQLITE_INTEGER,
		"corrupt snapshot numeric storage types changed");
	CorruptSnapshot row{ColumnText(query.get(), 0), sqlite3_column_int64(query.get(), 1),
		sqlite3_column_int64(query.get(), 2), ColumnText(query.get(), 3)};
	Require(sqlite3_step(query.get()) == SQLITE_DONE, "corrupt fixture contains unexpected extra history rows");
	return row;
}

void VerifyCorruptParentAndSchema(sqlite3* database, const p3::IncidentRecord& record) {
	Statement parent(database,
		"SELECT incident_id, target_key, record_version, incident_revision, status, kind, detected_at_ms, closed_at_ms, unresolved_effects FROM incidents");
	Require(sqlite3_step(parent.get()) == SQLITE_ROW && ColumnText(parent.get(), 0) == record.incident.id &&
		ColumnText(parent.get(), 1) == "synthetic-target-key" &&
		sqlite3_column_int64(parent.get(), 2) == 1 && sqlite3_column_int64(parent.get(), 3) == 1 &&
		ColumnText(parent.get(), 4) == "NeedsReview" && ColumnText(parent.get(), 5) == "DatabaseCheckFailed" &&
		sqlite3_column_int64(parent.get(), 6) == record.incident.detectedAt.time_since_epoch().count() &&
		sqlite3_column_type(parent.get(), 7) == SQLITE_NULL && sqlite3_column_int64(parent.get(), 8) == 0,
		"reopen/Decode attempt changed synthetic parent identity, fields, or version");
	Require(sqlite3_step(parent.get()) == SQLITE_DONE, "reopen/Decode attempt introduced another Incident parent");

	Statement marker(database, "SELECT singleton, version FROM incident_schema_version");
	Require(sqlite3_step(marker.get()) == SQLITE_ROW && sqlite3_column_int64(marker.get(), 0) == 1 &&
		sqlite3_column_int64(marker.get(), 1) == 1 && sqlite3_step(marker.get()) == SQLITE_DONE,
		"reopen/Decode attempt changed schema identity rows");
	Statement userVersion(database, "PRAGMA user_version");
	Require(sqlite3_step(userVersion.get()) == SQLITE_ROW && sqlite3_column_int64(userVersion.get(), 0) == 1 &&
		sqlite3_step(userVersion.get()) == SQLITE_DONE, "reopen/Decode attempt changed user_version");
}

void TestCorruptSnapshotPreserved() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "corrupt-snapshot.sqlite";
	const auto identity = SchemaIdentity();
	sqlite_testing::InitializeNewForTesting(path, identity, sqlite_testing::kReviewSchemaSqlForTesting);
	const auto record = SyntheticRecord(1);
	const std::string invalidJson = "{\"formatVersion\":1,\"recordVersion\":1,";
	{
		auto database = sqlite_testing::OpenExisting(path, identity);
		Transaction transaction(database.nativeHandle());
		InsertParent(database.nativeHandle(), record);
		InsertHistory(database.nativeHandle(), record.incident.id, record.recordVersion, 1740000001000, invalidJson);
		transaction.Commit();
	}

	CorruptSnapshot before{};
	{
		auto database = sqlite_testing::OpenExisting(path, identity);
		before = ReadCorruptSnapshot(database.nativeHandle());
		VerifyCorruptParentAndSchema(database.nativeHandle(), record);
		Require(before.incidentId == record.incident.id && before.recordVersion == 1 &&
			before.committedAt == 1740000001000 && before.bytes == invalidJson,
			"SQLite did not return the exact seeded malformed JSON snapshot");
		bool decodeRejected = false;
		try {
			(void)codec::Decode(before.bytes);
		} catch (const std::exception&) {
			decodeRejected = true;
		}
		Require(decodeRejected, "Codec accepted intentionally malformed history JSON");
	}

	{
		auto reopened = sqlite_testing::OpenExisting(path, identity);
		const auto after = ReadCorruptSnapshot(reopened.nativeHandle());
		Require(after == before, "reopen/Decode attempt changed or deleted corrupt snapshot identity, version, timestamp, or bytes");
		VerifyCorruptParentAndSchema(reopened.nativeHandle(), record);
	}
}

using Test = void (*)();
const std::pair<const char*, Test> kTests[] = {
	{"history_roundtrip", TestHistoryRoundTrip},
	{"history_corrupt_snapshot", TestCorruptSnapshotPreserved},
};

}

int main(int argc, char** argv) {
	if (argc != 3 || std::string_view(argv[1]) != "--case") {
		std::cerr << "usage: rs24_incident_sqlite_history_roundtrip_tests --case <name>\n";
		return 2;
	}
	const std::string_view selected(argv[2]);
	for (const auto& test : kTests) {
		if (selected != test.first) continue;
		try {
			test.second();
			std::cout << "PASS " << test.first << '\n';
			return 0;
		} catch (const std::exception& error) {
			std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
			return 1;
		}
	}
	std::cerr << "unknown test case: " << selected << '\n';
	return 2;
}
