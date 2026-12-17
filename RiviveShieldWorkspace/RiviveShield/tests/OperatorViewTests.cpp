#include "p3_draft.hpp"

#include <wx/wx.h>
#include <cstdio>

wxIMPLEMENT_APP_NO_MAIN(wxApp);

int main(int argc, char** argv) {
    using namespace rivive::p3_draft;
    if (!wxEntryStart(argc, argv)) return 1;
    int failures = 0;
    const auto expect = [&failures](bool ok, const char* name) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
        if (!ok) ++failures;
    };

    if (wxTheApp->CallOnInit()) {
        bool lateCallback = false;
        {
            WxDesktopView unused;
            expect(std::holds_alternative<std::monostate>(unused.create()), "create before main loop");
            unused.postToUi([&] { lateCallback = true; });
        }
        wxTheApp->ProcessPendingEvents();
        expect(!lateCallback, "destroyed frame drops pending callback");

        WxDesktopView view;
        if (!std::holds_alternative<std::monostate>(view.create())) return 1;
        expect(std::holds_alternative<Error>(view.create()), "duplicate create rejected");
        auto* frame = wxTheApp->GetTopWindow();
        const auto read = [frame](const char* key) {
            auto* control = wxWindow::FindWindowByName(key, frame);
            return control ? control->GetLabel() : wxString{};
        };

        // The deliberately inconsistent input checks the display guard,
        // without running a transition or constructing a replacement core.
        OperatorView input{};
        input.repairsBlocked = true;
        auto& current = input.current.emplace();
        current.incident.id = "CURRENT";
        current.incident.status = IncidentStatus::Recovered;
        input.historyPage.push_back(current);
        input.historyPage.emplace_back().incident.id = "EARLIER";
        view.render(input);
        expect(read("Alert").Contains("UNSAVED") && !read("State").Upper().Contains("RECOVERED") &&
               read("State").Contains("UNCONFIRMED"), "unsaved recovery suppressed");
        expect(read("History1") == "EARLIER" && read("History2").empty(),
               "active incident excluded from earlier history");

        // Historical recovery must never be promoted into the current state.
        current.incident.status = IncidentStatus::AwaitingApproval;
        input.durable = true;
        input.historyPage[1].recordVersion = 3;
        input.historyPage[1].incident.status = IncidentStatus::Recovered;
        view.render(input);
        expect(read("Outcome1") == "Recovered" && read("State") == "AWAITING APPROVAL"
               && read("Final1") != "Verified + persisted", "history cannot authorize or verify the current record");
        view.showError({ErrorCode::StorageUnavailable, "Read unavailable"});
        expect(read("Alert").Contains("Read unavailable") && read("History").Contains("History unavailable")
               && !read("State").Upper().Contains("RECOVERED"), "read failure clears old snapshot");

        const auto owner = std::this_thread::get_id();
        bool delivered = false;
        view.show();
        std::thread producer([&] {
            view.postToUi([&] {
                delivered = std::this_thread::get_id() == owner;
                OperatorView pending{};
                pending.durable = true;
                pending.historyPending = true;
                view.render(pending);
                expect(read("History").Contains("Loading") && !read("Alert").Contains("UNSAVED"),
                       "new snapshot clears old error");
                frame->Close();
            });
        });
        wxTheApp->OnRun();
        producer.join();
        expect(delivered, "worker callback runs on UI thread");
        wxTheApp->OnExit();
    } else {
        ++failures;
    }
    wxEntryCleanup();
    return failures == 0 ? 0 : 1;
}
