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
        other.verifications.push_back({"attempt", CheckOutcome::Passed, CheckOutcome::Passed,
                                       CheckOutcome::Passed, {}});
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
