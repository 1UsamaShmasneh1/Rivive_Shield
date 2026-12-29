#include "p3_draft.hpp"

#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace rivive::p3_draft;
using namespace std::chrono_literals;

namespace {
void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

const UtcTime at{1730000000000ms};
const FlowKey flow{"127.0.0.1", 53501, "127.0.0.1", 18123};
const Now clockSource = [] { return at; };

Incident sample() {
    return {"item-two", 4, IncidentStatus::Diagnosing, IncidentKind::Unknown, at, {}, {}, {}, {}};
}

void add(Incident& i, const HttpObservation& h) {
    i.evidence.push_back({"row-" + std::to_string(i.evidence.size()), h.observedAt, EvidenceKind::Http, h});
}

std::string describe(const DiagnosticAgent& agent, const Incident& i) {
    const auto result = agent.propose(i, "unused", 1, at + 1s);
    const auto* d = std::get_if<DiagnosisResult>(&result);
    require(d && !d->proposedPlan && !d->audit.matchedRuleId, "missing diagnosis or unauthorized match");
    require(d->kind == i.kind && d->audit.evaluatedAt == at && d->audit.rulesetVersion == "RS25-P3-R2-v1",
            "lost incident or clock");
    std::vector<EvidenceId> ids;
    for (const auto& e : i.evidence) ids.push_back(e.id);
    require(d->audit.evidenceRefs == ids, "lost provenance");
    require(d->explanation.find("neither a crash nor a root cause") != std::string::npos,
            "missing limits of inference");
    require(d->explanation.find("PRIVATE") == std::string::npos, "leaked request or error text");
    return d->explanation;
}

void recorded(const PlanPolicy& policy, const DiagnosticAgent& agent) {
    HttpObservation h{flow, 1, HttpMethod::Post, HttpOutcome::Completed, 500u, 2s, at, false, {}};
    const auto expect = [&](const char* label, const char* expected, const char* forbidden) {
        auto i = sample();
        add(i, h);
        const auto text = describe(agent, i);
        require(text.find(expected) != std::string::npos && text.find(forbidden) == std::string::npos, label);
        std::cout << "PASS " << label << '\n';
    };
    expect("inclusive 2s", "complete HTTP 500", "incomplete");
    h.observedInterval = 2s + 1us;
    expect("overrun without flag", "observation limit", "observed server error");
    h.observedInterval = 15ms;
    h.captureUncertain = true;
    expect("uncertain completion", "uncertain capture", "observed server error");
    h.outcome = HttpOutcome::Incomplete;
    expect("partial with 500", "recorded status 500", "observed server error");
    h.statusCode = 200u;
    expect("partial with 200", "incomplete response", "success for this request");
    h.outcome = HttpOutcome::Unsupported;
    expect("unsupported even when uncertain", "unsupported HTTP", "success for this request");
    h.captureUncertain = false;
    h.outcome = HttpOutcome::Completed;
    h.statusCode.reset();
    expect("missing status", "invalid HTTP", "success for this request");
    h.statusCode = 600u;
    expect("invalid status", "invalid HTTP", "observed server error");
    h.statusCode = 500u;
    h.observedInterval = -1us;
    expect("invalid interval", "invalid HTTP", "observed server error");
    h.observedInterval = 0us;
    h.flow.clientAddress = "192.0.2.1";
    expect("outside loopback", "Unsupported flow", "observed server error");
    h.flow = flow;
    h.requestOrdinal = 0;
    expect("zero ordinal", "Unsupported flow", "observed server error");
    h.requestOrdinal = 1;
    auto i = sample();
    add(i, h);
    add(i, h);
    auto text = describe(agent, i);
    require(text.find("1 POST complete HTTP 500") != std::string::npos &&
            text.find("at most once") != std::string::npos, "duplicate response");
    h.statusCode = 200u;
    add(i, h);
    text = describe(agent, i);
    require(text.find("Conflicting") != std::string::npos && text.find("observed server error") == std::string::npos &&
            text.find("success for this request") == std::string::npos, "conflicting status");
    i = sample();
    h.statusCode = 503u;
    for (unsigned n = 1; n <= 128; ++n) {
        h.requestOrdinal = (n - 1) % 8 + 1;
        h.flow.clientPort = static_cast<std::uint16_t>(50100 + (n - 1) / 8);
        add(i, h);
    }
    i.evidence.push_back({"other", at, EvidenceKind::Failure, Error{ErrorCode::Stale, "PRIVATE"}});
    text = describe(agent, i);
    require(text.find("128 POST complete HTTP 503") != std::string::npos && text.size() < 300, "aggregate");
    std::cout << "PASS duplicate, conflict and 128 distinct observations\n";
    const auto refused = [&](const DiagnosticAgent& subject, const Incident& value) {
        return std::holds_alternative<Error>(subject.propose(value, "unused", 1, at + 1s));
    };
    i = sample();
    add(i, h);
    require(refused(DiagnosticAgent{policy, {}}, i), "missing clock");
    auto bad = i;
    bad.status = IncidentStatus::Recovered;
    require(refused(agent, bad), "closed incident");
    bad = i;
    bad.id.clear();
    require(refused(agent, bad), "empty incident id");
    bad = i;
    bad.evidence.front().id.clear();
    require(refused(agent, bad), "empty evidence id");
    bad = i;
    bad.evidence.front().observedAt += 1ms;
    require(refused(agent, bad), "timestamp mismatch");
    bad = i;
    bad.evidence.front().kind = EvidenceKind::Process;
    require(refused(agent, bad), "tag mismatch");
    bad = i;
    ++h.requestOrdinal;
    add(bad, h);
    bad.evidence.back().id = bad.evidence.front().id;
    require(refused(agent, bad), "two requests use one evidence ID");
    std::cout << "PASS clock, state, identity and evidence guards\n";
}

void tracker(const DiagnosticAgent& agent) {
    const CaptureConfiguration cfg{"offline", 18123, 65535, 40960, 16, 8, 5s, 2s};
    using H = HttpOutcome;
    const auto exercise = [&](std::string_view test, H expected, const char* phrase) {
        auto i = sample();
        HttpSessionTracker parser(cfg, [&](const HttpObservation& h) { add(i, h); }, clockSource);
        const auto feed = [&](Direction dir, std::string_view bytes, bool start, bool end, bool missing) {
            const auto rc = parser.accept({flow, dir, reinterpret_cast<const std::uint8_t*>(bytes.data()),
                                           bytes.size(), missing, start, end});
            require(std::holds_alternative<std::monostate>(rc), "parser rejected test stream");
        };
        feed(Direction::ClientToServer, "GET /PRIVATE HTTP/1.1\r\nHost: localhost\r\n\r\n", true, false, false);
        if (test == "timeout") {
            parser.expire(SteadyTime::clock::now() + 3s);
        } else {
            const bool ok = test == "200" || test == "partial-200";
            const std::string headers = std::string("HTTP/1.1 ") + (ok ? "200 OK" : "500 Error") +
                "\r\nContent-Length: 2\r\n\r\n";
            feed(Direction::ServerToClient, headers + "{", false, false, test == "gap");
            if (test != "gap") require(i.evidence.empty(), "premature response");
            feed(Direction::ServerToClient, expected == H::Incomplete ? "" : "}", false, true, false);
        }
        require(i.evidence.size() == 1, "HTTP outcome count");
        const auto& h = std::get<HttpObservation>(i.evidence.front().observation);
        require(h.outcome == expected && h.captureUncertain == (expected != H::Completed), "outcome mismatch");
        const auto text = describe(agent, i);
        require(text.find(phrase) != std::string::npos, "specific observation reason missing");
        require((text.find("observed server error") != std::string::npos) == (test == "500"), "false 5xx");
        require((text.find("success for this request") != std::string::npos) == (test == "200"), "false 200");
        if (expected != H::Completed)
            require(!h.statusCode && text.find("500") == std::string::npos && text.find("200") == std::string::npos,
                    "invented status");
        std::cout << "PASS " << test << " | " << text << '\n';
        return text;
    };
    exercise("500", H::Completed, "complete HTTP 500");
    exercise("200", H::Completed, "complete HTTP 200");
    const auto shortBody = exercise("partial-500", H::Incomplete, "incomplete response");
    require(shortBody == exercise("partial-200", H::Incomplete, "incomplete response"), "inferred hidden status");
    const auto limit = exercise("timeout", H::ObservationLimitExceeded, "observation limit");
    const auto gap = exercise("gap", H::CaptureUncertain, "uncertain capture");
    require(shortBody != limit && gap != limit && shortBody != gap, "lost recorded reason");
}
} // namespace

int main(int argc, char** argv) try {
    require(argc == 2, "need one mode");
    const PlanPolicy policy({"test", "unused.exe", {}, ".", "unused.db", 18123});
    const DiagnosticAgent agent(policy, clockSource);
    const std::string mode(argv[1]);
    if (mode == "recorded") recorded(policy, agent);
    else if (mode == "tracker") tracker(agent);
    else throw std::runtime_error("unknown mode");
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
}
