#include "p3_draft.hpp"

#ifdef RIVIVE_RS20
#include "OwnedDiagnosisBridge.h"
#include <stdexcept>
#endif
#include <memory>
#include <future>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace rivive::p3_draft {

ControllerRuntime::ControllerRuntime(Monitor& monitor, IncidentOrchestrator& core, OwnedDemoProcess& process,
                                     DesktopView& view, SettingsRepository& settings)
    : monitor_(monitor), core_(core), process_(process), view_(view), stopRequested_(true),
      settings_(settings), initialStartRequested_(false) {}

ControllerRuntime::~ControllerRuntime() {
    (void)stopMonitoring(SteadyTime::clock::now());
    if (worker_.joinable()) worker_.join();
}

Status ControllerRuntime::requestInitialStart() {
    std::lock_guard<std::mutex> lock(settingsMutex_);
    if (stopRequested_ || !settingsRequests_.empty() || initialStartRequested_.exchange(true))
        return Error{ErrorCode::Busy, "Setup unavailable or already queued"};
    return std::monostate{};
}

Status ControllerRuntime::requestSettingsSave(const TargetConfiguration& configuration) {
    std::lock_guard<std::mutex> lock(settingsMutex_);
    if (stopRequested_ || initialStartRequested_ || !settingsRequests_.empty())
        return Error{ErrorCode::Busy, "Settings unavailable or already queued"};
    settingsRequests_.push_back(configuration);
    return std::monostate{};
}

Status ControllerRuntime::processSettingsRequest() {
    TargetConfiguration next;
    {
        std::lock_guard<std::mutex> lock(settingsMutex_);
        if (settingsRequests_.empty()) return std::monostate{};
        next = settingsRequests_.front(); // Keep the slot occupied throughout I/O.
    }
    core_.publishSettingsResult(true, false, {});
    const auto save = [&]() -> Status {
        const auto observed = process_.observe();
        if (const auto* e = std::get_if<Error>(&observed)) return *e;
        const auto state = std::get<ProcessObservation>(observed).state;
        if (state != ProcessState::NotStarted && state != ProcessState::Exited)
            return Error{ErrorCode::Busy, "Settings require a stopped target"};
        const auto idle = core_.mayStartForSetup();
        if (const auto* e = std::get_if<Error>(&idle))
            return Error{ErrorCode::StorageUnavailable, e->sanitizedMessage};
        if (!std::get<bool>(idle) || stopRequested_)
            return Error{ErrorCode::Busy, "Cannot change settings during recovery or shutdown"};
        const auto written = settings_.save(next);
        if (const auto* e = std::get_if<Error>(&written);
            e && e->code != ErrorCode::Unsupported && e->code != ErrorCode::InvalidArgument &&
            e->code != ErrorCode::OutcomeUncertain)
            return Error{ErrorCode::StorageUnavailable, e->sanitizedMessage};
        return written;
    };
    const auto status = save();
    const auto* error = std::get_if<Error>(&status);
    core_.publishSettingsResult(false, !error, error ? std::optional<Error>{*error} : std::nullopt);
    std::lock_guard<std::mutex> lock(settingsMutex_);
    settingsRequests_.pop_front();
    return status;
}

Status ControllerRuntime::startMonitoring(const CaptureConfiguration& configuration) {
    // Lifecycle calls belong to the UI composition root. A joined session is
    // discarded with its core, so a new thread cannot inherit old decisions.
    if (worker_.joinable()) return Error{ErrorCode::Busy, "Monitoring session already started"};
    if (configuration.operationObservationLimit.count() <= 0)
        return Error{ErrorCode::InvalidArgument, "A positive operation deadline is required"};
#ifdef RIVIVE_RS20
    const auto loaded = settings_.load();
    if (const auto* e = std::get_if<Error>(&loaded)) return *e;
    const auto fixedTarget = std::get<TargetConfiguration>(loaded);
    if (fixedTarget.loopbackPort != configuration.loopbackPort)
        return Error{ErrorCode::Conflict, "Target changed before monitoring"};
#endif
    stopRequested_ = false;
    try {
        worker_ = std::thread([this, configuration
#ifdef RIVIVE_RS20
            , fixedTarget
#endif
        ] {
            // UI closures carry a value copy and a session lifetime check.
            // Destruction of the worker invalidates callbacks awaiting dispatch.
            const auto alive = std::make_shared<int>(0);
#ifdef RIVIVE_RS20
            IncidentId refreshedId;
            Version refreshedVersion = 0;
#endif
            const auto post = [&](std::optional<Error> error, bool final = false) {
                auto snapshot = core_.view();
                // A terminal owner failure also disables setup and decisions on the last UI frame.
                if (auto* v = std::get_if<OperatorView>(&snapshot); v && final && error) {
                    v->durable = false;
                    v->repairsBlocked = true;
                    v->visibleError = error;
                }
                // A persisted PID may belong to a previous session. Only the
                // owning worker can supply the current observation for display.
                if (auto* v = std::get_if<OperatorView>(&snapshot); v && v->durable) {
                    const auto observed = process_.observe();
                    if (const auto* live = std::get_if<ProcessObservation>(&observed)) v->process = *live;
                }
#ifdef RIVIVE_RS20
                // History is a separate query. Refresh it once after a confirmed
                // closure, on the owner queue, without replaying any operation.
                if (auto* v = std::get_if<OperatorView>(&snapshot);
                    v && v->durable && v->current && !v->historyPending && !stopRequested_) {
                    const auto& record = *v->current;
                    const auto& incident = record.incident;
                    if ((incident.status == IncidentStatus::Declined ||
                         incident.status == IncidentStatus::Recovered ||
                         incident.status == IncidentStatus::Unresolved) &&
                        (refreshedId != incident.id || refreshedVersion != record.recordVersion)) {
                        if (std::holds_alternative<std::monostate>(core_.requestHistory(0, 20))) {
                            refreshedId = incident.id;
                            refreshedVersion = record.recordVersion;
                            v->historyPending = true;
                            v->historyError.reset();
                        }
                    }
                }
#endif
                const auto delivered = final ? std::make_shared<std::promise<void>>() : nullptr;
                view_.postToUi([view = &view_, session = std::weak_ptr<int>(alive),
                                snapshot = std::move(snapshot), error, delivered] {
                    if (session.expired()) return;
                    if (const auto* v = std::get_if<OperatorView>(&snapshot)) view->render(*v);
                    if (error) view->showError(*error);
                    if (delivered) delivered->set_value();
                });
                // Keep only a terminal notification alive until delivery or
                // cancellation. Joining the worker never depends on the UI.
                if (delivered) {
                    auto done = delivered->get_future();
                    while (!stopRequested_ && done.wait_for(std::chrono::milliseconds{5}) == std::future_status::timeout) {}
                }
            };
            const auto opened = core_.reconcileAfterRestart();
            std::optional<Error> failure;
            if (const auto* e = std::get_if<Error>(&opened)) failure = *e;
            bool monitoring = false;
            if (!failure && !stopRequested_) {
                const auto started = monitor_.start(configuration);
                if (const auto* e = std::get_if<Error>(&started)) failure = *e;
                else monitoring = true;
            }
            if (monitoring) post({});
            const auto deadline = [&] { return SteadyTime::clock::now() + configuration.operationObservationLimit; };
#ifdef RIVIVE_RS20
            #include "RS20Owner.inc"
            auto nextCheck = SteadyTime::clock::now();
            try {
#endif
            while (monitoring && !stopRequested_) {
                std::optional<Error> error;
                const auto tick = monitor_.tick(deadline());
                if (stopRequested_) break;
                if (const auto* e = std::get_if<Error>(&tick)) {
                    failure = *e;
                    break;
                }
                if (initialStartRequested_) {
                    const auto observed = process_.observe();
                    if (const auto* e = std::get_if<Error>(&observed)) error = *e;
                    else {
                        const auto state = std::get<ProcessObservation>(observed).state;
                        const auto idle = core_.mayStartForSetup();
                        if (const auto* gateError = std::get_if<Error>(&idle)) {
                            failure = *gateError;
                            break;
                        }
                        else if (!std::get<bool>(idle) ||
                                 (state != ProcessState::NotStarted && state != ProcessState::Exited))
                            error = Error{ErrorCode::Busy, "Setup blocked by target or incident"};
                        else if (!stopRequested_) {
                            const auto launched = process_.start(deadline());
                            if (const auto* launchError = std::get_if<Error>(&launched)) error = *launchError;
                        }
                    }
                    initialStartRequested_ = false;
                    if (!stopRequested_) post(error);
                }
                if (stopRequested_) break;
                bool settings;
                {
                    std::lock_guard<std::mutex> lock(settingsMutex_);
                    settings = !settingsRequests_.empty();
                }
                if (settings) {
                    const auto result = processSettingsRequest();
                    if (const auto* e = std::get_if<Error>(&result)) {
                        if (e->code == ErrorCode::StorageUnavailable || e->code == ErrorCode::OutcomeUncertain) {
                            failure = *e;
                            break;
                        }
                        post(*e);
                    } else post({});
                }
                if (stopRequested_) break;
#ifdef RIVIVE_RS20
                // Drain a capture batch before considering any diagnosis. A second
                // response can be in a later packet poll. Stop on admission loss.
                for (int stage = 0; stage < 8 && !stopRequested_; ++stage) {
                    const auto work = core_.processPending(64, deadline());
                    if (const auto* problem = std::get_if<Error>(&work)) {
                        const auto current = std::get<OperatorView>(core_.view());
                        if (!current.durable) failure = *problem;
                        else post(*problem);
                        break;
                    }
                    const auto count = std::get<std::size_t>(work);
                    if (count) post({});
                    else if (stage || SteadyTime::clock::now() < nextCheck) break;
                    nextCheck = SteadyTime::clock::now() + std::chrono::milliseconds(100);
                    const auto advanced = progress();
                    if (const auto* problem = std::get_if<Error>(&advanced)) {
                        failure = *problem;
                        break;
                    }
                }
                if (failure) break;
#else
                const auto work = core_.processPending(1, deadline());
                if (const auto* e = std::get_if<Error>(&work)) {
                    const auto state = core_.view();
                    if (!std::get<OperatorView>(state).durable) {
                        failure = *e;
                        break;
                    }
                    post(*e);
                } else if (std::get<std::size_t>(work)) post({});
#endif
            }
#ifdef RIVIVE_RS20
            } catch (const std::exception&) {
                failure = Error{ErrorCode::OutcomeUncertain, "Observation or owner work interrupted. No replay."};
            }
            try { if (monitoring) monitor_.stop(); }
            catch (...) { failure = Error{ErrorCode::OutcomeUncertain, "Monitor shutdown incomplete"}; }
#else
            if (monitoring) monitor_.stop();
#endif
            if (failure && !stopRequested_) post(failure, true);
            stopRequested_ = true;
            initialStartRequested_ = false;
            {
                std::lock_guard<std::mutex> lock(settingsMutex_);
                if (!settingsRequests_.empty()) {
                    settingsRequests_.clear();
                    core_.publishSettingsResult(false, false, Error{ErrorCode::Busy, "Session ended"});
                }
            }
        });
    } catch (const std::system_error&) {
        stopRequested_ = true;
        return Error{ErrorCode::InternalError, "Cannot create monitoring worker"};
    }
    return std::monostate{};
}

Status ControllerRuntime::stopMonitoring(Deadline deadline) {
    const bool firstRequest = !stopRequested_.exchange(true);
    if (!worker_.joinable()) return std::monostate{};
    if (worker_.get_id() == std::this_thread::get_id())
        return Error{ErrorCode::NotOwner, "The worker cannot join itself"};
    // A preparation may still be in save(). Notify the owner through the
    // existing queue. Never interpret shutdown as proof of non-execution.
    if (firstRequest) {
        const auto snapshot = core_.view();
        const auto& view = std::get<OperatorView>(snapshot);
        if (view.durable && view.current && view.current->incident.status == IncidentStatus::AwaitingApproval) {
            const auto& i = view.current->incident;
            const auto at = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
            (void)core_.enqueue({"shutdown-" + i.id + "-" + std::to_string(i.revision), i.id, i.revision, at,
                                 ControlEvent{ControlEventKind::PlanInvalidated, {}, "PlanCancelled"}});
        }
    }
#ifdef _WIN32
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - SteadyTime::clock::now()).count();
    const auto wait = remaining <= 0 ? 0UL :
        remaining >= INFINITE ? INFINITE - 1 : static_cast<DWORD>(remaining);
    const auto result = WaitForSingleObject(worker_.native_handle(), wait);
    if (result == WAIT_TIMEOUT) return Error{ErrorCode::Expired, "Shutdown still pending"};
    if (result != WAIT_OBJECT_0) return Error{ErrorCode::InternalError, "Cannot wait for monitoring worker"};
#else
    if (SteadyTime::clock::now() >= deadline) return Error{ErrorCode::Expired, "Shutdown still pending"};
#endif
    worker_.join();
    return std::monostate{};
}

} // namespace rivive::p3_draft
