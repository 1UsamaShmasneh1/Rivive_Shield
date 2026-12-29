#include "../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace rivive::p3_draft {
namespace {

UtcTime utcNow() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now());
}

std::wstring utf8ToWide(const std::string& input) {
    if (input.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), out.data(), needed);
    return out;
}

std::wstring quoteWindowsArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring quoted;
    quoted.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        } else if (*it == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(*it);
        }
    }
    quoted.push_back(L'"');
    return quoted;
}

std::string creationTokenFromHandle(HANDLE hProcess) {
    FILETIME creation{}, exitTime{}, kernel{}, user{};
    if (!GetProcessTimes(hProcess, &creation, &exitTime, &kernel, &user)) {
        return {};
    }
    ULARGE_INTEGER uli{};
    uli.LowPart = creation.dwLowDateTime;
    uli.HighPart = creation.dwHighDateTime;
    std::ostringstream oss;
    oss << "win-ct-" << std::hex << std::setfill('0') << std::setw(16) << uli.QuadPart;
    return oss.str();
}

bool validDeadline(Deadline deadline) {
    return deadline != Deadline{} && deadline > SteadyTime::clock::now();
}

bool sameIdentity(const ProcessIdentity& a, const ProcessIdentity& b) {
    return a.controllerSessionId == b.controllerSessionId &&
           a.generation == b.generation &&
           a.processId == b.processId &&
           a.creationToken == b.creationToken;
}

} // namespace

WindowsOwnedDemoProcess::WindowsOwnedDemoProcess(TargetConfiguration configuration, SessionId session)
    : configuration_(std::move(configuration)),
      session_(std::move(session)),
      generation_(0),
      identity_(std::nullopt),
      ownershipUncertain_(false),
      stopRequested_(false),
      processHandle_(nullptr),
      threadHandle_(nullptr) {}

WindowsOwnedDemoProcess::~WindowsOwnedDemoProcess() {
    // القاعدة الصارمة: Destructor يغلق المقابض فقط ولا ينهي العملية بصمت أبداً
    if (threadHandle_ != nullptr && threadHandle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(threadHandle_));
        threadHandle_ = nullptr;
    }
    if (processHandle_ != nullptr && processHandle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(processHandle_));
        processHandle_ = nullptr;
    }
}

Result<ProcessIdentity> WindowsOwnedDemoProcess::start(Deadline deadline) {
    if (!validDeadline(deadline)) {
        return Error{ErrorCode::InvalidArgument, "Start deadline is invalid or already expired."};
    }
    if (ownershipUncertain_) {
        return Error{ErrorCode::Conflict, "Cannot start: prior process ownership is uncertain."};
    }
    if (processHandle_ != nullptr) {
        const DWORD waitState = WaitForSingleObject(static_cast<HANDLE>(processHandle_), 0);
        if (waitState == WAIT_TIMEOUT) {
            return Error{ErrorCode::Conflict, "Owned target is already running."};
        }
        if (waitState != WAIT_OBJECT_0) {
            ownershipUncertain_ = true;
            return Error{ErrorCode::OutcomeUncertain, "Unable to verify prior process exit state."};
        }
        CloseHandle(static_cast<HANDLE>(processHandle_));
        processHandle_ = nullptr;
    }
    if (session_.empty() || configuration_.executablePath.empty() || configuration_.workingDirectory.empty()) {
        return Error{ErrorCode::InvalidArgument, "Session, executablePath, and workingDirectory are required."};
    }
    if (generation_ == (std::numeric_limits<Version>::max)()) {
        return Error{ErrorCode::LimitExceeded, "Generation counter overflow."};
    }

    const std::wstring wideExe = utf8ToWide(configuration_.executablePath);
    const std::wstring wideDir = utf8ToWide(configuration_.workingDirectory);
    if (wideExe.empty() || wideDir.empty()) {
        return Error{ErrorCode::InvalidArgument, "Executable or working directory contains invalid UTF-8."};
    }

    const std::filesystem::path exePath(wideExe);
    const std::filesystem::path dirPath(wideDir);
    if (!exePath.is_absolute() || !dirPath.is_absolute()) {
        return Error{ErrorCode::InvalidArgument, "Executable path and working directory must be absolute."};
    }

    std::error_code ec;
    if (!std::filesystem::exists(exePath, ec) || !std::filesystem::is_regular_file(exePath, ec)) {
        return Error{ErrorCode::NotFound, "Configured BookingBackend executable does not exist."};
    }
    if (!std::filesystem::exists(dirPath, ec) || !std::filesystem::is_directory(dirPath, ec)) {
        return Error{ErrorCode::NotFound, "Configured working directory does not exist."};
    }

    std::wstring commandLine = quoteWindowsArg(exePath.wstring());
    for (const auto& arg : configuration_.fixedArguments) {
        if (arg.find('\0') != std::string::npos) {
            return Error{ErrorCode::InvalidArgument, "Argument contains embedded NUL."};
        }
        const std::wstring wideArg = utf8ToWide(arg);
        if (!arg.empty() && wideArg.empty()) {
            return Error{ErrorCode::InvalidArgument, "Argument contains invalid UTF-8."};
        }
        commandLine.push_back(L' ');
        commandLine += quoteWindowsArg(wideArg);
    }
    std::vector<wchar_t> mutableCmdLine(commandLine.begin(), commandLine.end());
    mutableCmdLine.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    const BOOL created = CreateProcessW(
        exePath.c_str(),
        mutableCmdLine.data(),
        nullptr,
        nullptr,
        FALSE,
        CREATE_NO_WINDOW,
        nullptr,
        dirPath.c_str(),
        &si,
        &pi);

    if (!created) {
        return Error{ErrorCode::InternalError, "CreateProcessW failed to launch configured target."};
    }

    if (pi.hThread != nullptr) {
        CloseHandle(pi.hThread);
    }

    const DWORD pid = GetProcessId(pi.hProcess);
    const std::string token = creationTokenFromHandle(pi.hProcess);
    if (pid == 0 || token.empty()) {
        processHandle_ = pi.hProcess;
        ownershipUncertain_ = true;
        identity_.reset();
        return Error{ErrorCode::OutcomeUncertain, "Process created but identity verification failed."};
    }

    ++generation_;
    processHandle_ = pi.hProcess;
    stopRequested_ = false;
    identity_ = ProcessIdentity{
        session_,
        generation_,
        static_cast<std::uint64_t>(pid),
        token
    };
    return *identity_;
}

Result<ProcessObservation> WindowsOwnedDemoProcess::observe() {
    const UtcTime now = utcNow();
    if (!identity_ || processHandle_ == nullptr) {
        return ProcessObservation{
            ProcessIdentity{session_, generation_, 0, ""},
            ownershipUncertain_ ? ProcessState::Unknown : ProcessState::NotStarted,
            now,
            std::nullopt,
            stopRequested_
        };
    }
    if (ownershipUncertain_) {
        return ProcessObservation{*identity_, ProcessState::Unknown, now, std::nullopt, stopRequested_};
    }

    HANDLE hProc = static_cast<HANDLE>(processHandle_);
    const DWORD pid = GetProcessId(hProc);
    const std::string token = creationTokenFromHandle(hProc);
    if (pid != identity_->processId || token != identity_->creationToken) {
        ownershipUncertain_ = true;
        return ProcessObservation{*identity_, ProcessState::Unknown, now, std::nullopt, stopRequested_};
    }

    const DWORD waitResult = WaitForSingleObject(hProc, 0);
    if (waitResult == WAIT_TIMEOUT) {
        return ProcessObservation{*identity_, ProcessState::Running, now, std::nullopt, stopRequested_};
    }
    if (waitResult == WAIT_OBJECT_0) {
        DWORD rawCode = 0;
        std::optional<std::uint32_t> code;
        if (GetExitCodeProcess(hProc, &rawCode)) {
            code = static_cast<std::uint32_t>(rawCode);
        }
        return ProcessObservation{*identity_, ProcessState::Exited, now, code, stopRequested_};
    }

    ownershipUncertain_ = true;
    return ProcessObservation{*identity_, ProcessState::Unknown, now, std::nullopt, stopRequested_};
}

Status WindowsOwnedDemoProcess::requestGracefulStop(const ProcessIdentity& expected, Deadline deadline) {
    if (!validDeadline(deadline)) {
        return Error{ErrorCode::InvalidArgument, "Graceful stop deadline is invalid or expired."};
    }
    if (ownershipUncertain_ || !identity_ || processHandle_ == nullptr) {
        return Error{ErrorCode::NotOwner, "No verified owned process handle is available."};
    }
    if (!sameIdentity(*identity_, expected)) {
        return Error{ErrorCode::Stale, "Process identity or generation mismatch."};
    }

    HANDLE hProc = static_cast<HANDLE>(processHandle_);
    const DWORD pid = GetProcessId(hProc);
    const std::string token = creationTokenFromHandle(hProc);
    if (pid != identity_->processId || token != identity_->creationToken) {
        ownershipUncertain_ = true;
        return Error{ErrorCode::OutcomeUncertain, "Handle identity revalidation failed."};
    }

    stopRequested_ = true;
    const DWORD waitResult = WaitForSingleObject(hProc, 0);
    if (waitResult == WAIT_OBJECT_0) {
        return std::monostate{};
    }
    if (waitResult != WAIT_TIMEOUT) {
        ownershipUncertain_ = true;
        return Error{ErrorCode::OutcomeUncertain, "Wait on owned handle failed."};
    }
    return std::monostate{};
}

Status WindowsOwnedDemoProcess::forceStop(const ProcessIdentity& expected, Deadline deadline) {
    if (!validDeadline(deadline)) {
        return Error{ErrorCode::InvalidArgument, "Force stop deadline is invalid or expired."};
    }
    if (ownershipUncertain_ || !identity_ || processHandle_ == nullptr) {
        return Error{ErrorCode::NotOwner, "No verified owned process handle is available."};
    }
    if (!sameIdentity(*identity_, expected)) {
        return Error{ErrorCode::Stale, "Process identity or generation mismatch."};
    }

    HANDLE hProc = static_cast<HANDLE>(processHandle_);
    const DWORD pid = GetProcessId(hProc);
    const std::string token = creationTokenFromHandle(hProc);
    if (pid != identity_->processId || token != identity_->creationToken) {
        ownershipUncertain_ = true;
        return Error{ErrorCode::OutcomeUncertain, "Handle identity revalidation failed."};
    }

    stopRequested_ = true;
    if (WaitForSingleObject(hProc, 0) == WAIT_OBJECT_0) {
        return std::monostate{};
    }

    if (!TerminateProcess(hProc, 1)) {
        if (WaitForSingleObject(hProc, 0) == WAIT_OBJECT_0) {
            return std::monostate{};
        }
        ownershipUncertain_ = true;
        return Error{ErrorCode::OutcomeUncertain, "TerminateProcess on owned handle failed."};
    }

    const auto now = SteadyTime::clock::now();
    const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    const DWORD waitMs = remainingMs > 0
        ? static_cast<DWORD>((std::min<long long>)(remainingMs, 5000LL))
        : 0;

    const DWORD waitResult = WaitForSingleObject(hProc, waitMs);
    if (waitResult == WAIT_OBJECT_0) {
        return std::monostate{};
    }
    if (waitResult == WAIT_TIMEOUT) {
        return Error{ErrorCode::Expired, "Timed out waiting for owned process termination."};
    }
    ownershipUncertain_ = true;
    return Error{ErrorCode::OutcomeUncertain, "Wait after TerminateProcess returned an error."};
}

} // namespace rivive::p3_draft
