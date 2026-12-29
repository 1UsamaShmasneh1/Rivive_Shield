#include "p3_draft.hpp"

#include <algorithm>
#include <limits>

namespace rivive::p3_draft {

IncidentOrchestrator::IncidentOrchestrator(
    IncidentRepository& repository, DiagnosticAgent& diagnosis, RepairExecutor& executor,
    RecoveryVerifier& verifier, const IncidentStateMachine& stateMachine, Now now,
    std::size_t queueCapacity)
    : repository_(repository), diagnosis_(diagnosis), executor_(executor), verifier_(verifier),
      stateMachine_(stateMachine), now_(std::move(now)), queueCapacity_(queueCapacity),
      repairsBlocked_(true), volatileFailure_(Error{ErrorCode::Busy, "Initial load required"}),
      publishedView_{} {
    publishedView_.repairsBlocked = true;
    publishedView_.visibleError = volatileFailure_;
}

Status IncidentOrchestrator::enqueue(IncidentEvent event) {
    if (event.id.empty() || event.incidentId.empty())
        return Error{ErrorCode::InvalidArgument, "Missing event or incident identity"};
    // An execution result is consumed synchronously by the claiming owner.
    // A callback cannot supply a replacement for an interrupted operation.
    if (std::holds_alternative<ExecutionResult>(event.payload))
        return Error{ErrorCode::NotOwner, "Only the live executor may supply a result"};
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (!std::holds_alternative<Evidence>(event.payload)) {
        std::lock_guard<std::mutex> viewLock(viewMutex_);
        if (!publishedView_.durable)
            return Error{ErrorCode::Busy, "Reconcile storage before accepting decisions"};
    }
    if (events_.size() >= queueCapacity_)
        return Error{ErrorCode::LimitExceeded, "Incident event queue is full"};
    events_.push_back(std::move(event));
    return std::monostate{};
}

Status IncidentOrchestrator::reconcileAfterRestart() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        const auto caller = std::this_thread::get_id();
        if (ownerThread_ == std::thread::id{}) ownerThread_ = caller;
        if (caller != ownerThread_)
            return Error{ErrorCode::NotOwner, "Only the incident owner can reconcile"};
        // A retry after a lost receipt must not drain an earlier queued approval.
        std::lock_guard<std::mutex> viewLock(viewMutex_);
        publishedView_.repairsBlocked = true;
        publishedView_.durable = false;
        events_.erase(std::remove_if(events_.begin(), events_.end(), [](const auto& e) {
            return !std::holds_alternative<Evidence>(e.payload);
        }), events_.end());
    }

    // Each repository instance is bound to one configured target.
    auto result = repository_.loadPending();
    std::optional<Error> failure;
    if (const auto* error = std::get_if<Error>(&result)) {
        failure = *error;
    } else {
        auto& pending = std::get<std::vector<IncidentRecord>>(result);
        if (pending.size() > 1) {
            failure = Error{ErrorCode::Conflict, "Multiple pending incidents for this target"};
        } else if (pending.empty()) {
            current_.reset();
        } else {
            const auto& record = pending.front();
            if (record.incident.id.empty() || record.recordVersion == 0 || record.incident.revision == 0)
                failure = Error{ErrorCode::Conflict, "Invalid pending incident identity or version"};
            else if (record.incident.status == IncidentStatus::Recovered ||
                     record.incident.status == IncidentStatus::Declined ||
                     record.incident.status == IncidentStatus::Unresolved)
                failure = Error{ErrorCode::Conflict, "Pending record has a terminal state"};
            else
                current_ = std::move(pending.front());
        }
    }

    // Restart never resumes a prepared or dispatched action. A persisted
    // execution with a missing result remains unresolved, including after reopen.
    if (!failure && current_ && !current_->attempts.empty() && !current_->incident.plans.empty()) {
        const auto& attempt = current_->attempts.back();
        const auto& plan = current_->incident.plans.back();
        if (current_->recordVersion == std::numeric_limits<Version>::max() ||
            current_->incident.revision == std::numeric_limits<Version>::max()) {
            failure = Error{ErrorCode::LimitExceeded, "Restart version exhausted"};
        } else if (attempt.status == AttemptStatus::Dispatching && current_->incident.status == IncidentStatus::Executing) {
            const auto at = now_();
            const ExecutionResult lost{attempt.id, ExecutionOutcome::Uncertain, {},
                Error{ErrorCode::OutcomeUncertain, "No confirmed result on controller restart"}, at};
            const IncidentEvent event{"restart-" + attempt.id,current_->incident.id,current_->incident.revision,at,lost};
            const auto decision = stateMachine_.apply(*current_,event);
            if (const auto* e = std::get_if<Error>(&decision)) failure = *e;
            else {
                auto next = *current_;
                ++next.recordVersion;
                next.incident.revision = std::get<Transition>(decision).nextRevision;
                next.incident.status = std::get<Transition>(decision).to;
                next.attempts.back().status = AttemptStatus::Uncertain;
                next.executions.push_back(lost);
                next.acceptedEventIds.push_back(event.id);
                const auto persisted = repository_.save(next,current_->recordVersion);
                const auto* receipt = std::get_if<SaveReceipt>(&persisted);
                if (!receipt || receipt->incidentId != next.incident.id || receipt->recordVersion != next.recordVersion)
                    failure = Error{ErrorCode::OutcomeUncertain,"Could not confirm restart reconciliation"};
                else current_ = std::move(next);
            }
        } else if (attempt.status == AttemptStatus::Prepared && current_->incident.status == IncidentStatus::AwaitingApproval &&
                   attempt.planId == plan.id && attempt.planRevision == plan.revision) {
            const auto id = current_->incident.id;
            const auto aid = attempt.id;
            const auto version = current_->recordVersion;
            const auto revision = current_->incident.revision;
            const auto termination = std::find_if(current_->preparedTerminations.begin(),
                current_->preparedTerminations.end(), [&](const auto& t){ return t.attemptId == aid; });
            if (attempt.incidentId != id || attempt.dispatchClaimedAt || aid.empty() ||
                (termination != current_->preparedTerminations.end() &&
                 (termination->terminatedAt < attempt.preparedAt ||
                  (termination->reasonCode != "ControllerRestart" && termination->reasonCode != "PlanInvalidated" &&
                   termination->reasonCode != "PlanExpired" && termination->reasonCode != "PlanCancelled")))) {
                failure = Error{ErrorCode::Conflict, "Inconsistent preparation"};
            } else if (termination == current_->preparedTerminations.end()) {
                const auto retired = repository_.terminatePreparedAttempt(id, aid, version, now_(), "ControllerRestart");
                if (const auto* e = std::get_if<Error>(&retired)) failure = *e;
                else if (const auto& receipt = std::get<SaveReceipt>(retired);
                         receipt.incidentId != id || receipt.recordVersion != version + 1)
                    failure = Error{ErrorCode::OutcomeUncertain, "Unconfirmed retirement receipt"};
                else {
                    auto refreshed = repository_.load(id);
                    const auto* r = std::get_if<IncidentRecord>(&refreshed);
                    if (const auto* err = std::get_if<Error>(&refreshed)) failure = *err;
                    else if (!r || r->incident.id != id || r->recordVersion != version + 1 ||
                             r->incident.revision != revision || r->incident.status != IncidentStatus::AwaitingApproval ||
                             r->attempts.size() != current_->attempts.size() || r->attempts.back().id != aid ||
                             r->attempts.back().incidentId != id || r->attempts.back().approvalId != attempt.approvalId ||
                             r->incident.plans.empty() || r->incident.plans.back().id != plan.id ||
                             r->incident.plans.back().revision != plan.revision ||
                             r->attempts.back().status != AttemptStatus::Prepared || r->attempts.back().dispatchClaimedAt ||
                             r->attempts.back().planId != plan.id || r->attempts.back().planRevision != plan.revision ||
                             r->preparedTerminations.size() != current_->preparedTerminations.size() + 1 ||
                             r->preparedTerminations.back().attemptId != aid ||
                             r->preparedTerminations.back().terminatedAt < attempt.preparedAt ||
                             r->preparedTerminations.back().reasonCode != "ControllerRestart")
                        failure = Error{ErrorCode::OutcomeUncertain, "Retirement readback mismatch"};
                    else current_ = std::get<IncidentRecord>(std::move(refreshed));
                }
            }
            // Also covers a crash between termination and plan invalidation.
            if (!failure) {
                const IncidentEvent invalidate{"invalidate-" + aid, id, revision, now_(),
                    ControlEvent{ControlEventKind::PlanInvalidated, {}, "Retired preparation"}};
                const auto decision = stateMachine_.apply(*current_, invalidate);
                if (const auto* e = std::get_if<Error>(&decision)) failure = *e;
                else if (current_->recordVersion == std::numeric_limits<Version>::max())
                    failure = Error{ErrorCode::LimitExceeded, "Invalidation version exhausted"};
                else {
                    auto next = *current_;
                    ++next.recordVersion;
                    next.incident.status = std::get<Transition>(decision).to;
                    next.incident.revision = std::get<Transition>(decision).nextRevision;
                    next.acceptedEventIds.push_back(invalidate.id);
                    const auto saved = repository_.save(next, current_->recordVersion);
                    const auto* receipt = std::get_if<SaveReceipt>(&saved);
                    if (!receipt || receipt->incidentId != id || receipt->recordVersion != next.recordVersion)
                        failure = Error{ErrorCode::OutcomeUncertain, "Invalidation not confirmed"};
                    else current_ = std::move(next);
                }
            }
        }
    }
    volatileFailure_ = failure;
    // These are historical attempts. Reload never creates authority to execute one.
    repairsBlocked_ = failure.has_value() || (current_ &&
        (current_->incident.status == IncidentStatus::Executing ||
         current_->incident.status == IncidentStatus::Verifying ||
         std::any_of(current_->attempts.begin(), current_->attempts.end(), [&](const RepairAttempt& attempt) {
             if (attempt.status == AttemptStatus::Dispatching || attempt.status == AttemptStatus::Uncertain)
                 return true;
             return attempt.status == AttemptStatus::Prepared &&
                 std::none_of(current_->preparedTerminations.begin(), current_->preparedTerminations.end(),
                     [&](const PreparedAttemptTermination& end) { return end.attemptId == attempt.id; });
         })));

    std::lock_guard<std::mutex> lock(viewMutex_);
    publishedView_.durable = !failure;
    publishedView_.current = current_;
    publishedView_.repairsBlocked = repairsBlocked_;
    publishedView_.visibleError = failure;
    if (failure) return *failure;
    return std::monostate{};
}

Result<std::size_t> IncidentOrchestrator::processPending(std::size_t maximum, Deadline deadline) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (ownerThread_ != std::this_thread::get_id())
            return Error{ErrorCode::NotOwner, "Load the target on its owner thread first"};
    }
    if (volatileFailure_) return *volatileFailure_;

    const auto block = [&](Error error) -> Result<std::size_t> {
        volatileFailure_ = error;
        repairsBlocked_ = true;
        std::lock_guard<std::mutex> lock(viewMutex_);
        publishedView_.durable = false;
        publishedView_.current = current_;
        publishedView_.repairsBlocked = true;
        publishedView_.visibleError = error;
        return error;
    };
    std::size_t processed = 0;
    if (maximum && SteadyTime::clock::now() < deadline) {
        bool requested;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            requested = !historyRequests_.empty() && events_.empty();
        }
        if (requested) {
            const auto page = processHistoryRequest();
            if (const auto* e = std::get_if<Error>(&page)) return block(*e);
            ++processed;
        }
    }
    while (processed < maximum && std::chrono::steady_clock::now() < deadline) {
        IncidentEvent event;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (events_.empty()) break;
            event = std::move(events_.front());
            events_.pop_front();
        }

        const auto* evidence = std::get_if<Evidence>(&event.payload);
        const bool creating = !current_.has_value();
        if (creating && (!evidence || event.expectedRevision != 0))
            return Error{ErrorCode::NotFound, "Initial observation required"};
        if (!creating && event.incidentId != current_->incident.id)
            return Error{ErrorCode::Conflict, "Event addresses a different incident"};

        if (event.observedAt > now_() || (evidence && evidence->observedAt > event.observedAt))
            return Error{ErrorCode::InvalidArgument, "Future observation"};
        const auto* control = std::get_if<ControlEvent>(&event.payload);
        const bool manualProposal = control && control->kind == ControlEventKind::ManualStopProposal;
        // Verification can receive a proposal. The state machine still rejects outstanding claims and uncertain effects.
        const bool proposingWhileVerifying = manualProposal && current_ && current_->incident.status == IncidentStatus::Verifying;
        if (repairsBlocked_ && !evidence && !proposingWhileVerifying && !std::holds_alternative<VerificationBatch>(event.payload))
            return Error{ErrorCode::Busy, "Outstanding recovery must be reconciled first"};
        IncidentRecord initial{};
        if (creating) {
            auto& first = initial.incident;
            first.id = event.incidentId;
            first.detectedAt = event.observedAt;
            first.status = IncidentStatus::Detected;
            first.kind = IncidentKind::Unknown;
            if (const auto* p = std::get_if<ProcessObservation>(&evidence->observation);
                p && p->state == ProcessState::Exited && !p->controllerRequestedStop) first.kind = IncidentKind::ProcessExited;
            if (const auto* h = std::get_if<HttpObservation>(&evidence->observation);
                h && h->outcome == HttpOutcome::Completed && h->statusCode && *h->statusCode >= 500)
                first.kind = IncidentKind::HttpErrorResponse;
            if (const auto* d = std::get_if<DatabaseCheck>(&evidence->observation);
                d && (d->integrity == CheckOutcome::Failed || d->foreignKeys == CheckOutcome::Failed))
                first.kind = IncidentKind::DatabaseCheckFailed;
            if (first.kind == IncidentKind::Unknown)
                return Error{ErrorCode::Unsupported, "No supported incident for initial observation"};
        }
        const auto& prior = creating ? initial : *current_;
        if (std::find(prior.acceptedEventIds.begin(), prior.acceptedEventIds.end(), event.id) !=
            prior.acceptedEventIds.end())
            return Error{ErrorCode::Unsupported, "Replay requires authoritative event payload lookup"};
        if (evidence && creating) {
            const auto* p = std::get_if<ProcessObservation>(&evidence->observation);
            const auto* h = std::get_if<HttpObservation>(&evidence->observation);
            const auto* d = std::get_if<DatabaseCheck>(&evidence->observation);
            if (evidence->id.empty() || evidence->observedAt > event.observedAt ||
                !((p && evidence->kind==EvidenceKind::Process && evidence->observedAt==p->observedAt) ||
                  (h && evidence->kind==EvidenceKind::Http && evidence->observedAt==h->observedAt) ||
                  (d && evidence->kind==EvidenceKind::Database && evidence->observedAt==d->checkedAt)))
                return Error{ErrorCode::InvalidArgument, "Invalid initial observation"};
        }
        if (prior.recordVersion == std::numeric_limits<Version>::max() ||
            prior.incident.revision == std::numeric_limits<Version>::max())
            return Error{ErrorCode::LimitExceeded, "Incident version exhausted"};

        const auto* approval = std::get_if<Approval>(&event.payload);
        const bool dispatch = approval && approval->decision == ApprovalDecision::Approve;
        const auto superseded = [&] {
            std::lock_guard<std::mutex> lock(queueMutex_);
            // A full queue cannot prove that a cancellation was admitted.
            if (events_.size() >= queueCapacity_) return true;
            return std::any_of(events_.begin(), events_.end(), [&](const auto& pending) {
                return pending.incidentId == event.incidentId && pending.expectedRevision == event.expectedRevision &&
                    (std::holds_alternative<Evidence>(pending.payload) ||
                     std::holds_alternative<ControlEvent>(pending.payload));
            });
        };
        if (dispatch) {
            if (prior.recordVersion > std::numeric_limits<Version>::max() - 3 ||
                prior.incident.revision > std::numeric_limits<Version>::max() - 2)
                return Error{ErrorCode::LimitExceeded, "Insufficient versions to finish the attempt"};
            if (prior.incident.plans.empty() || now_() >= prior.incident.plans.back().expiresAt)
                return Error{ErrorCode::Expired, "No current plan"};
            if (std::any_of(prior.attempts.begin(), prior.attempts.end(), [&](const auto& a) {
                    return a.planId == approval->planId && a.planRevision == approval->planRevision;
                }))
                return Error{ErrorCode::Conflict, "A new plan is required"};
            if (superseded())
                return Error{ErrorCode::Stale, "Reassess queued evidence or invalidation before approval"};
        }
        if (manualProposal && control->proposedPlan && now_() >= control->proposedPlan->expiresAt)
            return Error{ErrorCode::Expired, "Manual proposal expired before processing"};
        auto decision = creating
            ? Result<Transition>{Transition{IncidentStatus::Detected, IncidentStatus::Detected, 1, "Detected"}}
            : stateMachine_.apply(prior, event);
        if (const auto* error = std::get_if<Error>(&decision)) return *error;
        if (std::get<Transition>(decision).to == IncidentStatus::Recovered) {
            // A well-formed all-pass envelope is a request to verify, never a
            // substitute for the verifier's live process and connection checks.
            const auto& incident = prior.incident;
            const auto audit = std::find_if(incident.evidence.rbegin(), incident.evidence.rend(),
                [](const auto& e) { return e.kind == EvidenceKind::Database; });
            if (audit == incident.evidence.rend() || !std::holds_alternative<DatabaseCheck>(audit->observation))
                return Error{ErrorCode::Conflict, "Missing stopped database check"};
            const auto proof = verifier_.verify(incident.plans.back(), prior.attempts.back(),
                prior.executions.back(), std::get<DatabaseCheck>(audit->observation),
                std::get<VerificationBatch>(event.payload).evidence, deadline);
            if (const auto* error = std::get_if<Error>(&proof)) return *error;
            event.payload = std::get<VerificationBatch>(proof);
            event.observedAt = now_();
            decision = stateMachine_.apply(prior, event);
            if (const auto* error = std::get_if<Error>(&decision)) return *error;
            if (std::get<Transition>(decision).to != IncidentStatus::Recovered || superseded() ||
                SteadyTime::clock::now() >= deadline)
                return Error{ErrorCode::Conflict, "Independent recovery verification incomplete"};
        }
        const auto& transition = std::get<Transition>(decision);
        if (transition.from != prior.incident.status)
            return Error{ErrorCode::Conflict, "Unexpected transition source"};

        IncidentRecord updated = prior;
        ++updated.recordVersion;
        updated.incident.revision = transition.nextRevision;
        updated.incident.status = transition.to;
        if (evidence) updated.incident.evidence.push_back(*evidence);
        if (const auto* d = std::get_if<DiagnosisResult>(&event.payload)) {
            updated.incident.ruleAudits.push_back(d->audit);
            if (d->proposedPlan) updated.incident.plans.push_back(*d->proposedPlan);
        }
        if (const auto* a = std::get_if<Approval>(&event.payload)) {
            updated.incident.approvals.push_back(*a);
            if (a->decision == ApprovalDecision::Approve)
                updated.attempts.push_back({"attempt-" + a->id, event.incidentId, a->planId, a->planRevision,
                    a->id, AttemptStatus::Prepared, event.observedAt, std::nullopt});
        }
        if (const auto* v = std::get_if<VerificationBatch>(&event.payload)) updated.verifications.push_back(*v);
        if (manualProposal)
            updated.incident.plans.push_back(*control->proposedPlan);
        updated.acceptedEventIds.push_back(event.id);
        const auto saved = repository_.save(updated, prior.recordVersion);
        const auto* receipt = std::get_if<SaveReceipt>(&saved);
        if (!receipt || receipt->incidentId != updated.incident.id ||
            receipt->recordVersion != updated.recordVersion) {
            const auto* error = std::get_if<Error>(&saved);
            return block(error ? *error : Error{ErrorCode::OutcomeUncertain, "Unexpected save receipt"});
        }
        current_ = std::move(updated);
        if (dispatch) {
            // Only this call holds a fresh preparation receipt. Never dispatch
            // by scanning stored attempts, including after a failed owner tick.
            repairsBlocked_ = true;
            {
                std::lock_guard<std::mutex> lock(viewMutex_);
                publishedView_.current = current_;
                publishedView_.repairsBlocked = true;
            }
            const auto& prepared = current_->attempts.back();
            // No queue lock spans the write. A competing observation or
            // invalidation arriving during save also precludes a new claim.
            if (superseded())
                return block({ErrorCode::Stale, "Preparation superseded during save. Reconciliation required"});
            if (SteadyTime::clock::now() >= deadline || now_() >= current_->incident.plans.back().expiresAt)
                return block({ErrorCode::Expired, "Approval expired before dispatch"});
            const auto result = executor_.executeOnce(prepared.planId, prepared.approvalId, prepared.id,
                                                       event.incidentId, deadline);
            if (const auto* error = std::get_if<Error>(&result)) return block(*error);
            const auto& execution = std::get<ExecutionResult>(result);
            auto read = repository_.load(event.incidentId);
            if (const auto* error = std::get_if<Error>(&read)) return block(*error);
            auto& claim = std::get<IncidentRecord>(read);
            if (claim.incident.id != event.incidentId || claim.recordVersion != receipt->recordVersion + 1 ||
                claim.incident.revision != current_->incident.revision + 1 ||
                claim.incident.status != IncidentStatus::Executing || claim.attempts.size() != current_->attempts.size() ||
                claim.acceptedEventIds != current_->acceptedEventIds || claim.incident.approvals.empty() ||
                claim.incident.approvals.back().id != prepared.approvalId || execution.attemptId != prepared.id ||
                claim.attempts.back().id != prepared.id || claim.attempts.back().approvalId != prepared.approvalId ||
                claim.attempts.back().planId != prepared.planId || claim.attempts.back().planRevision != prepared.planRevision ||
                claim.attempts.back().status != AttemptStatus::Dispatching || !claim.attempts.back().dispatchClaimedAt)
                return block({ErrorCode::OutcomeUncertain, "Missing matching durable claim"});
            const IncidentEvent completion{"result-" + prepared.id, event.incidentId,
                                            claim.incident.revision, now_(), execution};
            const auto outcome = stateMachine_.apply(claim, completion);
            if (const auto* error = std::get_if<Error>(&outcome)) return block(*error);
            const auto expected = claim.recordVersion;
            ++claim.recordVersion;
            claim.incident.revision = std::get<Transition>(outcome).nextRevision;
            claim.incident.status = std::get<Transition>(outcome).to;
            claim.attempts.back().status = execution.outcome == ExecutionOutcome::Applied ? AttemptStatus::Succeeded :
                execution.outcome == ExecutionOutcome::KnownFailure ? AttemptStatus::Failed : AttemptStatus::Uncertain;
            claim.executions.push_back(execution);
            claim.acceptedEventIds.push_back(completion.id);
            const auto persisted = repository_.save(claim, expected);
            if (const auto* error = std::get_if<Error>(&persisted)) return block(*error);
            const auto& confirmed = std::get<SaveReceipt>(persisted);
            if (confirmed.incidentId != event.incidentId || confirmed.recordVersion != claim.recordVersion)
                return block({ErrorCode::OutcomeUncertain, "Unconfirmed execution outcome"});
            current_ = std::move(claim);
        }
        repairsBlocked_ = current_->incident.status == IncidentStatus::Executing ||
            current_->incident.status == IncidentStatus::Verifying ||
            std::any_of(current_->attempts.begin(), current_->attempts.end(), [&](const auto& a) {
                return a.status == AttemptStatus::Uncertain || a.status == AttemptStatus::Dispatching ||
                    (a.status == AttemptStatus::Prepared && std::none_of(current_->preparedTerminations.begin(),
                        current_->preparedTerminations.end(), [&](const auto& end){return end.attemptId == a.id;}));
            });
        {
            std::lock_guard<std::mutex> lock(viewMutex_);
            publishedView_.current = current_;
            publishedView_.repairsBlocked = repairsBlocked_;
        }
        if (transition.to == IncidentStatus::Recovered || transition.to == IncidentStatus::Unresolved ||
            transition.to == IncidentStatus::Declined) current_.reset();
        ++processed;
    }
    return processed;
}

Result<OperatorView> IncidentOrchestrator::view() const {
    OperatorView snapshot;
    {
        std::lock_guard<std::mutex> lock(viewMutex_);
        snapshot = publishedView_;
    }
    if (snapshot.durable && snapshot.current) {
        // Project a bounded suffix of committed HTTP observations. Queued
        // evidence and observations from an unconfirmed write stay private.
        const auto& evidence = snapshot.current->incident.evidence;
        auto& activity = snapshot.recentActivity;
        for (auto it = evidence.rbegin(); it != evidence.rend() && activity.size() < queueCapacity_; ++it) {
            if (it->kind != EvidenceKind::Http) continue;
            if (const auto* http = std::get_if<HttpObservation>(&it->observation))
                activity.push_back(*http);
        }
        std::reverse(activity.begin(), activity.end());
    }
    return snapshot;
}

Status IncidentOrchestrator::requestHistory(std::size_t offset, std::size_t limit) {
    if (!limit || limit > 100 || offset > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()) - limit)
        return Error{ErrorCode::LimitExceeded, "Invalid history page"};
    std::scoped_lock lock(queueMutex_, viewMutex_);
    if (!queueCapacity_ || publishedView_.historyPending)
        return Error{ErrorCode::Busy, "History page pending"};
    historyRequests_.emplace_back(offset, limit);
    publishedView_.historyPending = true;
    publishedView_.historyError.reset();
    return std::monostate{};
}

Status IncidentOrchestrator::processHistoryRequest() {
    std::pair<std::size_t, std::size_t> page;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (historyRequests_.empty()) return std::monostate{};
        page = historyRequests_.front();
        historyRequests_.pop_front();
    }
    auto result = repository_.history(page.first, page.second);
    std::lock_guard<std::mutex> lock(viewMutex_);
    publishedView_.historyPending = false;
    if (const auto* error = std::get_if<Error>(&result)) {
        publishedView_.historyError = *error;
        return *error;
    }
    publishedView_.historyOffset = page.first;
    publishedView_.historyPage = std::get<std::vector<IncidentRecord>>(std::move(result));
    return std::monostate{};
}

void IncidentOrchestrator::publishSettingsResult(bool pending, bool saved, std::optional<Error> error) {
    std::scoped_lock lock(queueMutex_, viewMutex_);
    if (ownerThread_ != std::this_thread::get_id()) return;
    publishedView_.settingsPending = pending;
    publishedView_.settingsSaved = saved && !pending && !error;
    publishedView_.settingsError = std::move(error);
}

Status IncidentOrchestrator::proposeManualStop(const IncidentId& id, const ProcessIdentity& expected,
                                              const PlanId& planId, UtcTime expiresAt) {
    const auto at = now_();
    const auto snapshot = view();
    const auto& v = std::get<OperatorView>(snapshot);
    if (planId.empty() || id.empty() || expiresAt <= at)
        return Error{ErrorCode::InvalidArgument, "Invalid manual proposal"};
    if (!v.durable || !v.current || v.current->incident.id != id ||
        (v.repairsBlocked && v.current->incident.status != IncidentStatus::Verifying))
        return Error{ErrorCode::Conflict, "No eligible incident"};
    const auto& i = v.current->incident;
    const auto latest = std::find_if(i.evidence.rbegin(), i.evidence.rend(),
        [](const auto& e) { return e.kind == EvidenceKind::Process; });
    if (latest == i.evidence.rend() || (!i.plans.empty() && i.plans.back().revision == std::numeric_limits<Version>::max()))
        return Error{ErrorCode::Conflict, "Missing process or plan revision"};
    const RepairPlan proposal{planId, id, i.plans.empty() ? 1 : i.plans.back().revision + 1,
        ActionId::ForceStopOwnedTarget, expected, {latest->id}, at, expiresAt, "Operator proposal only"};
    const IncidentEvent event{"manual-" + planId, id, i.revision, at,
        ControlEvent{ControlEventKind::ManualStopProposal, proposal, "ManualStopProposal"}};
    const auto checked = stateMachine_.apply(*v.current, event);
    if (const auto* error = std::get_if<Error>(&checked)) return *error;
    return enqueue(event);
}

Result<bool> IncidentOrchestrator::mayStartForSetup() const {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (ownerThread_ == std::thread::id{}) return Error{ErrorCode::Busy, "Initial load required"};
        if (ownerThread_ != std::this_thread::get_id())
            return Error{ErrorCode::NotOwner, "Only the incident owner can check setup"};
        if (!events_.empty()) return false;
    }
    if (volatileFailure_) return *volatileFailure_;
    if (current_ || repairsBlocked_) return false;
    const auto pending = repository_.loadPending();
    if (const auto* error = std::get_if<Error>(&pending)) return *error;
    std::lock_guard<std::mutex> lock(queueMutex_);
    return events_.empty() && std::get<std::vector<IncidentRecord>>(pending).empty();
}

} // namespace rivive::p3_draft
