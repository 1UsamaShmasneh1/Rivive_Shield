#include "p3_draft.hpp"
#include <llhttp.h>
#include <algorithm>
#include <memory>

namespace rivive::p3_draft {
HttpSessionTracker::HttpSessionTracker(CaptureConfiguration cfg, HttpSink sink, Now now)
    : configuration_(std::move(cfg)), sink_(std::move(sink)), now_(std::move(now)),
      parserSettings_(new llhttp_settings_t{}) {
    llhttp_settings_init(parserSettings_);
    parserSettings_->on_message_begin = [](llhttp_t* p) -> int {
        auto& f = *static_cast<HttpFlowState*>(p->data);
        if (p == f.requestParser) {
            return std::holds_alternative<Error>(f.owner->beginRequest(f)) ? HPE_USER : 0;
        }
        if (!f.requestComplete) {
            f.owner->markUncertain(f, HttpOutcome::CaptureUncertain);
            return HPE_USER;
        }
        return 0;
    };
    parserSettings_->on_headers_complete = [](llhttp_t* p) -> int {
        auto& f = *static_cast<HttpFlowState*>(p->data);
        const bool request = p == f.requestParser;
        if (p->http_major != 1 || p->http_minor != 1 || p->upgrade ||
            (request && p->method != HTTP_GET && p->method != HTTP_POST) ||
            (!request && (p->status_code < 200 || p->status_code > 599 || llhttp_message_needs_eof(p)))) {
            f.owner->markUncertain(f, HttpOutcome::Unsupported);
            return HPE_USER;
        }
        if (request) f.pendingMethod = p->method == HTTP_GET ? HttpMethod::Get : HttpMethod::Post;
        return 0;
    };
    parserSettings_->on_message_complete = [](llhttp_t* p) -> int {
        auto& f = *static_cast<HttpFlowState*>(p->data);
        const auto status = p == f.requestParser ? f.owner->completeRequest(f) : f.owner->completeResponse(f);
        return std::holds_alternative<Error>(status) ? HPE_USER : 0;
    };
}
HttpSessionTracker::~HttpSessionTracker() {
    reset();
    delete parserSettings_;
}
Status HttpSessionTracker::beginRequest(HttpFlowState& f) {
    if (f.requestObservedStart || f.completedRequests >= configuration_.maxPairsPerFlow) {
        markUncertain(f, f.requestObservedStart ? HttpOutcome::Unsupported : HttpOutcome::ObservationLimitExceeded);
        return Error{ErrorCode::Unsupported, "Overlapping requests or pair limit."};
    }
    f.requestObservedStart = std::chrono::steady_clock::now();
    f.pendingMethod = HttpMethod::Unsupported;
    return std::monostate{};
}
Status HttpSessionTracker::completeRequest(HttpFlowState& f) {
    if (!f.synchronized || !f.requestObservedStart || f.requestComplete)
        return Error{ErrorCode::OutcomeUncertain, "Request framing is uncertain."};
    ++f.completedRequests;
    f.requestComplete = true;
    return std::monostate{};
}
Status HttpSessionTracker::completeResponse(HttpFlowState& f) {
    if (!f.synchronized || !f.requestComplete || !f.requestObservedStart)
        return Error{ErrorCode::OutcomeUncertain, "Response has no complete serial request."};
    const auto elapsed = std::chrono::steady_clock::now() - *f.requestObservedStart;
    if (elapsed > configuration_.operationObservationLimit) {
        markUncertain(f, HttpOutcome::ObservationLimitExceeded);
        return Error{ErrorCode::LimitExceeded, "HTTP observation deadline exceeded."};
    }
    ++f.completedResponses;
    sink_({f.flow, f.completedResponses, f.pendingMethod, HttpOutcome::Completed, f.responseParser->status_code,
           std::chrono::duration_cast<std::chrono::microseconds>(elapsed), now_(), false, {}});
    f.requestComplete = false;
    f.requestObservedStart.reset();
    f.pendingMethod = HttpMethod::Unsupported;
    return std::monostate{};
}
void HttpSessionTracker::markUncertain(HttpFlowState& f, HttpOutcome outcome) {
    if (!f.synchronized) return;
    f.synchronized = false;
    f.gap = outcome == HttpOutcome::CaptureUncertain;
    f.unsupported = outcome == HttpOutcome::Unsupported;
    sink_({f.flow, f.completedResponses + 1, f.pendingMethod, outcome, {}, {}, now_(), true, {}});
}
Status HttpSessionTracker::accept(const StreamChunk& chunk) {
    if (chunk.flow.clientAddress != "127.0.0.1" || chunk.flow.serverAddress != "127.0.0.1" ||
        !chunk.flow.clientPort || chunk.flow.clientPort == chunk.flow.serverPort ||
        chunk.flow.serverPort != configuration_.loopbackPort)
        return Error{ErrorCode::Unsupported, "Out-of-scope HTTP flow."};
    const auto time = std::chrono::steady_clock::now();
    auto it = std::find_if(flows_.begin(), flows_.end(), [&](const auto& f) { return f.flow == chunk.flow; });
    if (it == flows_.end()) {
        if (!chunk.beganAtSyn) {
            if (!chunk.connectionClosed)
                sink_({chunk.flow, 0, HttpMethod::Unsupported, HttpOutcome::CaptureUncertain, {}, {}, now_(), true, {}});
            return std::monostate{};
        }
        if (flows_.size() >= configuration_.maxFlows) return Error{ErrorCode::LimitExceeded, "HTTP flow limit."};
        auto request = std::make_unique<llhttp_t>();
        auto response = std::make_unique<llhttp_t>();
        llhttp_init(request.get(), HTTP_REQUEST, parserSettings_);
        llhttp_init(response.get(), HTTP_RESPONSE, parserSettings_);
        auto& f = flows_.emplace_back();
        f.flow = chunk.flow;
        f.requestParser = request.release();
        f.responseParser = response.release();
        f.owner = this;
        f.synchronized = true;
        f.pendingMethod = HttpMethod::Unsupported;
        f.lastActivity = time;
        f.requestParser->data = f.responseParser->data = &f;
        it = std::prev(flows_.end());
    }
    auto& f = *it;
    if (chunk.beganAtSyn && (chunk.direction != Direction::ClientToServer || f.completedRequests ||
                             f.requestObservedStart || f.completedResponses))
        markUncertain(f, HttpOutcome::CaptureUncertain);
    if (time - f.lastActivity >= configuration_.flowIdleTimeout)
        markUncertain(f, HttpOutcome::ObservationLimitExceeded);
    f.lastActivity = time;
    if (chunk.bytesMissing || (chunk.size && !chunk.bytes)) markUncertain(f, HttpOutcome::CaptureUncertain);
    if (f.requestObservedStart && time - *f.requestObservedStart > configuration_.operationObservationLimit)
        markUncertain(f, HttpOutcome::ObservationLimitExceeded);
    if (chunk.size && f.synchronized) {
        auto* parser = chunk.direction == Direction::ClientToServer ? f.requestParser : f.responseParser;
        if (llhttp_execute(parser, reinterpret_cast<const char*>(chunk.bytes), chunk.size) != HPE_OK && f.synchronized) {
            f.parseError = true;
            markUncertain(f, HttpOutcome::CaptureUncertain);
        }
    }
    if (chunk.connectionClosed) {
        if (f.requestObservedStart) markUncertain(f, HttpOutcome::Incomplete);
        delete f.requestParser;
        delete f.responseParser;
        flows_.erase(it);
    }
    return std::monostate{};
}
void HttpSessionTracker::expire(SteadyTime t) {
    for (auto it = flows_.begin(); it != flows_.end();) {
        auto& f = *it;
        if (f.requestObservedStart && t - *f.requestObservedStart > configuration_.operationObservationLimit)
            markUncertain(f, HttpOutcome::ObservationLimitExceeded);
        if (t - f.lastActivity >= configuration_.flowIdleTimeout) {
            if (f.requestObservedStart) markUncertain(f, HttpOutcome::ObservationLimitExceeded);
            delete f.requestParser;
            delete f.responseParser;
            it = flows_.erase(it);
        } else {
            ++it;
        }
    }
}
void HttpSessionTracker::invalidateAll(const Error& reason) {
    for (auto& f : flows_) {
        if (f.requestObservedStart)
            markUncertain(f, reason.code == ErrorCode::LimitExceeded ?
                                HttpOutcome::ObservationLimitExceeded : HttpOutcome::CaptureUncertain);
        f.synchronized = false;
    }
}
void HttpSessionTracker::reset() {
    for (auto& f : flows_) {
        delete f.requestParser;
        delete f.responseParser;
    }
    flows_.clear();
}
}
