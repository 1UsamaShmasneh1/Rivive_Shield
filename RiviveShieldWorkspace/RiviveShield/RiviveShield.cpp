#include "p3_draft.hpp"

#include <wx/wx.h>
#include <wx/wupdlock.h>
#include <array>

wxIMPLEMENT_APP_NO_MAIN(wxApp);

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command, int show) {
    using namespace rivive::p3_draft;
    if (!wxEntryStart(instance, previous, command, show)) return 1;
    int result = 1;
    if (wxTheApp->CallOnInit()) {
        // Each selection supplies a complete value snapshot. No clock or worker
        // advances an incident and nothing here constructs an operator decision.
        const auto sample = [](int index) {
            OperatorView data{};
            data.repairsBlocked = index != 0;
            data.durable = true;
            if (index == 1 || index == 2) {
                data.historyPending = index == 1;
                return data;
            }

            using namespace std::chrono_literals;
            const UtcTime seen{14h + 26min + 31s};
            const ProcessIdentity owned{"lab-session", 104, 2140, "lab-104"};
            const ProcessObservation exited{owned, ProcessState::Exited, seen, 1, false};
            data.process = exited;
            auto& incident = data.current.emplace().incident;
            incident.id = "INC-0047";
            incident.revision = 3;
            incident.detectedAt = seen;
            incident.kind = IncidentKind::ProcessExited;
            incident.status = IncidentStatus::AwaitingApproval;
            data.current->recordVersion = 3;
            const DatabaseCheck check{CheckOutcome::Passed, CheckOutcome::Passed, true,
                                      seen + 10s, "Read-only check", owned, "booking-lab-01"};
            incident.evidence = {{"E1", seen, EvidenceKind::Process, exited},
                                 {"E2", seen + 10s, EvidenceKind::Database, check}};
            incident.plans.push_back({"ST-047", incident.id, 1, ActionId::StartStoppedOwnedTarget,
                                      owned, {"E1", "E2"}, seen + 14s, seen + 134s,
                                      "Start booking-lab-01 only."});

            IncidentRecord previous{};
            // A prior completed example belongs only to the history page.
            previous.incident.id = "INC-0046";
            previous.incident.status = IncidentStatus::Recovered;
            previous.recordVersion = 9;
            previous.verifications.push_back({"AT-046", CheckOutcome::Passed,
                                              CheckOutcome::Passed, CheckOutcome::Passed, {}});
            data.historyPage.push_back(previous);
            previous = {};
            previous.incident.id = "INC-0045";
            previous.incident.status = IncidentStatus::Declined;
            previous.recordVersion = 5;
            data.historyPage.push_back(previous);
            previous.incident.id = "INC-0044";
            previous.incident.status = IncidentStatus::NeedsReview;
            previous.verifications.push_back({"AT-044", CheckOutcome::Inconclusive,
                                              CheckOutcome::NotRun, CheckOutcome::NotRun, {}});
            data.historyPage.push_back(previous);

            if (index == 3) {
                data.process.reset();
                incident.kind = IncidentKind::ObservationLimitExceeded;
                incident.status = IncidentStatus::Unresolved;
                incident.plans.clear();
                const HttpObservation partial{{"127.0.0.1", 54001, "127.0.0.1", 18765}, 1,
                    HttpMethod::Get, HttpOutcome::ObservationLimitExceeded,
                    std::nullopt, std::nullopt, seen, true, std::nullopt};
                incident.evidence = {{"E3", seen, EvidenceKind::Http, partial}};
                data.recentActivity = {partial};
            } else if (index == 4) {
                incident.status = IncidentStatus::Diagnosing;
                ++incident.revision;
                ++data.current->recordVersion;
                data.visibleError = Error{ErrorCode::Stale, "ST-047 is stale. Await a new proposal."};
            } else if (index == 5) {
                data.durable = false;
                incident.status = IncidentStatus::NeedsReview;
                incident.plans.clear();
                data.visibleError = Error{ErrorCode::StorageUnavailable, "Incident save unconfirmed."};
                data.historyPage.clear();
                data.historyError = Error{ErrorCode::StorageUnavailable, "History unavailable."};
            }
            return data;
        };

        try {
            WxDesktopView view;
            if (const auto created = view.create(); std::holds_alternative<Error>(created)) {
                wxMessageBox("Unable to create the preview.", "Rivive Shield", wxICON_ERROR);
            } else {
                auto* window = wxTheApp->GetTopWindow();
                // The original six navigation entries belong to the view.
                // The preview menu is the only binding to sample selection.
                auto* selector = window->FindWindow("SampleSelector");
                const std::array<wxString, 6> cases{"Start proposal", "Loading", "No data",
                                                   "Uncertain", "Stale plan", "Storage error"};
                const int first = wxID_HIGHEST + 140;
                std::array<wxAcceleratorEntry, 6> keys{};
                for (int n = 0; n < static_cast<int>(cases.size()); ++n) {
                    keys[n].Set(wxACCEL_CTRL, '1' + n, first + n);
                    window->Bind(wxEVT_MENU, [&, window, n](wxCommandEvent&) {
                        wxWindowUpdateLocker freeze(window);
                        view.render(sample(n));
                    }, first + n);
                }
                window->SetAcceleratorTable(wxAcceleratorTable(static_cast<int>(keys.size()), keys.data()));
                selector->Bind(wxEVT_BUTTON, [&, selector, window](wxCommandEvent&) {
                    wxMenu menu;
                    for (int n = 0; n < static_cast<int>(cases.size()); ++n)
                        menu.Append(first + n, cases[n] + wxString::Format("\tCtrl+%d", n + 1));
                    window->PopupMenu(&menu, window->ScreenToClient(selector->GetScreenPosition()));
                });
                view.render(sample(0));
                view.show();
                result = wxTheApp->OnRun();
            }
        } catch (const std::exception&) {
            wxMessageBox("Preview initialization failed.", "Rivive Shield", wxICON_ERROR);
        }
        wxTheApp->OnExit();
    }
    wxEntryCleanup();
    return result;
}
