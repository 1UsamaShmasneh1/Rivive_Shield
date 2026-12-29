// Executed before the caller submits its original batch. Reuse the exact GET
// and its live socket. No writes, process actions or extra HTTP requests.
if (!persistent) {
    unsigned count=0;
    const auto reject=[&](const char* label, const Result<VerificationBatch>& candidate) {
        const auto* v=std::get_if<VerificationBatch>(&candidate);
        require(!v || v->processCheck!=CheckOutcome::Passed || v->databaseCheck!=CheckOutcome::Passed ||
                v->functionalCheck!=CheckOutcome::Passed, label);
        ++count;
    };
    const auto probe=[&](const std::vector<Evidence>& input) {
        return verifier.verify(start,active.attempts.back(),active.executions.back(),db,input,limit());
    };
    const auto alter=[&](const char* label,auto change) {
        auto bad=rooms;
        change(std::get<HttpObservation>(bad.observation));
        reject(label,probe({bad}));
    };
    auto conflict=rooms;
    conflict.id="contradiction";
    std::get<HttpObservation>(conflict.observation).statusCode=503u;
    reject("accepted 200 followed by 503",probe({rooms,conflict}));
    reject("accepted 503 followed by 200",probe({conflict,rooms}));
    reject("accepted duplicate sample",probe({rooms,rooms}));
    reject("ignored stale entry",probe({baseline,rooms}));
    reject("missing GET",probe({}));
    reject("used pre-start GET",probe({baseline}));
    alter("capture uncertain",[](auto& h){h.captureUncertain=true;});
    alter("no response",[](auto& h){h.statusCode.reset();});
    alter("incomplete",[](auto& h){h.outcome=HttpOutcome::Incomplete;});
    alter("no ownership",[](auto& h){h.ownerSnapshot.reset();});
    alter("unknown attribution",[](auto& h){h.ownerSnapshot->attribution=Attribution::Unknown;});
    alter("wrong owner",[&](auto& h){h.ownerSnapshot->expectedTarget=target;});
    alter("snapshot tuple mismatch",[](auto& h){h.ownerSnapshot->flow.serverPort=0;});
    alter("stale snapshot",[&](auto& h){h.ownerSnapshot->queryStartedAt=active.executions.back().finishedAt;});
    alter("over time limit",[](auto& h){h.observedInterval=2001ms;});
    alter("bad duration",[](auto& h){h.observedInterval=-1ms;});
    alter("not measured",[](auto& h){h.observedInterval.reset();});
    alter("POST is not GET",[](auto& h){h.method=HttpMethod::Post;});
    alter("zero ordinal",[](auto& h){h.requestOrdinal=0;});
    auto mismatch=rooms;
    mismatch.observedAt+=1ms;
    reject("time mismatch",probe({mismatch}));
    const auto changeDb=[&](const char* label,auto change) {
        auto audit=db;
        change(audit);
        reject(label,verifier.verify(start,active.attempts.back(),active.executions.back(),audit,{rooms},limit()));
    };
    changeDb("database generation",[](auto& d){++d.checkedGeneration.generation;});
    changeDb("database path",[](auto& d){d.configuredDatabaseKey+=".other";});
    changeDb("unknown writer",[](auto& d){d.writersConfirmedStopped=false;});
    changeDb("late check",[&](auto& d){d.checkedAt=start.createdAt+1ms;});
    for (const auto outcome:{CheckOutcome::NotRun,CheckOutcome::Inconclusive,CheckOutcome::Failed}) {
        changeDb("non-passing integrity",[&](auto& d){d.integrity=outcome;});
        changeDb("non-passing FK",[&](auto& d){d.foreignKeys=outcome;});
    }
    auto stale=active.attempts.back();
    ++stale.planRevision;
    reject("old revision",verifier.verify(start,stale,active.executions.back(),db,{rooms},limit()));
    auto noClaim=active.attempts.back();
    noClaim.dispatchClaimedAt.reset();
    reject("missing claim",verifier.verify(start,noClaim,active.executions.back(),db,{rooms},limit()));
    auto broken=active.executions.back();
    broken.failure=Error{ErrorCode::OutcomeUncertain,"Uncertain test outcome"};
    reject("contradictory execution",verifier.verify(start,active.attempts.back(),broken,db,{rooms},limit()));
    reject("expired",verifier.verify(start,active.attempts.back(),active.executions.back(),db,{rooms},SteadyTime::clock::now()));
    auto forged=batch.evidence;
    for (auto& e:forged) if (auto* d=std::get_if<DatabaseCheck>(&e.observation)) d->writersConfirmedStopped=false;
    reject("contradictory envelope",probe(forged));
    forged=batch.evidence;
    for (auto& e:forged) if (auto* p=std::get_if<ProcessObservation>(&e.observation)) p->identity=target;
    reject("old process envelope",probe(forged));
    const auto repeated=value(probe(batch.evidence));
    require(repeated.processCheck==CheckOutcome::Passed && repeated.databaseCheck==CheckOutcome::Passed &&
            repeated.functionalCheck==CheckOutcome::Passed && repeated.evidence.size()==3 &&
            current().incident.status==IncidentStatus::Verifying && current().attempts.size()==2,
            "Failed positive replay of typed inputs or mutated persistent state");
    std::cout<<"PASS RS16 rejected="<<count<<" validRecheck=1 extraCommands=0"<<std::endl;
}
