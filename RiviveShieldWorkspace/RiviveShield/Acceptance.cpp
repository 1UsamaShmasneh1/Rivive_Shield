#include <wx/wx.h>
#include <llhttp.h>
#include <cstring>
#include <IpAddress.h>

#ifdef RIVIVE_RS25_ACCEPTANCE
#include <future>
int runIncidentApplicationCheck();
int runOwnedAcceptanceWorker();
int runInteractiveRecovery(bool transportOnly);
int runTestHttpWorker();
#endif

class TestApp : public wxApp
{
public:
#ifdef RIVIVE_RS25_ACCEPTANCE
    int OnRun() override
    {
        if (argc == 2 && wxString(argv[1]) == "--rs25-http-worker") return runTestHttpWorker();
        if (argc == 2 && (wxString(argv[1]) == "--rs25-interactive" ||
                          wxString(argv[1]) == "--rs25-http-check"))
            return std::async(std::launch::async, runInteractiveRecovery,
                              wxString(argv[1]) == "--rs25-http-check").get();
        if (argc == 2 && wxString(argv[1]) == "--rs25-acceptance")
            return std::async(std::launch::async, runIncidentApplicationCheck).get();
        if (argc == 2 && wxString(argv[1]) == "--rs25-owned-worker")
            return runOwnedAcceptanceWorker();
        return wxApp::OnRun();
    }
#endif
    bool OnInit() override
    {
#ifdef RIVIVE_RS25_ACCEPTANCE
        if (argc == 2 && (wxString(argv[1]) == "--rs25-interactive" ||
                          wxString(argv[1]) == "--rs25-http-check" ||
                          wxString(argv[1]) == "--rs25-http-worker" ||
                          wxString(argv[1]) == "--rs25-acceptance" ||
                          wxString(argv[1]) == "--rs25-owned-worker")) return true;
#endif
        llhttp_settings_t settings;
        llhttp_settings_init(&settings);

        llhttp_t parser;
        llhttp_init(&parser, HTTP_RESPONSE, &settings);

        const char* response = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
        const llhttp_errno_t result = llhttp_execute(&parser, response, std::strlen(response));

        const bool ok = result == HPE_OK && llhttp_get_status_code(&parser) == 200;
        wxMessageBox(ok ? "llhttp test passed: HTTP 200" : "llhttp test failed", "Library test");

        pcpp::IPv4Address address("127.0.0.1");
        wxMessageBox(wxString::FromUTF8(address.toString().c_str()), "PcapPlusPlus test");

        auto* window = new wxFrame(nullptr, wxID_ANY, "Rivive Shield - wxWidgets Test");
        window->Show(true);
        return true;
    }
};

wxIMPLEMENT_APP(TestApp);
