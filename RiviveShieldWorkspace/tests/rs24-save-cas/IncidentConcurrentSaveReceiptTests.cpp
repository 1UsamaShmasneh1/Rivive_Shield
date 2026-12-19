#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <sqlite3.h>

#include "IncidentJsonCodecInternal.h"
#include "p3_draft.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace p3 = rivive::p3_draft;
namespace codec = rivive::rs24::incident_codec_detail;
namespace fs = std::filesystem;

namespace {

constexpr char kIncidentId[] = "rs24-w14-w21-incident";
constexpr char kOriginalEventId[] = "rs24-w14-w21-seed-event";
constexpr char kOriginalEvidenceId[] = "rs24-w14-w21-seed-evidence";
constexpr DWORD kReadyTimeoutMs = 20000;
constexpr DWORD kStartTimeoutMs = 20000;
constexpr DWORD kWorkersTimeoutMs = 30000;
constexpr DWORD kVerifierTimeoutMs = 20000;
constexpr DWORD kCleanupTimeoutMs = 10000;

void Require(bool condition, const char* message) {
	if (!condition) throw std::runtime_error(message);
}

std::string ErrorCodeName(p3::ErrorCode code) {
	switch (code) {
	case p3::ErrorCode::InvalidArgument: return "InvalidArgument";
	case p3::ErrorCode::NotFound: return "NotFound";
	case p3::ErrorCode::Conflict: return "Conflict";
	case p3::ErrorCode::OverlapRejected: return "OverlapRejected";
	case p3::ErrorCode::Busy: return "Busy";
	case p3::ErrorCode::Unsupported: return "Unsupported";
	case p3::ErrorCode::NotOwner: return "NotOwner";
	case p3::ErrorCode::Stale: return "Stale";
	case p3::ErrorCode::Expired: return "Expired";
	case p3::ErrorCode::ApprovalRequired: return "ApprovalRequired";
	case p3::ErrorCode::StorageUnavailable: return "StorageUnavailable";
	case p3::ErrorCode::OutcomeUncertain: return "OutcomeUncertain";
	case p3::ErrorCode::LimitExceeded: return "LimitExceeded";
	case p3::ErrorCode::InternalError: return "InternalError";
	}
	throw std::runtime_error("unknown Incident ErrorCode");
}

p3::ErrorCode ParseErrorCode(std::string_view value) {
	for (const auto code : {p3::ErrorCode::InvalidArgument, p3::ErrorCode::NotFound,
		p3::ErrorCode::Conflict, p3::ErrorCode::OverlapRejected, p3::ErrorCode::Busy,
		p3::ErrorCode::Unsupported, p3::ErrorCode::NotOwner, p3::ErrorCode::Stale,
		p3::ErrorCode::Expired, p3::ErrorCode::ApprovalRequired, p3::ErrorCode::StorageUnavailable,
		p3::ErrorCode::OutcomeUncertain, p3::ErrorCode::LimitExceeded, p3::ErrorCode::InternalError}) {
		if (ErrorCodeName(code) == value) return code;
	}
	throw std::runtime_error("worker reported an unknown ErrorCode");
}

template<class T>
T Take(p3::Result<T> result, const char* operation) {
	if (const auto* error = std::get_if<p3::Error>(&result)) {
		throw std::runtime_error(std::string(operation) + " returned " + ErrorCodeName(error->code) + ": " + error->sanitizedMessage);
	}
	return std::get<T>(std::move(result));
}

class TemporaryDirectory final {
public:
	TemporaryDirectory() {
		static std::atomic<unsigned long long> sequence{0};
		const fs::path base = fs::temp_directory_path();
		for (unsigned attempt = 0; attempt < 64; ++attempt) {
			const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
				std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(sequence.fetch_add(1));
			path_ = base / (L"rs24-w14-w21-" + suffix);
			std::error_code error;
			if (fs::create_directory(path_, error)) return;
			if (error && error != std::errc::file_exists) {
				throw fs::filesystem_error("create isolated W14/W21 directory", path_, error);
			}
		}
		throw std::runtime_error("could not create a unique W14/W21 temporary directory");
	}

	~TemporaryDirectory() {
		if (!removed_) {
			std::error_code ignored;
			fs::remove_all(path_, ignored);
		}
	}

	TemporaryDirectory(const TemporaryDirectory&) = delete;
	TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

	const fs::path& path() const noexcept { return path_; }

	void Remove() {
		std::error_code error;
		fs::remove_all(path_, error);
		if (error) throw fs::filesystem_error("remove isolated W14/W21 directory", path_, error);
		removed_ = true;
	}

private:
	fs::path path_;
	bool removed_ = false;
};

class OwnedHandle final {
public:
	explicit OwnedHandle(HANDLE value = nullptr) noexcept : value_(value) {}
	~OwnedHandle() { reset(); }
	OwnedHandle(const OwnedHandle&) = delete;
	OwnedHandle& operator=(const OwnedHandle&) = delete;
	OwnedHandle(OwnedHandle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
	OwnedHandle& operator=(OwnedHandle&& other) noexcept {
		if (this != &other) {
			reset();
			value_ = std::exchange(other.value_, nullptr);
		}
		return *this;
	}
	HANDLE get() const noexcept { return value_; }
	HANDLE release() noexcept { return std::exchange(value_, nullptr); }
	void reset(HANDLE value = nullptr) noexcept {
		if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
		value_ = value;
	}
private:
	HANDLE value_ = nullptr;
};

OwnedHandle CreateUniqueEvent(const std::wstring& name) {
	SetLastError(ERROR_SUCCESS);
	HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
	Require(handle != nullptr, "CreateEventW failed");
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(handle);
		throw std::runtime_error("named W14/W21 event unexpectedly already exists");
	}
	return OwnedHandle(handle);
}

OwnedHandle OpenNamedEvent(DWORD access, const std::wstring& name) {
	HANDLE handle = OpenEventW(access, FALSE, name.c_str());
	Require(handle != nullptr, "OpenEventW failed in owned test process");
	return OwnedHandle(handle);
}

std::wstring QuoteWindowsArgument(std::wstring_view argument) {
	std::wstring quoted = L"\"";
	std::size_t slashes = 0;
	for (const wchar_t character : argument) {
		if (character == L'\\') {
			++slashes;
		} else if (character == L'\"') {
			quoted.append(slashes * 2 + 1, L'\\');
			quoted.push_back(L'\"');
			slashes = 0;
		} else {
			quoted.append(slashes, L'\\');
			quoted.push_back(character);
			slashes = 0;
		}
	}
	quoted.append(slashes * 2, L'\\');
	quoted.push_back(L'\"');
	return quoted;
}

std::wstring ExecutablePath() {
	std::vector<wchar_t> buffer(32768);
	const DWORD capacity = static_cast<DWORD>(buffer.size());
	const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), capacity);
	Require(length != 0 && length < capacity, "GetModuleFileNameW failed");
	return std::wstring(buffer.data(), length);
}

class OwnedProcess final {
public:
	OwnedProcess() = default;
	~OwnedProcess() { StopNoThrow(); }
	OwnedProcess(const OwnedProcess&) = delete;
	OwnedProcess& operator=(const OwnedProcess&) = delete;

	void Start(const std::wstring& commandLine) {
		job_ = CreateJobObjectW(nullptr, nullptr);
		if (!job_) throw std::system_error(GetLastError(), std::system_category(), "CreateJobObjectW failed");
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) == 0) {
			throw std::system_error(GetLastError(), std::system_category(), "SetInformationJobObject failed");
		}

		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		std::wstring mutableCommandLine = commandLine;
		if (CreateProcessW(nullptr, mutableCommandLine.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED,
			nullptr, nullptr, &startup, &process_) == 0) {
			throw std::system_error(GetLastError(), std::system_category(), "CreateProcessW failed for owned W14/W21 process");
		}
		if (AssignProcessToJobObject(job_, process_.hProcess) == 0) {
			throw std::system_error(GetLastError(), std::system_category(), "AssignProcessToJobObject failed");
		}
		if (ResumeThread(process_.hThread) == static_cast<DWORD>(-1)) {
			throw std::system_error(GetLastError(), std::system_category(), "ResumeThread failed for owned W14/W21 process");
		}
	}

	DWORD id() const noexcept { return process_.dwProcessId; }
	HANDLE handle() const noexcept { return process_.hProcess; }

	DWORD WaitAndGetExitCode(DWORD timeoutMs) {
		Require(process_.hProcess != nullptr, "process handle is not open");
		const DWORD wait = WaitForSingleObject(process_.hProcess, timeoutMs);
		if (wait == WAIT_TIMEOUT) throw std::runtime_error("owned W14/W21 process timed out");
		Require(wait == WAIT_OBJECT_0, "WaitForSingleObject failed for owned W14/W21 process");
		DWORD exitCode = STILL_ACTIVE;
		Require(GetExitCodeProcess(process_.hProcess, &exitCode) != 0,
			"GetExitCodeProcess failed for owned W14/W21 process");
		return exitCode;
	}

	std::string Stop() {
		std::string failure;
		if (process_.hProcess) {
			const DWORD initialWait = WaitForSingleObject(process_.hProcess, 0);
			if (initialWait != WAIT_OBJECT_0) {
				if (initialWait == WAIT_FAILED) {
					failure = "initial wait for owned child failed; error=" + std::to_string(GetLastError());
				} else if (initialWait != WAIT_TIMEOUT) {
					failure = "initial wait for owned child returned unexpected result=" + std::to_string(initialWait);
				}
				const BOOL terminated = TerminateProcess(process_.hProcess, 99);
				const DWORD terminateError = terminated ? ERROR_SUCCESS : GetLastError();
				const DWORD cleanupWait = WaitForSingleObject(process_.hProcess, kCleanupTimeoutMs);
				if (!terminated) {
					if (!failure.empty()) failure += "; ";
					failure += "TerminateProcess failed; error=" + std::to_string(terminateError);
				}
				if (cleanupWait != WAIT_OBJECT_0) {
					if (job_ && CloseHandle(job_) == 0) {
						if (!failure.empty()) failure += "; ";
						failure += "closing kill-on-close job failed; error=" + std::to_string(GetLastError());
					}
					job_ = nullptr;
					const DWORD jobWait = WaitForSingleObject(process_.hProcess, kCleanupTimeoutMs);
					if (jobWait != WAIT_OBJECT_0) {
						if (!failure.empty()) failure += "; ";
						failure += "could not confirm owned child exit after job close; wait result=" +
							std::to_string(jobWait);
					}
				}
			}
		}
		if (process_.hThread && CloseHandle(process_.hThread) == 0) {
			if (!failure.empty()) failure += "; ";
			failure += "CloseHandle(thread) failed; error=" + std::to_string(GetLastError());
		}
		if (process_.hProcess && CloseHandle(process_.hProcess) == 0) {
			if (!failure.empty()) failure += "; ";
			failure += "CloseHandle(process) failed; error=" + std::to_string(GetLastError());
		}
		if (job_ && CloseHandle(job_) == 0) {
			if (!failure.empty()) failure += "; ";
			failure += "CloseHandle(job) failed; error=" + std::to_string(GetLastError());
		}
		process_ = {};
		job_ = nullptr;
		return failure;
	}

	void Close() {
		Require(process_.hProcess != nullptr, "process handle is not open");
		const DWORD wait = WaitForSingleObject(process_.hProcess, 0);
		Require(wait == WAIT_OBJECT_0, "cannot close an owned child before it has exited");
		std::string failure;
		if (process_.hThread && CloseHandle(process_.hThread) == 0) {
			failure = "CloseHandle(thread) failed; error=" + std::to_string(GetLastError());
		}
		if (process_.hProcess && CloseHandle(process_.hProcess) == 0) {
			if (!failure.empty()) failure += "; ";
			failure += "CloseHandle(process) failed; error=" + std::to_string(GetLastError());
		}
		if (job_ && CloseHandle(job_) == 0) {
			if (!failure.empty()) failure += "; ";
			failure += "CloseHandle(job) failed; error=" + std::to_string(GetLastError());
		}
		process_ = {};
		job_ = nullptr;
		Require(failure.empty(), failure.c_str());
	}

private:
	void StopNoThrow() noexcept {
		try {
			const std::string failure = Stop();
			if (!failure.empty()) std::cerr << "FAIL owned child cleanup: " << failure << '\n';
		} catch (...) {
			std::cerr << "FAIL owned child cleanup: unexpected exception while stopping process\n";
		}
	}

	PROCESS_INFORMATION process_{};
	HANDLE job_ = nullptr;
};

std::string ReadFile(const fs::path& path) {
	std::ifstream input(path, std::ios::binary);
	Require(input.good(), "could not open owned W14/W21 evidence file");
	std::string contents{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
	Require(!input.bad(), "failed while reading owned W14/W21 evidence file");
	return contents;
}

void WriteAtomicFile(const fs::path& path, std::string_view contents) {
	const fs::path temporaryPath(path.wstring() + L".tmp");
	OwnedHandle file(CreateFileW(temporaryPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL, nullptr));
	Require(file.get() != INVALID_HANDLE_VALUE, "could not create unique temporary evidence file");
	std::size_t offset = 0;
	try {
		while (offset < contents.size()) {
			const auto remaining = contents.size() - offset;
			const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining,
				static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
			DWORD written = 0;
			Require(WriteFile(file.get(), contents.data() + offset, chunk, &written, nullptr) != 0 && written == chunk,
				"WriteFile failed for owned W14/W21 evidence");
			offset += written;
		}
		Require(FlushFileBuffers(file.get()) != 0, "FlushFileBuffers failed for owned evidence");
		HANDLE raw = file.release();
		Require(CloseHandle(raw) != 0, "CloseHandle failed for owned evidence");
		Require(MoveFileExW(temporaryPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != 0,
			"could not atomically publish owned W14/W21 evidence");
	} catch (...) {
		file.reset();
		DeleteFileW(temporaryPath.c_str());
		throw;
	}
}

std::uint64_t ParseVersion(std::string_view text) {
	std::uint64_t value = 0;
	const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
	Require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(), "invalid version in process evidence");
	return value;
}

std::int64_t ParseInt64(std::string_view text) {
	std::int64_t value = 0;
	const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
	Require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(), "invalid timestamp in process evidence");
	return value;
}

struct ProcessOutcome final {
	enum class Kind { Receipt, Error, Failure } kind = Kind::Failure;
	std::string eventId;
	std::string incidentId;
	p3::Version recordVersion = 0;
	std::int64_t committedAtMs = 0;
	p3::ErrorCode errorCode = p3::ErrorCode::InternalError;
};

std::vector<std::string> ReadLines(const fs::path& path) {
	std::istringstream input(ReadFile(path));
	std::vector<std::string> lines;
	std::string line;
	while (std::getline(input, line)) lines.push_back(std::move(line));
	return lines;
}

std::string SerializeReceipt(const std::string& eventId, const p3::SaveReceipt& receipt) {
	std::ostringstream output;
	output << "SaveReceipt\n" << eventId << '\n' << receipt.incidentId << '\n'
		<< receipt.recordVersion << '\n' << receipt.committedAt.time_since_epoch().count() << '\n';
	return output.str();
}

ProcessOutcome ReadOutcome(const fs::path& path) {
	const auto lines = ReadLines(path);
	Require(!lines.empty(), "process outcome evidence is empty");
	ProcessOutcome outcome;
	if (lines[0] == "SaveReceipt") {
		Require(lines.size() == 5, "malformed SaveReceipt process evidence");
		outcome.kind = ProcessOutcome::Kind::Receipt;
		outcome.eventId = lines[1];
		outcome.incidentId = lines[2];
		outcome.recordVersion = ParseVersion(lines[3]);
		outcome.committedAtMs = ParseInt64(lines[4]);
	} else if (lines[0] == "Error") {
		Require(lines.size() == 3, "malformed Error process evidence");
		outcome.kind = ProcessOutcome::Kind::Error;
		outcome.eventId = lines[1];
		outcome.errorCode = ParseErrorCode(lines[2]);
	} else if (lines[0] == "Failure") {
		Require(lines.size() == 2, "malformed Failure process evidence");
		outcome.kind = ProcessOutcome::Kind::Failure;
		outcome.eventId = lines[1];
	} else {
		throw std::runtime_error("unknown W14/W21 process outcome");
	}
	return outcome;
}

p3::IncidentRecord MakeInitialRecord() {
	const auto now = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
	p3::Evidence seedEvidence{kOriginalEvidenceId, now, p3::EvidenceKind::Failure,
		p3::Error{p3::ErrorCode::InvalidArgument, "synthetic W14 initial observation"}};
	p3::Incident incident{kIncidentId, 1, p3::IncidentStatus::Detected, p3::IncidentKind::Unknown,
		now, {std::move(seedEvidence)}, {}, {}, {}};
	return {1, std::move(incident), {}, {}, {}, {}, {kOriginalEventId}};
}

p3::IncidentRecord MakeCandidate(const p3::IncidentRecord& initial, const std::string& eventId) {
	Require(initial.recordVersion == 1 && initial.incident.revision == 1 &&
		initial.incident.status == p3::IncidentStatus::Detected, "initial snapshot is not the expected version 1");
	auto candidate = initial;
	candidate.recordVersion = 2;
	candidate.incident.revision = 2;
	candidate.incident.status = p3::IncidentStatus::Diagnosing;
	candidate.acceptedEventIds.push_back(eventId);
	const p3::IncidentEvent event{eventId, candidate.incident.id, initial.incident.revision,
		initial.incident.detectedAt, p3::ControlEvent{p3::ControlEventKind::BeginDiagnosis, {}, "synthetic W14/W21"}};
	const auto transition = p3::IncidentStateMachine{}.apply(initial, event);
	const auto* accepted = std::get_if<p3::Transition>(&transition);
	Require(accepted && accepted->to == candidate.incident.status &&
		accepted->nextRevision == candidate.incident.revision, "candidate is not a valid BeginDiagnosis transition");
	return candidate;
}

p3::SqliteConfiguration Configuration(const fs::path& path, p3::SqliteOpenMode mode) {
	return {path.u8string(), std::chrono::milliseconds{2000}, mode};
}

p3::SaveReceipt InitializeAndSaveInitial(const fs::path& path, const p3::IncidentRecord& initial) {
	p3::SqliteIncidentRepository repository(Configuration(path, p3::SqliteOpenMode::InitializeNew));
	auto receipt = Take(repository.save(initial, 0), "initial save");
	Require(receipt.incidentId == initial.incident.id && receipt.recordVersion == 1,
		"initial SaveReceipt identity or version mismatch");
	return receipt;
}

void ValidateProposalIndependently(const std::string& eventId, const p3::IncidentRecord& initial) {
	TemporaryDirectory temporary;
	const fs::path database = temporary.path() / L"independent-proposal.sqlite";
	const auto initialReceipt = InitializeAndSaveInitial(database, initial);
	Require(initialReceipt.recordVersion == 1, "independent proposal seed was not committed at version 1");
	{
		p3::SqliteIncidentRepository repository(Configuration(database, p3::SqliteOpenMode::OpenExisting));
		const auto candidate = MakeCandidate(initial, eventId);
		auto receipt = Take(repository.save(candidate, 1), "independent proposal save");
		Require(receipt.incidentId == initial.incident.id && receipt.recordVersion == 2,
			"independent proposal did not produce a version 2 receipt");
		const auto loaded = Take(repository.load(initial.incident.id), "independent proposal reload");
		Require(codec::Encode(loaded) == codec::Encode(candidate),
			"independent proposal did not survive repository reload");
	}
	temporary.Remove();
	std::cout << "PREFLIGHT event=" << eventId << " result=SaveReceipt recordVersion=2 PASS\n";
}

std::wstring EventName(const std::wstring& runId, const wchar_t* suffix) {
	return L"Local\\RS24-W14-W21-" + runId + L"-" + suffix;
}

std::wstring WidenAscii(std::string_view value) {
	std::wstring result;
	result.reserve(value.size());
	for (const char rawCharacter : value) {
		const auto character = static_cast<unsigned char>(rawCharacter);
		Require(character <= 0x7f, "non-ASCII synthetic identifier cannot be passed to worker");
		result.push_back(static_cast<wchar_t>(character));
	}
	return result;
}

std::string NarrowAscii(std::wstring_view value) {
	std::string result;
	result.reserve(value.size());
	for (const wchar_t character : value) {
		Require(character <= 0x7f, "non-ASCII worker identifier received");
		result.push_back(static_cast<char>(character));
	}
	return result;
}

std::wstring BuildWorkerCommand(const std::wstring& executable, const fs::path& database,
	const fs::path& initialJson, const std::string& eventId, const std::wstring& readyName,
	const std::wstring& gateName, const fs::path& resultPath) {
	return QuoteWindowsArgument(executable) + L" --worker " +
		QuoteWindowsArgument(database.wstring()) + L" " + QuoteWindowsArgument(initialJson.wstring()) + L" " +
		QuoteWindowsArgument(WidenAscii(eventId)) + L" " +
		QuoteWindowsArgument(readyName) + L" " + QuoteWindowsArgument(gateName) + L" " +
		QuoteWindowsArgument(resultPath.wstring());
}

int RunWorker(const fs::path& database, const fs::path& initialJson, const std::string& eventId,
	const std::wstring& readyName, const std::wstring& gateName, const fs::path& resultPath) {
	try {
		auto ready = OpenNamedEvent(EVENT_MODIFY_STATE, readyName);
		auto gate = OpenNamedEvent(SYNCHRONIZE, gateName);
		const std::string initialJsonBytes = ReadFile(initialJson);
		const p3::IncidentRecord initial = codec::Decode(initialJsonBytes);
		p3::SqliteIncidentRepository repository(Configuration(database, p3::SqliteOpenMode::OpenExisting));
		const auto observed = Take(repository.load(initial.incident.id), "worker initial load");
		Require(observed.recordVersion == 1 && codec::Encode(observed) == initialJsonBytes,
			"worker did not load the exact version 1 initial snapshot");
		const auto candidate = MakeCandidate(observed, eventId);
		Require(SetEvent(ready.get()) != 0, "worker could not signal readiness");
		const DWORD wait = WaitForSingleObject(gate.get(), kStartTimeoutMs);
		Require(wait == WAIT_OBJECT_0, "worker timed out waiting for shared start gate");

		auto result = repository.save(candidate, 1);
		if (const auto* receipt = std::get_if<p3::SaveReceipt>(&result)) {
			WriteAtomicFile(resultPath, SerializeReceipt(eventId, *receipt));
			return 0;
		}
		const auto& error = std::get<p3::Error>(result);
		std::ostringstream output;
		output << "Error\n" << eventId << '\n' << ErrorCodeName(error.code) << '\n';
		WriteAtomicFile(resultPath, output.str());
		return error.code == p3::ErrorCode::Stale ? 20 : 21;
	} catch (const std::exception&) {
		try {
			WriteAtomicFile(resultPath, "Failure\n" + eventId + "\n");
		} catch (const std::exception&) {
		}
		return 30;
	}
}

class SqliteDatabase final {
public:
	explicit SqliteDatabase(const fs::path& path) {
		const std::string utf8Path = path.u8string();
		const int result = sqlite3_open_v2(utf8Path.c_str(), &database_,
			SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
		if (result != SQLITE_OK) {
			const std::string detail = database_ ? sqlite3_errmsg(database_) : sqlite3_errstr(result);
			if (database_) sqlite3_close_v2(database_);
			database_ = nullptr;
			throw std::runtime_error("read-only verifier open failed: " + detail);
		}
	}
	~SqliteDatabase() { if (database_) sqlite3_close_v2(database_); }
	SqliteDatabase(const SqliteDatabase&) = delete;
	SqliteDatabase& operator=(const SqliteDatabase&) = delete;
	sqlite3* get() const noexcept { return database_; }
private:
	sqlite3* database_ = nullptr;
};

class SqliteStatement final {
public:
	SqliteStatement(sqlite3* database, const char* sql) : database_(database) {
		const int result = sqlite3_prepare_v2(database_, sql, -1, &statement_, nullptr);
		if (result != SQLITE_OK) {
			const std::string detail = sqlite3_errmsg(database_);
			if (statement_) sqlite3_finalize(statement_);
			statement_ = nullptr;
			throw std::runtime_error("prepare read-only verification query: " + detail);
		}
	}
	~SqliteStatement() { if (statement_) sqlite3_finalize(statement_); }
	SqliteStatement(const SqliteStatement&) = delete;
	SqliteStatement& operator=(const SqliteStatement&) = delete;
	sqlite3_stmt* get() const noexcept { return statement_; }
	bool StepRow() {
		const int result = sqlite3_step(statement_);
		if (result == SQLITE_ROW) return true;
		if (result == SQLITE_DONE) return false;
		throw std::runtime_error(std::string("read-only verification query failed: ") + sqlite3_errmsg(database_));
	}
private:
	sqlite3* database_;
	sqlite3_stmt* statement_ = nullptr;
};

std::string SqlText(sqlite3_stmt* statement, int column) {
	Require(sqlite3_column_type(statement, column) == SQLITE_TEXT, "verification SQL column is not TEXT");
	const auto* text = sqlite3_column_text(statement, column);
	const int size = sqlite3_column_bytes(statement, column);
	Require(text != nullptr && size >= 0, "verification SQL text is invalid");
	return {reinterpret_cast<const char*>(text), static_cast<std::size_t>(size)};
}

std::int64_t SqlInteger(sqlite3_stmt* statement, int column) {
	Require(sqlite3_column_type(statement, column) == SQLITE_INTEGER, "verification SQL column is not INTEGER");
	return sqlite3_column_int64(statement, column);
}

struct HistoryRow final {
	std::string incidentId;
	std::int64_t recordVersion;
	std::int64_t committedAtMs;
	std::string canonicalJson;
};

void VerifySqlIntegrity(sqlite3* database) {
	{
		SqliteStatement quickCheck(database, "PRAGMA quick_check");
		Require(quickCheck.StepRow() && SqlText(quickCheck.get(), 0) == "ok",
			"PRAGMA quick_check did not return exactly ok");
		Require(!quickCheck.StepRow(), "PRAGMA quick_check returned extra rows");
	}
	{
		SqliteStatement foreignKeyCheck(database, "PRAGMA foreign_key_check");
		Require(!foreignKeyCheck.StepRow(), "PRAGMA foreign_key_check returned a violation");
	}
}

void VerifyPersistedSql(sqlite3* database, const p3::IncidentRecord& initial,
	const p3::IncidentRecord& winner, const p3::SaveReceipt& initialReceipt,
	const p3::SaveReceipt& winnerReceipt, const std::string& losingEventId) {
	const std::string initialJson = codec::Encode(initial);
	const std::string winnerJson = codec::Encode(winner);
	Require(winnerReceipt.incidentId == initial.incident.id && winnerReceipt.recordVersion == 2,
		"winner SaveReceipt has unexpected identity or record version");

	{
		SqliteStatement incidents(database,
			"SELECT incident_id,record_version,incident_revision,status FROM incidents ORDER BY incident_id");
		Require(incidents.StepRow(), "incidents row is missing");
		Require(SqlText(incidents.get(), 0) == initial.incident.id &&
			SqlInteger(incidents.get(), 1) == 2 && SqlInteger(incidents.get(), 2) == 2 &&
			SqlText(incidents.get(), 3) == "Diagnosing", "incidents row does not reference the winning version 2");
		Require(!incidents.StepRow(), "unexpected extra incidents row exists");
	}

	{
		SqliteStatement history(database,
			"SELECT incident_id,record_version,committed_at_ms,canonical_record_json "
			"FROM record_history ORDER BY record_version");
		std::array<HistoryRow, 2> rows{};
		for (auto& row : rows) {
			Require(history.StepRow(), "record_history is missing a required snapshot");
			row.incidentId = SqlText(history.get(), 0);
			row.recordVersion = SqlInteger(history.get(), 1);
			row.committedAtMs = SqlInteger(history.get(), 2);
			row.canonicalJson = SqlText(history.get(), 3);
		}
		Require(!history.StepRow(), "record_history contains an unexpected extra snapshot");
		Require(rows[0].incidentId == initial.incident.id && rows[0].recordVersion == 1 &&
			rows[0].committedAtMs == initialReceipt.committedAt.time_since_epoch().count() &&
			rows[0].canonicalJson == initialJson, "version 1 history snapshot or original receipt changed");
		Require(rows[1].incidentId == winnerReceipt.incidentId && rows[1].recordVersion == 2 &&
			rows[1].committedAtMs == winnerReceipt.committedAt.time_since_epoch().count() &&
			rows[1].canonicalJson == winnerJson, "version 2 history does not match the actual winning receipt and record");
		Require(rows[1].recordVersion != 3, "unexpected version 3 history snapshot exists");
	}

	{
		SqliteStatement events(database,
			"SELECT event_id,incident_id FROM accepted_events ORDER BY event_id");
		std::vector<std::pair<std::string, std::string>> accepted;
		while (events.StepRow()) accepted.emplace_back(SqlText(events.get(), 0), SqlText(events.get(), 1));
		std::vector<std::pair<std::string, std::string>> expected{
			{kOriginalEventId, initial.incident.id}, {winner.acceptedEventIds.back(), initial.incident.id}};
		std::sort(expected.begin(), expected.end());
		Require(accepted == expected, "accepted_events does not contain exactly the original and winning events");
		Require(std::none_of(accepted.begin(), accepted.end(), [&](const auto& event) {
			return event.first == losingEventId;
		}), "losing event was persisted");
	}

	{
		SqliteStatement claims(database, "SELECT COUNT(*) FROM dispatch_claims");
		Require(claims.StepRow() && SqlInteger(claims.get(), 0) == 0,
			"unexpected dispatch claim exists");
		Require(!claims.StepRow(), "dispatch claim count returned multiple rows");
	}

	VerifySqlIntegrity(database);
}

void VerifyReadback(const fs::path& databasePath, const fs::path& initialJsonPath,
	const fs::path& initialReceiptPath, const fs::path& outcomeAPath,
	const fs::path& outcomeBPath, const fs::path& verificationPath) {
	const std::string initialJson = ReadFile(initialJsonPath);
	const p3::IncidentRecord initial = codec::Decode(initialJson);
	Require(codec::Encode(initial) == initialJson, "initial evidence JSON is not canonical");
	const ProcessOutcome initialOutcome = ReadOutcome(initialReceiptPath);
	Require(initialOutcome.kind == ProcessOutcome::Kind::Receipt &&
		initialOutcome.eventId == kOriginalEventId && initialOutcome.incidentId == initial.incident.id &&
		initialOutcome.recordVersion == 1, "initial SaveReceipt evidence is inconsistent");
	const p3::SaveReceipt initialReceipt{initialOutcome.incidentId, initialOutcome.recordVersion,
		p3::UtcTime{std::chrono::milliseconds{initialOutcome.committedAtMs}}};

	const ProcessOutcome outcomeA = ReadOutcome(outcomeAPath);
	const ProcessOutcome outcomeB = ReadOutcome(outcomeBPath);
	const ProcessOutcome* winnerOutcome = nullptr;
	const ProcessOutcome* loserOutcome = nullptr;
	if (outcomeA.kind == ProcessOutcome::Kind::Receipt && outcomeB.kind == ProcessOutcome::Kind::Error &&
		outcomeB.errorCode == p3::ErrorCode::Stale) {
		winnerOutcome = &outcomeA;
		loserOutcome = &outcomeB;
	} else if (outcomeB.kind == ProcessOutcome::Kind::Receipt && outcomeA.kind == ProcessOutcome::Kind::Error &&
		outcomeA.errorCode == p3::ErrorCode::Stale) {
		winnerOutcome = &outcomeB;
		loserOutcome = &outcomeA;
	} else {
		throw std::runtime_error("independent verifier did not receive exactly one receipt and one Stale result");
	}
	Require(winnerOutcome->incidentId == initial.incident.id && winnerOutcome->recordVersion == 2,
		"winning process receipt has invalid incident identity or record version");
	const p3::SaveReceipt winnerReceipt{winnerOutcome->incidentId, winnerOutcome->recordVersion,
		p3::UtcTime{std::chrono::milliseconds{winnerOutcome->committedAtMs}}};
	const p3::IncidentRecord winner = MakeCandidate(initial, winnerOutcome->eventId);

	{
		p3::SqliteIncidentRepository repository(Configuration(databasePath, p3::SqliteOpenMode::OpenExisting));
		const auto loaded = Take(repository.load(initial.incident.id), "third-process repository load");
		Require(codec::Encode(loaded) == codec::Encode(winner),
			"third-process load differs from the full winning record");
		auto history = Take(repository.history(0, 100), "third-process repository history");
		Require(history.size() == 2, "repository history does not contain exactly two snapshots");
		std::sort(history.begin(), history.end(), [](const auto& left, const auto& right) {
			return left.recordVersion < right.recordVersion;
		});
		Require(history[0].recordVersion == 1 && codec::Encode(history[0]) == initialJson,
			"repository history version 1 differs from the immutable initial snapshot");
		Require(history[1].recordVersion == 2 && codec::Encode(history[1]) == codec::Encode(winner),
			"repository history version 2 differs from the winner");
	}

	{
		SqliteDatabase database(databasePath);
		VerifyPersistedSql(database.get(), initial, winner, initialReceipt, winnerReceipt, loserOutcome->eventId);
	}

	WriteAtomicFile(verificationPath,
		"W21_READBACK_PASS incident=rs24-w14-w21-incident record_version=2 history_versions=1,2 "
		"receipt_matched=1 canonical_json=1 accepted_events=2 dispatch_claims=0 "
		"quick_check=ok foreign_key_check=0\n");
}

int RunVerifierProcess(const std::wstring& executable, const fs::path& database,
	const fs::path& initialJson, const fs::path& initialReceipt,
	const fs::path& outcomeA, const fs::path& outcomeB, const fs::path& verification) {
	const std::wstring command = QuoteWindowsArgument(executable) + L" --verify " +
		QuoteWindowsArgument(database.wstring()) + L" " + QuoteWindowsArgument(initialJson.wstring()) + L" " +
		QuoteWindowsArgument(initialReceipt.wstring()) + L" " + QuoteWindowsArgument(outcomeA.wstring()) + L" " +
		QuoteWindowsArgument(outcomeB.wstring()) + L" " + QuoteWindowsArgument(verification.wstring());
	OwnedProcess process;
	process.Start(command);
	const DWORD exitCode = process.WaitAndGetExitCode(kVerifierTimeoutMs);
	process.Close();
	Require(exitCode == 0, "independent W21 verifier process failed");
	const std::string expected =
		"W21_READBACK_PASS incident=rs24-w14-w21-incident record_version=2 history_versions=1,2 "
		"receipt_matched=1 canonical_json=1 accepted_events=2 dispatch_claims=0 "
		"quick_check=ok foreign_key_check=0\n";
	Require(ReadFile(verification) == expected, "independent verifier evidence is missing or malformed");
	return 0;
}

struct RoundSummary final {
	std::string runId;
	std::string winnerEvent;
	std::string loserEvent;
	DWORD pidA = 0;
	DWORD pidB = 0;
	p3::SaveReceipt receipt;
	std::string readback;
};

RoundSummary RunRound(const std::wstring& executable) {
	TemporaryDirectory temporary;
	RoundSummary summary;
	summary.runId = temporary.path().filename().u8string();
	const fs::path database = temporary.path() / L"incident.sqlite";
	const fs::path initialJsonPath = temporary.path() / L"initial-record.json";
	const fs::path initialReceiptPath = temporary.path() / L"initial-receipt.txt";
	const fs::path outcomeAPath = temporary.path() / L"worker-a-result.txt";
	const fs::path outcomeBPath = temporary.path() / L"worker-b-result.txt";
	const fs::path verificationPath = temporary.path() / L"verification-result.txt";
	const p3::IncidentRecord initial = MakeInitialRecord();
	const std::string initialJson = codec::Encode(initial);
	WriteAtomicFile(initialJsonPath, initialJson);

	p3::SaveReceipt initialReceipt;
	{
		p3::SqliteIncidentRepository repository(Configuration(database, p3::SqliteOpenMode::InitializeNew));
		initialReceipt = Take(repository.save(initial, 0), "initial record save");
	}
	Require(initialReceipt.incidentId == initial.incident.id && initialReceipt.recordVersion == 1,
		"initial record did not produce the expected version 1 receipt");
	WriteAtomicFile(initialReceiptPath, SerializeReceipt(kOriginalEventId, initialReceipt));

	const std::string eventA = summary.runId + "-event-A";
	const std::string eventB = summary.runId + "-event-B";
	Require(eventA != eventB && eventA != kOriginalEventId && eventB != kOriginalEventId,
		"synthetic event identifiers are not distinct");
	ValidateProposalIndependently(eventA, initial);
	ValidateProposalIndependently(eventB, initial);

	const std::wstring runId = WidenAscii(summary.runId);
	const std::wstring readyAName = EventName(runId, L"ready-A");
	const std::wstring readyBName = EventName(runId, L"ready-B");
	const std::wstring gateName = EventName(runId, L"start");
	OwnedHandle readyA = CreateUniqueEvent(readyAName);
	OwnedHandle readyB = CreateUniqueEvent(readyBName);
	OwnedHandle gate = CreateUniqueEvent(gateName);
	OwnedProcess workerA;
	OwnedProcess workerB;
	workerA.Start(BuildWorkerCommand(executable, database, initialJsonPath, eventA,
		readyAName, gateName, outcomeAPath));
	workerB.Start(BuildWorkerCommand(executable, database, initialJsonPath, eventB,
		readyBName, gateName, outcomeBPath));
	Require(workerA.id() != workerB.id(), "W14 workers do not have distinct process IDs");
	const HANDLE readiness[] = {readyA.get(), readyB.get()};
	const DWORD readinessWait = WaitForMultipleObjects(2, readiness, TRUE, kReadyTimeoutMs);
	Require(readinessWait == WAIT_OBJECT_0, "both save workers did not load version 1 and signal readiness");
	Require(SetEvent(gate.get()) != 0, "could not release both save workers through shared gate");
	const HANDLE processes[] = {workerA.handle(), workerB.handle()};
	const DWORD workersWait = WaitForMultipleObjects(2, processes, TRUE, kWorkersTimeoutMs);
	if (workersWait != WAIT_OBJECT_0) {
		const std::string cleanupA = workerA.Stop();
		const std::string cleanupB = workerB.Stop();
		std::string message = "one or both save workers timed out; wait result=" + std::to_string(workersWait);
		if (!cleanupA.empty()) message += "; worker A cleanup: " + cleanupA;
		if (!cleanupB.empty()) message += "; worker B cleanup: " + cleanupB;
		throw std::runtime_error(message);
	}
	const DWORD exitA = workerA.WaitAndGetExitCode(0);
	const DWORD exitB = workerB.WaitAndGetExitCode(0);
	const ProcessOutcome resultA = ReadOutcome(outcomeAPath);
	const ProcessOutcome resultB = ReadOutcome(outcomeBPath);
	const bool aWon = resultA.kind == ProcessOutcome::Kind::Receipt &&
		resultA.eventId == eventA && exitA == 0 &&
		resultB.kind == ProcessOutcome::Kind::Error && resultB.eventId == eventB &&
		resultB.errorCode == p3::ErrorCode::Stale && exitB == 20;
	const bool bWon = resultB.kind == ProcessOutcome::Kind::Receipt &&
		resultB.eventId == eventB && exitB == 0 &&
		resultA.kind == ProcessOutcome::Kind::Error && resultA.eventId == eventA &&
		resultA.errorCode == p3::ErrorCode::Stale && exitA == 20;
	Require(aWon || bWon, "workers did not produce exactly one SaveReceipt and one ErrorCode::Stale");
	const ProcessOutcome& winning = aWon ? resultA : resultB;
	summary.winnerEvent = winning.eventId;
	summary.loserEvent = aWon ? eventB : eventA;
	summary.pidA = workerA.id();
	summary.pidB = workerB.id();
	summary.receipt = {winning.incidentId, winning.recordVersion,
		p3::UtcTime{std::chrono::milliseconds{winning.committedAtMs}}};
	workerA.Close();
	workerB.Close();

	RunVerifierProcess(executable, database, initialJsonPath, initialReceiptPath,
		outcomeAPath, outcomeBPath, verificationPath);
	summary.readback = ReadFile(verificationPath);
	temporary.Remove();
	return summary;
}

int RunParent() {
	const auto summary = RunRound(ExecutablePath());
	std::cout << "PREFLIGHT proposal_A=PASS proposal_B=PASS\n";
	std::cout << "W14 worker_A pid=" << summary.pidA << " event=" << summary.runId << "-event-A"
		<< " outcome=" << (summary.winnerEvent == summary.runId + "-event-A" ? "SaveReceipt" : "Stale") << '\n';
	std::cout << "W14 worker_B pid=" << summary.pidB << " event=" << summary.runId << "-event-B"
		<< " outcome=" << (summary.winnerEvent == summary.runId + "-event-B" ? "SaveReceipt" : "Stale") << '\n';
	std::cout << "WINNER event=" << summary.winnerEvent << " incidentId=" << summary.receipt.incidentId
		<< " recordVersion=" << summary.receipt.recordVersion
		<< " committedAtMs=" << summary.receipt.committedAt.time_since_epoch().count() << '\n';
	std::cout << summary.readback;
	std::cout << "RS24_W14_W21_ROUND PASS run=" << summary.runId
		<< " winner=" << summary.winnerEvent << " stale=" << summary.loserEvent
		<< " reopened=1 receipt_verified=1\n";
	return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
	if (argc == 8 && std::wstring_view(argv[1]) == L"--worker") {
		const std::wstring eventArgument(argv[4]);
		const std::string eventId = NarrowAscii(eventArgument);
		return RunWorker(fs::path(argv[2]), fs::path(argv[3]), eventId, argv[5], argv[6], fs::path(argv[7]));
	}
	if (argc == 8 && std::wstring_view(argv[1]) == L"--verify") {
		try {
			VerifyReadback(fs::path(argv[2]), fs::path(argv[3]), fs::path(argv[4]),
				fs::path(argv[5]), fs::path(argv[6]), fs::path(argv[7]));
			return 0;
		} catch (const std::exception& error) {
			std::cerr << "W21 verifier failed: " << error.what() << '\n';
			return 40;
		}
	}
	if (argc != 1) {
		std::cerr << "usage: rs24_w14_w21_concurrent_save_receipt_tests\n";
		return 2;
	}
	try {
		return RunParent();
	} catch (const std::exception& error) {
		std::cerr << "FAIL RS24_W14_W21_concurrent_save_receipt: " << error.what() << '\n';
		return 1;
	}
}
