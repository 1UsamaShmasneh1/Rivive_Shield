#include "Fixture.h"

int main(int argc, char** argv) try {
    check(argc == 2, "one scenario required");
    const std::string mode = argv[1];
    auto cfg = limits();
    if (mode == "pairs") cfg.maxPairsPerFlow = 1;
    if (mode == "flows" || mode == "idle") cfg.maxFlows = 1;
    if (mode == "bytes") cfg.maxBufferedBytes = 132;
    if (mode == "packet") cfg.maxPacketBytes = 44;
    SampleCapture source;
    Target target;
    Snapshots snapshots;
    std::vector<Evidence> evidence;
    std::vector<HttpObservation> seen;
    std::set<EvidenceId> ids;
    Monitor* bridge = nullptr;
    HttpSessionTracker http(cfg, [&](const auto& h) { bridge->receiveHttp(h); }, utcNow);
    TcpStreamDecoder tcp(cfg, [&](const auto& c) { take(http.accept(c)); });
    Monitor monitor(source, tcp, http, target, snapshots, [&](const Evidence& e) {
        check(!e.id.empty() && ids.insert(e.id).second, "evidence identity");
        evidence.push_back(e);
        if (const auto* h = std::get_if<HttpObservation>(&e.observation)) {
            check(e.kind == EvidenceKind::Http && h->observedAt == e.observedAt, "HTTP provenance");
            check(h->captureUncertain == (h->outcome != HttpOutcome::Completed), "certainty mismatch");
            check(!h->captureUncertain || (!h->statusCode && !h->observedInterval), "false completion metadata");
            seen.push_back(*h);
        }
    }, utcNow);
    bridge = &monitor;
    take(monitor.start(cfg));
    Wire a(source, 51101), b(source, 51102);
    const auto tick = [&] { return monitor.tick(SteadyTime::clock::now() + 2s); };
    const auto flush = [&] { do { take(tick()); } while (!source.frames.empty()); };
    const auto fault = [&] {
        check(std::holds_alternative<Error>(tick()) && evidence.back().kind == EvidenceKind::Failure,
              "fault did not stop unreliable capture");
        check(std::none_of(seen.begin(), seen.end(), [](auto& h) {return !h.captureUncertain;}), "false positive");
    };
    const auto single = [&](HttpOutcome result) {
        flush();
        check(seen.size() == 1 && seen.front().outcome == result, "incorrect outcome/count");
    };
    const auto completed = [&] {
        single(HttpOutcome::Completed);
        check(seen[0].statusCode == 200U && seen[0].requestOrdinal == 1 &&
              seen[0].method == HttpMethod::Get && seen[0].observedInterval.has_value(), "bad GET");
    };
    if (mode != "midstream" && mode != "no-synack") a.open();
    if (mode == "serial" || mode == "pairs") {
        a.send(true,24,post.substr(0,30)); a.send(true,24,post.substr(30));
        a.send(false,24,created); a.send(true,24,get); a.send(false,24,ok); flush();
        check(seen.size() == 2 && seen[0].method == HttpMethod::Post && seen[0].statusCode == 201U &&
              seen[0].requestOrdinal == 1 && seen[1].requestOrdinal == 2, "POST framing");
        if (mode == "serial") check(seen[1].method == HttpMethod::Get && seen[1].statusCode == 200U, "serial GET");
        else check(seen[1].outcome == HttpOutcome::ObservationLimitExceeded, "pair limit");
    } else if (mode == "split") {
        a.send(true,24,get); a.send(false,24,ok.substr(0,ok.size()-1)); flush();
        check(seen.empty(), "early completion"); a.send(false,24,"}"); completed();
    } else if (mode == "every-byte") {
        for (char ch : get) a.send(true,24,std::string(1,ch));
        for (char ch : ok) a.send(false,24,std::string(1,ch));
        completed();
    } else if (mode == "reorder" || mode == "retransmit" || mode == "gap") {
        a.send(true,24,get); a.send(false,24,ok.substr(0,10));
        a.send(false,24,ok.substr(10,10)); a.send(false,24,ok.substr(20));
        if (mode == "gap") {
            source.frames.erase(source.frames.begin()+5);
            a.send(false,20); a.send(true,20); single(HttpOutcome::CaptureUncertain);
        } else {
            if (mode == "reorder") std::swap(source.frames[5],source.frames[6]);
            else source.frames.insert(source.frames.begin()+5, std::vector<std::uint8_t>(source.frames[4]));
            completed();
        }
    } else if (mode == "midstream" || mode == "no-synack") {
        if (mode == "no-synack") a.send(true,2);
        a.send(true,24,get); single(HttpOutcome::CaptureUncertain);
    } else if (mode == "partial") {
        a.send(true,24,get); a.send(false,24,ok.substr(0,ok.size()-1)); a.send(false,20); a.send(true,20);
        single(HttpOutcome::Incomplete);
    } else if (mode == "pipeline" || mode == "head" || mode == "wrong-version") {
        a.send(true,24,mode=="pipeline" ? get+get : mode=="head" ? "HEAD / HTTP/1.1\r\n\r\n" : "GET / HTTP/1.0\r\n\r\n");
        a.send(false,24,ok); single(HttpOutcome::Unsupported);
    } else if (mode == "upgrade" || mode == "interim" || mode == "close-framed") {
        a.send(true,24,get);
        a.send(false,24,mode=="upgrade" ? "HTTP/1.1 101 Switching Protocols\r\nConnection: upgrade\r\nUpgrade: test\r\n\r\n"
            : mode=="interim" ? "HTTP/1.1 100 Continue\r\n\r\n"+ok : "HTTP/1.1 200 OK\r\n\r\n{}");
        single(HttpOutcome::Unsupported);
    } else if (mode == "malformed" || mode == "response-first") {
        if (mode=="malformed") a.send(true,24,get);
        a.send(false,24,mode=="malformed" ? "HTTP/1.1 500 Bad\r\nINVALID\r\n\r\n" : ok);
        single(HttpOutcome::CaptureUncertain);
    } else if (mode == "timeout" || mode == "idle") {
        a.send(true,24,get); flush();
        const auto later = SteadyTime::clock::now()+6s;
        http.expire(later); tcp.expire(later);
        single(HttpOutcome::ObservationLimitExceeded);
        if (mode=="idle") {
            b.open(); b.send(true,24,get); b.send(false,24,ok); flush();
            check(seen.size()==2 && seen.back().statusCode==200U, "idle slot was not released");
        }
    } else if (mode == "flows") {
        a.send(true,24,get); b.open(); fault();
        check(seen.size()==1 && seen.front().outcome==HttpOutcome::ObservationLimitExceeded, "flow cap");
    } else if (mode == "bytes" || mode == "packet") {
        flush(); check(source.total==132, "exact SYN frame budget");
        a.send(true,24,get); fault();
    } else if (mode == "fragment" || mode == "scope") {
        a.send(true,24,get); flush();
        a.send(false,24,ok); source.frames.back()[mode=="fragment" ? 10 : 19] = 32; fault();
        check(seen.size()==1 && seen.front().captureUncertain, "pending flow not invalidated");
    } else if (mode == "missing" || mode == "drops" || mode == "mid-loss") {
        a.send(true,24,get); flush();
        if (mode == "mid-loss") source.loseAt=source.read;
        else if (mode == "drops") source.dropped=1;
        else source.lost=true;
        a.send(false,24,error500); fault();
        check(seen.size()==1 && seen.front().captureUncertain, "pending data survived loss");
    } else if (mode == "deadline") {
        check(std::holds_alternative<Error>(monitor.tick(SteadyTime::clock::now())) &&
              source.read==0 && evidence.empty(), "read past deadline");
    } else if (mode == "lifecycle") {
        source.frames.clear(); flush(); flush(); target.state=ProcessState::Exited; flush(); flush();
        check(evidence.size()==2 && std::get<ProcessObservation>(evidence[0].observation).state==ProcessState::Running &&
            std::get<ProcessObservation>(evidence[1].observation).state==ProcessState::Exited, "silent lifecycle");
    } else if (mode == "generation") {
        a.send(true,24,get); flush(); ++target.id.generation; target.id.creationToken="new";
        a.send(false,24,error500); flush();
        check(!seen.empty() && std::all_of(seen.begin(),seen.end(),[](auto& h){return h.captureUncertain;}),
              "generation crossed by HTTP");
    } else if (mode == "observer-error") {
        target.fail=true; a.send(true,24,get); a.send(false,24,ok); completed(); flush();
        check(evidence.size()==2 && evidence[0].kind==EvidenceKind::Failure && !seen[0].ownerSnapshot, "process error");
    } else if (mode == "no-owner" || mode == "snapshot") {
        for (int i=0;i<8;++i) {
            snapshots.fault=mode=="snapshot" ? 0 : std::max(1,i);
            a.send(true,24,get); a.send(false,24,error500); flush();
            check(seen.size()==static_cast<std::size_t>(i+1) && seen.back().statusCode==500U &&
                seen.back().ownerSnapshot.has_value()==(mode=="snapshot"), "snapshot identity/flow/time");
        }
    } else if (mode == "reset") {
        a.send(true,24,get); flush(); monitor.stop(); monitor.stop(); take(monitor.start(cfg));
        a.send(false,24,ok); flush();
        check(seen.size()==2 && seen[0].captureUncertain && seen[1].captureUncertain, "epoch leak");
    } else if (mode == "full-budget") {
        // The handshake and the entire frame (including link headers) count.
        const std::string prefix="POST / HTTP/1.1\r\nContent-Length: 50000\r\n\r\n";
        a.send(true,24,prefix+std::string(cfg.maxBufferedBytes-4*44-prefix.size(),'a'));
        flush();
        check(source.total==cfg.maxBufferedBytes && seen.empty(), "exact byte budget rejected");
        a.send(true,24,"a"); fault();
        check(seen.size()==1 && seen[0].outcome==HttpOutcome::ObservationLimitExceeded, "byte budget");
    } else if (mode == "flow-boundary") {
        for(unsigned n=1;n<cfg.maxFlows;++n) Wire(source,51101+n).open();
        flush();
        check(source.read==3*cfg.maxFlows && seen.empty(), "sixteen flow capacity");
        Wire(source,51200).open(); fault();
        check(std::get<Error>(evidence.back().observation).code==ErrorCode::LimitExceeded, "flow overflow");
    } else if (mode == "pair-boundary") {
        for(unsigned n=0;n<=cfg.maxPairsPerFlow;++n) {
            a.send(true,24,get); a.send(false,24,ok);
        }
        flush();
        check(seen.size()==9 && seen[7].statusCode==200U && seen[7].requestOrdinal==8 &&
            seen[8].outcome==HttpOutcome::ObservationLimitExceeded, "ninth pair");
    } else if (mode == "lost-owner") {
        a.send(true,24,get); flush();
        target.fail=true; a.send(false,24,error500); flush();
        check(!seen.empty() && std::all_of(seen.begin(),seen.end(),[](const auto& h) {
            return h.captureUncertain && !h.ownerSnapshot;
        }), "owner read failure bridged streams");
    } else if (mode == "requested-exit") {
        source.frames.clear(); flush();
        target.requested=true; target.state=ProcessState::Exited; flush();
        check(evidence.size()==2 && std::get<ProcessObservation>(evidence[1].observation).controllerRequestedStop,
              "exit intent lost");
        Incident stopped{}; stopped.kind=IncidentKind::Unknown; stopped.status=IncidentStatus::Diagnosing;
        stopped.evidence=evidence;
        const auto at=utcNow();
        check(!rivive::rs25::evaluate({stopped,target.id,cfg.loopbackPort,"",at-5s,at,{},false,2}).proposedAction,
              "requested exit became a repair");
    } else if (mode == "closed") {
        PcapLoopbackCapture p;
        auto invalid=cfg; invalid.interfaceName="other";
        check(std::holds_alternative<Error>(p.open(invalid)), "unapproved interface");
        invalid=cfg; invalid.loopbackPort=0;
        check(std::holds_alternative<Error>(p.open(invalid)), "unscoped port");
        p.close(); p.close();
        check(std::holds_alternative<Error>(p.statistics()) &&
              std::holds_alternative<Error>(p.readBatch(1,{},SteadyTime::clock::now()+1s)), "closed capture usable");
    } else throw std::runtime_error("unknown test");
    monitor.stop();
    check(target.mutations==0, "process mutation");
    Incident i{}; i.kind=IncidentKind::Unknown; i.status=IncidentStatus::Diagnosing;
    for (const auto& e:evidence) if (e.kind==EvidenceKind::Http) i.evidence.push_back(e);
    const auto now=utcNow();
    const auto decision=rivive::rs25::evaluate({i,target.id,cfg.loopbackPort,"",now-5s,now,{},false,2});
    check(!decision.proposedAction, "HTTP-only proposal");
    std::cout<<"PASS "<<mode<<" packets="<<source.read<<" bytes="<<source.total<<" largest="<<source.largest
             <<" http="<<seen.size()<<" changes="<<target.mutations<<'\n';
    return 0;
} catch (const std::exception& e) { std::cerr<<"FAIL "<<e.what()<<'\n'; return 1; }
