// Windows UI regression. No capture, database, booking server, or executor.
#include "p3_draft.hpp"
#include <wx/wx.h>
#include <wx/scrolwin.h>
#include <iostream>
#include <stdexcept>
#include <thread>

wxIMPLEMENT_APP_NO_MAIN(wxApp);

int main(int argc, char** argv) {
    using namespace rivive::p3_draft;
    using S = IncidentStatus;
    if (!wxEntryStart(argc, argv)) return 2;
    int failures = 0;
    try {
        if (!wxTheApp->CallOnInit()) throw std::runtime_error("wx init");
        WxDesktopView view;
        if (std::holds_alternative<Error>(view.create())) throw std::runtime_error("create");
        auto* frame = wxTheApp->GetTopWindow();
        const auto text = [frame](const wxString& key) { return frame->FindWindow(key)->GetLabel(); };
        const auto test = [&](bool ok, const char* name) {
            if (!ok) ++failures;
            std::cout << (ok ? "PASS " : "FAIL ") << name << std::endl;
        };
        view.show();
        frame->SetSize(frame->FromDIP(wxSize(790, 590)));
        wxYield();
        OperatorView v{};
        v.durable = true;
        v.historyPending = true;
        view.render(v);
        test(text("History").Contains("Loading"), "history loading");
        v.historyPending = false;
        view.render(v);
        test(!text("History").empty() && !frame->FindWindow("Row1")->IsShown(), "empty history");
        IncidentRecord r{};
        r.incident.id = "case-1";
        r.incident.status = S::Declined;
        r.recordVersion = 8;
        r.incident.revision = 8;
        r.incident.kind = IncidentKind::HttpErrorResponse;
        for (unsigned int n = 0; n < 7; ++n) {
            HttpObservation h{};
            h.outcome = HttpOutcome::Completed;
            h.method = HttpMethod::Get;
            h.statusCode = 500 + n;
            v.recentActivity.push_back(h);
            r.incident.evidence.push_back({"ev-" + std::to_string(n), {}, EvidenceKind::Http, h});
        }
        auto older = r;
        older.recordVersion = 7;
        older.incident.status = S::AwaitingApproval;
        auto other = r;
        other.incident.id = "case-2";
        other.incident.status = S::Recovered;
        const ProcessIdentity oldProcess{"session",1,10,"before"}, fresh{"session",2,11,"after"};
        const auto now = std::chrono::time_point_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now());
        const auto earlier = now - std::chrono::seconds(1);
        const ProcessObservation live{fresh,ProcessState::Running,now,{},false};
        const FlowKey flow{"127.0.0.1",51520,"127.0.0.1",18090};
        const DatabaseCheck db{CheckOutcome::Passed,CheckOutcome::Passed,true,earlier,"ok",oldProcess,"fixture"};
        const HttpObservation reply{flow,1,HttpMethod::Get,HttpOutcome::Completed,200u,
            std::chrono::milliseconds(5),now,false,ConnectionSnapshot{flow,now,now,fresh,Attribution::SnapshotCandidate}};
        other.incident.plans.push_back({"start",other.incident.id,1,ActionId::StartStoppedOwnedTarget,
            oldProcess,{"db"},earlier,now+std::chrono::seconds(1),"start"});
        other.incident.approvals.push_back({"decision","start",1,other.incident.id,5,
            ApprovalDecision::Approve,earlier,"operator"});
        other.attempts.push_back({"attempt",other.incident.id,"start",1,"decision",
            AttemptStatus::Succeeded,earlier,earlier});
        other.executions.push_back({"attempt",ExecutionOutcome::Applied,live,{},earlier});
        other.verifications.push_back({"attempt",CheckOutcome::Passed,CheckOutcome::Passed,CheckOutcome::Passed,
            {{"db",earlier,EvidenceKind::Database,db},{"process",now,EvidenceKind::Process,live},
             {"get",now,EvidenceKind::Http,reply}}});
        v.current = r;
        v.historyPage = {r, older, other, other};
        view.render(v);
        test(text("History1") == "case-1" && text("Outcome1") == "Declined" &&
             text("Final1") == "Closure persisted", "closed case shown immediately");
        test(text("History2") == "case-2" && text("Final2") == "Verified + persisted" &&
             !frame->FindWindow("Row3")->IsShown(), "one latest row per incident");
        test(text("HistoryPanel").Contains("case-1") && text("HistoryPanel").Contains("v8"),
             "history detail carries version");
        test(text("Event4").Contains("506") && text("Evidence3").Contains("ev-6"),
             "latest observation and evidence visible");
        auto* page = dynamic_cast<wxScrolledWindow*>(frame->FindWindow("IncidentPanel")->GetParent()->GetParent());
        if (!page) throw std::runtime_error("scrollable page");
        page->Scroll(0, 22);
        wxYield();
        const int before = page->GetViewStart().y;
        int calls = 0;
        std::thread sender([&] {
            for (int i = 0; i < 24; ++i) view.postToUi([&] { view.render(v); ++calls; });
        });
        sender.join();
        wxYield();
        test(calls == 24 && before > 0 && page->GetViewStart().y == before,
             "queued updates preserve position");
        v.current = older;
        v.historyPage = {older,other,other};
        view.render(v);
        test(text("History1") == "case-2" && !frame->FindWindow("Row2")->IsShown(),
             "active case excluded and repeated snapshots skipped");
        v.historyError = Error{ErrorCode::StorageUnavailable, "History unavailable"};
        view.render(v);
        test(text("History").Contains("unavailable") && !frame->FindWindow("Row1")->IsShown(),
             "history failure clears rows");
        v.historyError.reset();
        v.historyPage = {older,r};
        v.current.reset();
        view.render(v);
        test(text("Outcome1") == "Declined" && !frame->FindWindow("Row2")->IsShown(),
             "earlier record version cannot replace later persisted outcome");
        v.historyPage = {other};
        v.historyPage[0].verifications.back().functionalCheck = CheckOutcome::Inconclusive;
        view.render(v);
        test(text("Final1") == "Inconclusive", "incomplete verification never gets verified label");
        test(text("Outcome1") != "Recovered" && !text("HistoryPanel").Contains("Recovered"),
             "history refuses a recovery claim with inconclusive evidence");
        // Keep these scenarios separate from the older scroll-position fixture.
        OperatorView ac{};
        ac.durable = true;
        ac.current = other;
        ac.historyPage = {other};
        auto* shell = frame->FindWindow("Shell");
        if (!shell) throw std::runtime_error("layout panel");
        for (const int width : {705,1280,790}) {
            frame->SetSize(frame->FromDIP(wxSize(width,650)));
            wxYield();
            // Windows can cap the top-level frame on small CI desktops.
            // The real layout handler runs on Shell, which is a child panel.
            const bool expectNarrow = width < 1090;
            if (!expectNarrow && shell->GetClientSize().x < shell->FromDIP(1090)) {
                shell->SetSize(shell->FromDIP(width), shell->GetSize().y);
            }
            page->Scroll(0,0);
            wxYield();
            view.render(ac);
            wxYield();
            auto* caption = frame->FindWindow("Subtitle");
            const auto available = caption->GetClientSize();
            const auto extent = caption->GetTextExtent(caption->GetLabel());
            const bool narrow = shell->GetClientSize().x < 1090*shell->GetDPIScaleFactor();
            std::cout << "widthDIP=" << width << " actualClient=" << frame->GetClientSize().x
                      << " layoutPx=" << shell->GetClientSize().x
                      << " narrow=" << narrow << " captionPx=" << extent.x << " availablePx="
                      << available.x << std::endl;
            test(narrow == expectNarrow && frame->FindWindow("Description")->IsShown() == !expectNarrow &&
                 caption->IsShownOnScreen() &&
                 frame->GetScreenRect().Contains(wxRect(caption->GetScreenPosition(), extent)) &&
                 page->GetScreenRect().Contains(caption->GetScreenRect()) &&
                 extent.x <= available.x && extent.y <= available.y &&
                 text("Subtitle").Lower().Contains("rule-based diagnosis"),
                 expectNarrow ? "visible narrow rule-based diagnosis" : "visible wide rule-based diagnosis");
        }
        test(text("State") == "RECOVERED" && text("Outcome1") == "Recovered" &&
             text("Final1") == "Verified + persisted" && text("Alert").Contains("were verified"),
             "durable recovery displayed consistently");
        const auto unconfirmed = [&](const char* name) {
            ac.historyPage = {*ac.current};
            view.render(ac);
            const bool currentUnconfirmed = text("State") == "UNCONFIRMED" &&
                !text("IncidentPanel").Contains("Recovered") && text("Alert").Contains("Recovery unconfirmed") &&
                !frame->FindWindow("Approve")->IsEnabled() && !frame->FindWindow("Decline")->IsEnabled() &&
                !frame->FindWindow("Row1")->IsShown();
            // The current incident is suppressed in history. Inspect its saved row separately.
            ac.current.reset();
            view.render(ac);
            test(currentUnconfirmed && frame->FindWindow("Row1")->IsShown() &&
                 text("Outcome1") == "Unconfirmed" && text("Final1") == "Inconclusive" &&
                 !text("HistoryPanel").Contains("Recovered"), name);
            ac.current = other;
        };
        ac.current->verifications.clear();
        unconfirmed("missing verification");
        ac.current->verifications.back().functionalCheck = CheckOutcome::Inconclusive;
        unconfirmed("inconclusive functional result");
        ac.current->verifications.back().databaseCheck = CheckOutcome::Failed;
        unconfirmed("failed database check");
        ac.current->verifications.back().processCheck = CheckOutcome::NotRun;
        unconfirmed("missing process check");
        ac.current->verifications.back().evidence.clear();
        unconfirmed("passed flags without observations");
        std::get<HttpObservation>(ac.current->verifications.back().evidence.back().observation).statusCode = 503u;
        unconfirmed("functional observation contradicts passed flags");
        std::get<ProcessObservation>(ac.current->verifications.back().evidence[1].observation).identity.generation = 1;
        unconfirmed("verification from previous process generation");
        ac.current->attempts.back().dispatchClaimedAt.reset();
        unconfirmed("no dispatch claim");
        ac.current->incident.approvals.clear();
        unconfirmed("missing approval");
        ++ac.current->incident.approvals.back().planRevision;
        unconfirmed("approval for a different plan revision");
        ac.current->incident.approvals.back().decision = ApprovalDecision::Reject;
        unconfirmed("rejected approval");
        std::get<HttpObservation>(ac.current->verifications.back().evidence.back().observation)
            .ownerSnapshot->expectedTarget->generation = 1;
        unconfirmed("functional evidence from the stopped generation");
        std::get<ProcessObservation>(ac.current->verifications.back().evidence[1].observation)
            .identity.creationToken = "different";
        unconfirmed("mismatched creation token");
        std::get<DatabaseCheck>(ac.current->verifications.back().evidence.front().observation)
            .checkedGeneration = fresh;
        unconfirmed("database check for the wrong generation");
        ac.current->verifications.back().attemptId = "prior-attempt";
        unconfirmed("verification for a different attempt");
        ac.current->executions.back().outcome = ExecutionOutcome::Uncertain;
        unconfirmed("uncertain execution");
        ac.durable = false;
        unconfirmed("unconfirmed save");
        ac.durable = true;
        ac.historyPage.clear();
        ac.current = r;
        ac.current->incident.kind = IncidentKind::ResponseIncomplete;
        ac.current->incident.status = S::Unresolved;
        view.render(ac);
        test(text("State") == "UNRESOLVED" && !frame->FindWindow("Approve")->IsEnabled() &&
             !frame->FindWindow("Decline")->IsEnabled(), "unresolved evidence has no decision");
        ac.current->incident.status = S::NeedsReview;
        ac.current->incident.kind = IncidentKind::DatabaseCheckFailed;
        view.render(ac);
        test(text("State") == "NEEDS REVIEW" && text("Alert").Contains("will not restart") &&
             !frame->FindWindow("Approve")->IsEnabled() && !frame->FindWindow("Decline")->IsEnabled(),
             "failure awaits review with no restart or approval");
        v.current = older;
        RepairPlan plan{};
        plan.id = "new";
        plan.incidentId = older.incident.id;
        plan.revision = 5;
        plan.action = ActionId::StartStoppedOwnedTarget;
        plan.expiresAt = std::chrono::time_point_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now()) + std::chrono::seconds(30);
        v.current->incident.plans.push_back(plan);
        Approval old{};
        old.planId = "old";
        old.decision = ApprovalDecision::Approve;
        v.current->incident.approvals.push_back(old);
        view.render(v);
        test(text("Approval").Contains("Plan v5") && !text("Approval").Contains("old") &&
             frame->FindWindow("Approve")->IsEnabled(), "separate current proposal");
        const auto expiry = v.current->incident.plans.back().expiresAt;
        v.current->incident.plans.back().expiresAt = {};
        view.render(v);
        test(text("Plan0").Contains("STALE") && !frame->FindWindow("Approve")->IsEnabled() &&
             !frame->FindWindow("Decline")->IsEnabled(), "expired proposal cannot be submitted");
        v.current->incident.plans.back().expiresAt = expiry;
        v.visibleError = Error{ErrorCode::Stale, "Reassess the proposal"};
        view.render(v);
        test(!frame->FindWindow("Approve")->IsEnabled() && !frame->FindWindow("Decline")->IsEnabled(),
             "stale core response blocks displayed choices");
        v.visibleError.reset();
        v.durable = false;
        v.repairsBlocked = true;
        view.render(v);
        test(!frame->FindWindow("Approve")->IsEnabled() && !frame->FindWindow("Decline")->IsEnabled()
             && !text("Approval").Contains("Recorded approval"), "unconfirmed state grants no decision");
        frame->Close();
        wxYield();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        ++failures;
    }
    wxTheApp->OnExit();
    wxEntryCleanup();
    return failures ? 1 : 0;
}
