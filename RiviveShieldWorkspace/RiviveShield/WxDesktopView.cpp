#include "p3_draft.hpp"

#include <wx/wx.h>
#include <wx/display.h>
#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/scrolwin.h>
#include <algorithm>
#include <ctime>
#include <memory>
#include <cmath>
#include <wx/imagpng.h>
#include <wx/mstream.h>
#include <wx/wupdlock.h>

namespace rivive::p3_draft {

WxDesktopView::WxDesktopView()
    : frame_(nullptr), applicationPanel_(nullptr), activityPanel_(nullptr),
      incidentPanel_(nullptr), historyPanel_(nullptr) {}

WxDesktopView::~WxDesktopView() {
    // A normal close has already destroyed the wx object tree. This also
    // covers an early return from composition before the main loop runs.
    if (frame_) {
        frame_->DeletePendingEvents();
        delete frame_;
    }
}

Status WxDesktopView::create() {
    if (frame_) return Error{ErrorCode::Conflict, "Window already created."};

    // Use the official embedded artwork, including the crop and white-key
    // transfer from Rawaa's approved UC-01 SVG at d61029f.
    if (!wxImage::FindHandler(wxBITMAP_TYPE_PNG)) wxImage::AddHandler(new wxPNGHandler);
    const void* bytes = nullptr;
    size_t count = 0;
    if (!wxLoadUserResource(&bytes, &count, "RSLOGO", L"PNG"))
        return Error{ErrorCode::InternalError, "Missing operator logo."};
    wxMemoryInputStream stream(bytes, count);
    wxImage source(stream, wxBITMAP_TYPE_PNG);
    if (!source.IsOk() || source.GetWidth() != 1536 || source.GetHeight() != 1024)
        return Error{ErrorCode::InternalError, "Invalid operator logo."};
    auto mark = source.GetSubImage(wxRect(410, 22, 716, 970));
    if (!mark.HasAlpha()) mark.InitAlpha();
    auto* rgb = mark.GetData();
    auto* alpha = mark.GetAlpha();
    for (int n = 0; n < mark.GetWidth() * mark.GetHeight(); ++n, rgb += 3) {
        const auto floor = std::min({rgb[0], rgb[1], rgb[2]});
        const double coverage = std::clamp((255 - floor) * 2.2 - 255 * .17, 0., 255.);
        alpha[n] = static_cast<unsigned char>(coverage);
        for (int c = 0; c < 3 && coverage > 0; ++c)
            rgb[c] = static_cast<unsigned char>(std::clamp((rgb[c] + coverage - 255) * 255 / coverage, 0., 255.));
    }

    frame_ = new wxFrame(nullptr, wxID_ANY, "Rivive Shield  |  Windows operator");
    wxIcon icon;
    icon.CopyFromBitmap(wxBitmap(mark.Scale(32, 42, wxIMAGE_QUALITY_HIGH)));
    frame_->SetIcon(icon);
    frame_->Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent& e) {
        if (e.GetEventObject() == frame_) {
            frame_ = nullptr;
            applicationPanel_ = activityPanel_ = incidentPanel_ = historyPanel_ = nullptr;
        }
        e.Skip();
    });
    auto* shell = new wxPanel(frame_);
    shell->SetName("Shell");
    const wxColour base("#0D1124"), railInk("#0A1428"), panelInk("#101B31");
    const wxColour text("#F1F3FF"), muted("#A9BADD"), plum("#19162D");
    shell->SetBackgroundColour(base);

    // wx owns the panels and their paint bindings. Each data label and
    // control remains an individual native widget, including both decisions.
    const auto box = [](wxWindow* parent, const wxString& name, const wxColour& fill,
                        const wxColour& edge = wxNullColour, int radius = 12) {
        auto* p = new wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                              wxTAB_TRAVERSAL | wxBORDER_NONE, name);
        p->SetBackgroundColour(fill);
        p->SetBackgroundStyle(wxBG_STYLE_PAINT);
        p->Bind(wxEVT_PAINT, [p, fill, edge, radius](wxPaintEvent&) {
            wxAutoBufferedPaintDC dc(p);
            dc.SetBackground(wxBrush(p->GetParent()->GetBackgroundColour()));
            dc.Clear();
            std::unique_ptr<wxGraphicsContext> g(wxGraphicsContext::Create(dc));
            if (!g) return;
            const auto size = p->GetClientSize();
            const double unit = p->GetDPIScaleFactor();
            g->SetPen(edge.IsOk() ? wxPen(edge, p->FromDIP(1)) : *wxTRANSPARENT_PEN);
            g->SetBrush(wxBrush(fill));
            g->DrawRoundedRectangle(.5 * unit, .5 * unit, size.x-unit, size.y-unit, radius*unit);
        });
        return p;
    };
    const auto label = [](wxWindow* parent, const wxString& name, const wxString& value,
                          const wxColour& colour) {
        auto* t = new wxStaticText(parent, wxID_ANY, "", wxDefaultPosition, wxDefaultSize,
                                  wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_END, name);
        t->SetForegroundColour(colour);
        t->SetLabelText(value);
        return t;
    };
    const auto button = [](wxWindow* parent, const wxString& name, const wxString& title,
                           const wxColour& fill, const wxColour& stroke, bool nav = false) {
        auto* b = new wxButton(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize,
                               wxBORDER_NONE, wxDefaultValidator, name);
        b->SetBackgroundColour(fill);
        b->SetForegroundColour(nav && name != "Home" ? "#C8D3EA" : "#FFFFFF");
        b->Bind(wxEVT_PAINT, [b, fill, stroke, nav](wxPaintEvent&) {
            wxPaintDC dc(b);
            dc.SetBackground(wxBrush(b->GetParent()->GetBackgroundColour()));
            dc.Clear();
            std::unique_ptr<wxGraphicsContext> g(wxGraphicsContext::Create(dc));
            if (!g) return;
            const auto size = b->GetClientSize();
            const bool menu = b->GetName() == "Setup";
            const double unit = size.y / (menu ? 25. : 36.);
            const bool hover = b->IsEnabled() && b->GetScreenRect().Contains(wxGetMousePosition());
            const auto edge = b->HasFocus() ? wxColour("#BEA9FF") : stroke;
            g->SetPen(edge.IsOk() ? wxPen(edge, b->FromDIP(1)) : *wxTRANSPARENT_PEN);
            if (b->GetName() == "Approve")
                g->SetBrush(g->CreateLinearGradientBrush(0, 0, size.x, 0, fill, wxColour("#7523BB")));
            else
                g->SetBrush(wxBrush(hover ? fill.ChangeLightness(128) : fill));
            g->DrawRoundedRectangle(1, 1, size.x-2, size.y-2, (menu ? 12 : 8)*unit);
            const auto caption = b->GetLabelText();
            g->SetFont(b->GetFont(), menu ? wxColour("#B8A6FF") : b->GetForegroundColour());
            double w{}, h{};
            g->GetTextExtent(caption, &w, &h);
            g->DrawText(caption, nav ? 16*unit : (size.x-w)/2, (size.y-h)/2);
        });
        if (nav || name == "Setup") {
            b->SetCursor(wxCURSOR_HAND);
            b->Bind(wxEVT_ENTER_WINDOW, [b](wxMouseEvent& e) { b->Refresh(); e.Skip(); });
            b->Bind(wxEVT_LEAVE_WINDOW, [b](wxMouseEvent& e) { b->Refresh(); e.Skip(); });
        } else {
            b->Disable();
        }
        return b;
    };

    auto* rail = box(shell, "Navigation", railInk, wxColour("#202E4B"), 14);
    auto* logo = new wxPanel(rail, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE, "Logo");
    logo->SetBackgroundStyle(wxBG_STYLE_PAINT);
    logo->Bind(wxEVT_PAINT, [logo, mark, railInk](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(logo);
        dc.SetBackground(wxBrush(railInk));
        dc.Clear();
        const auto size = logo->GetClientSize();
        if (size.x > 0 && size.y > 0)
            dc.DrawBitmap(wxBitmap(mark.Scale(size.x, size.y, wxIMAGE_QUALITY_HIGH)), 0, 0, true);
    });
    auto* home = button(rail, "Home", "Main Screen", wxColour("#462CA3"), wxColour("#7D5DE0"), true);
    for (const auto& title : {"Applications", "Incidents", "History", "Settings", "About"})
        button(rail, wxString("Nav") + title, title, wxColour("#101A30"), wxNullColour, true);
    button(rail, "Setup", L"START BOOKING", wxColour("#2C2453"), wxNullColour)
        ->SetToolTip("Review the configured application before starting it.");

    auto* page = new wxScrolledWindow(shell, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                      wxVSCROLL | wxTAB_TRAVERSAL);
    page->SetBackgroundColour(base);
    page->SetScrollRate(0, page->FromDIP(14));
    auto* canvas = new wxPanel(page);
    canvas->SetBackgroundColour(base);
    label(canvas, "Product", "Rivive", text);
    label(canvas, "Brand", "Shield", wxColour("#AA79FF"));
    label(canvas, "Subtitle", "Rule-based diagnosis   /   Operator-approved recovery", wxColour("#BAC5E3"));
    auto* online = box(canvas, "ConnectionBadge", wxColour("#12372F"));
    label(online, "Connection", "CONNECTING", wxColour("#77F6CD"));
    label(canvas, "Footer", "", muted);

    incidentPanel_ = box(canvas, "IncidentPanel", plum, wxColour("#EE487B"), 13);
    auto* band = box(incidentPanel_, "Band", wxColour("#351730"));
    label(band, "IncidentHeading", "Incident Panel", wxColour("#FFF2F8"));
    label(band, "Description", "Current incident and recovery", wxColour("#E3BDD8"));
    auto* tag = box(band, "Tag", wxColour("#94274C"));
    label(tag, "Current", "CURRENT INCIDENT", wxColour("#FFDBE6"));

    auto* art = new wxPanel(incidentPanel_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE, "Art");
    art->SetBackgroundStyle(wxBG_STYLE_PAINT);
    art->Bind(wxEVT_PAINT, [art, plum](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(art);
        dc.SetBackground(wxBrush(plum));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> g(wxGraphicsContext::Create(dc));
        if (!g) return;
        const auto size = art->GetClientSize();
        g->Scale(size.x / 207., size.y / 182.);
        g->Translate(9, 4);
        g->SetBrush(wxBrush("#591D42"));
        g->SetPen(wxPen("#FF5C8F", 2));
        g->DrawEllipse(-5, 125, 196, 48);
        g->SetBrush(*wxTRANSPARENT_BRUSH);
        g->SetPen(wxPen("#9E426F", 1));
        g->DrawEllipse(12, 134, 162, 30);
        const auto polygon = [&g](std::initializer_list<wxPoint2DDouble> points) {
            auto path = g->CreatePath();
            path.MoveToPoint(*points.begin());
            for (auto it = points.begin()+1; it != points.end(); ++it) path.AddLineToPoint(*it);
            path.CloseSubpath();
            g->DrawPath(path);
        };
        g->SetBrush(g->CreateLinearGradientBrush(21, 6, 163, 109, wxColour("#17163F"), wxColour("#2A102D")));
        g->SetPen(wxPen("#AD7CFF", 2));
        polygon({{21,6},{144,0},{163,109},{37,119}});
        g->SetBrush(wxBrush("#633258"));
        g->SetPen(wxPen("#C477A5", 2));
        polygon({{37,119},{163,109},{194,129},{65,141}});
        g->SetBrush(wxBrush("#8A2852"));
        g->SetPen(wxPen("#FF82A4", 3));
        polygon({{94,26},{127,75},{62,75}});
        g->SetPen(wxPen("#FFF2FA", 3));
        g->StrokeLine(94,42,94,57);
        g->SetPen(*wxTRANSPARENT_PEN);
        g->SetBrush(wxBrush("#FFF2FA"));
        g->DrawEllipse(92,62,4,4);
    });
    auto* line = new wxPanel(incidentPanel_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE, "Divider");
    line->SetBackgroundColour("#5D4569");
    label(incidentPanel_, "Incident", "", *wxWHITE);
    label(incidentPanel_, "Target", "", wxColour("#C2CBE3"));
    auto* identity = box(incidentPanel_, "Identity", wxColour("#262A51"));
    label(identity, "Id", "", wxColour("#CBD5FF"));
    label(incidentPanel_, "Detected", "", wxColour("#D3D9EA"));
    auto* status = box(incidentPanel_, "Status", wxColour("#812C4F"));
    label(status, "State", "", *wxWHITE);
    for (const wxString key : {"Evidence", "Plan", "Verification"}) {
        auto* card = box(incidentPanel_, key+"Box", wxColour("#151E37"), wxColour("#343454"), 10);
        label(card, key+"Title", "", wxColour("#F4EFFF"));
        for (int j = 0; j < 4; ++j)
            label(card, key+wxString::Format("%d",j), "", wxColour("#B9C7E3"));
    }
    label(incidentPanel_, "Alert", "", wxColour("#DFC1D9"));
    label(incidentPanel_, "Approval", "", wxColour("#D1DDF2"));
    button(incidentPanel_, "Decline", "Decline", wxColour("#182139"), wxColour("#6882A0"));
    button(incidentPanel_, "Approve", "Approve plan", wxColour("#6242C7"), wxColour("#B395FF"));

    applicationPanel_ = box(canvas, "ApplicationPanel", panelInk, wxColour("#527EE7"));
    activityPanel_ = box(canvas, "ActivityPanel", panelInk, wxColour("#815CF0"));
    historyPanel_ = box(canvas, "HistoryPanel", panelInk, wxColour("#4F8ADD"));
    label(applicationPanel_, "AppHeading", "Application Panel", text);
    label(applicationPanel_, "AppSubtitle", "Selected owned application", muted);
    auto* appTag = box(applicationPanel_, "AppTag", wxColour("#2A2A5A"));
    label(appTag, "Application", "STUDY-ROOM BOOKING", wxColour("#F0EAFF"));
    label(activityPanel_, "ActivityHeading", "Activity Panel", text);
    label(activityPanel_, "ActivitySubtitle", "", muted);
    label(historyPanel_, "HistoryHeading", "History Panel", text);
    label(historyPanel_, "HistorySubtitle", L"Latest saved outcomes", muted);
    for (int n = 0; n < 5; ++n) {
        const auto index = wxString::Format("%d", n);
        if (n < 4) label(applicationPanel_, "App"+index, "", wxColour("#CBD7EC"));
        label(activityPanel_, "Event"+index, "", wxColour("#DCE2F7"));
    }
    for (int n = 0; n < 4; ++n) {
        const auto index = wxString::Format("%d", n);
        auto* row = box(historyPanel_, "Row"+index,
                        wxColour(n == 0 ? "#1E2B4B" : n == 2 ? "#1C2844" : "#14213A"), wxNullColour, 5);
        const wxColour ink(n ? "#E7EDFF" : "#B7C8EB");
        label(row, "History"+index, n ? "" : "Incident", ink);
        label(row, "Outcome"+index, n ? "" : "Prior outcome", ink);
        label(row, "Final"+index, n ? "" : "Final evidence", ink);
    }
    label(historyPanel_, "History", "", wxColour("#DCE2F7"));
    label(historyPanel_, "HistoryNote", "Recovered only after independent verification and confirmed persistence.",
          wxColour("#C4D1E8"));

    // Secondary entries open read-only details from the displayed snapshot.
    // Fixed local target. Changing settings requires a separate session.
    home->Bind(wxEVT_BUTTON, [page](wxCommandEvent&) { page->Scroll(0, 0); });
    for (const wxString entry : {"Applications", "Incidents", "History", "Settings", "About"}) {
        rail->FindWindow("Nav"+entry)->Bind(wxEVT_BUTTON, [this, entry](wxCommandEvent&) {
            wxString message;
            if (entry == "About")
                message = L"Rivive Shield\nWindows operator · UC-01\nOriginal screen concept by Rawaa Hagrs.";
            else if (entry == "Settings")
                message = "Fixed Windows session. Select Start booking to inspect the local target.";
            else {
                auto* panel = entry == "Applications" ? applicationPanel_ :
                                    entry == "Incidents" ? incidentPanel_ : historyPanel_;
                message = panel->GetLabel();
            }
            wxMessageBox(message, entry + L" · Local session", wxOK | wxICON_INFORMATION, frame_);
        });
    }

    // The full-width coordinates follow the reviewed 1280 x 755 composition.
    // At smaller widths use a stacked canvas with a fixed navigation rail.
    shell->Bind(wxEVT_SIZE, [shell, page, canvas, rail](wxSizeEvent& e) {
        e.Skip();
        const wxSize client = shell->GetClientSize();
        const double dpi = shell->GetDPIScaleFactor();
        if (client.x < 480*dpi || client.y < 250*dpi) return;
        const bool narrow = client.x < 1090*dpi;
        const double unit = narrow ? dpi : std::min(client.x/1280., 1.28*dpi);
        const auto px = [unit](double n) { return static_cast<int>(std::lround(n*unit)); };
        const int railWidth = px(narrow ? 150 : 170);
        rail->SetSize(0, 0, railWidth, client.y);
        page->SetSize(railWidth, 0, client.x-railWidth, client.y);
        const int pageHeight = px(narrow ? 1585 : 755);
        page->SetVirtualSize(1, pageHeight);
        const auto viewport = page->GetClientSize();
        const int span = static_cast<int>(viewport.x/unit);
        const int left = narrow ? 12 : std::max(19, (span - 1069) / 2);
        const int width = narrow ? span - 24 : std::min(1069, span - left - 20);
        const int offset = page->CalcScrolledPosition(wxPoint(0,0)).y;
        canvas->SetSize(0, offset, viewport.x, std::max(viewport.y, pageHeight));

        const auto place = [shell, px, unit, dpi](const wxString& key, int x, int y, int w, int h,
                                                  int font = 0, bool bold = false) {
            auto* item = shell->FindWindow(key);
            if (font) {
                const auto type = wxFontInfo(font * .75 * unit / dpi).FaceName("Verdana").Bold(bold);
                item->SetFont(type);
            }
            item->SetSize(px(x), px(y), px(w), px(h));
        };
        // Text positions specify baselines as in the SVG. Use actual native
        // metrics to keep adjacent text and badges aligned across DPI settings.
        const auto write = [shell, px, unit, dpi](const wxString& key, int x, int baseline,
                                                  int widthPx, int font, bool bold = false) {
            auto* item = shell->FindWindow(key);
            double points = font * .75 * unit / dpi;
            item->SetFont(wxFontInfo(points).FaceName("Verdana").Bold(bold));
            const int available = px(widthPx);
            // Windows rounds fractional point sizes to whole pixels. Measure
            // again after each reduction so a nearly fitting line stays whole.
            const double minimum = .82 * points;
            const auto caption = item->GetLabel();
            while (points > minimum && item->GetTextExtent(caption).x + 3 > available) {
                points = std::max(minimum, points - .5);
                item->SetFont(wxFontInfo(points).FaceName("Verdana").Bold(bold));
            }
            int w{}, h{}, descent{};
            item->GetTextExtent("Hg", &w, &h, &descent);
            item->SetSize(px(x), px(baseline)-h+descent, available, h+1);
        };
        const int rw = narrow ? 150 : 170;
        const int railH = static_cast<int>(client.y/unit);
        const bool shortRail = railH < 510;
        place("Logo", (rw-(shortRail ? 62 : 90))/2, shortRail ? 12 : 22,
              shortRail ? 62 : 90, shortRail ? 84 : 122);
        int navY = shortRail ? 108 : 168;
        for (const auto& key : {"Home","NavApplications","NavIncidents","NavHistory","NavSettings","NavAbout"}) {
            place(key, 12, navY, rw-25, 36, narrow ? 13 : 14, wxString(key) == "Home");
            navY += 46;
        }
        place("Setup", 12, railH-54, rw-24, 25, narrow ? 10 : 11, true);
        write("Product", left+1, 43, 108, 29, true);
        write("Brand", left+113, 43, 135, 29, true);
        write("Subtitle", left+1, 68, width-2, 15);
        place("ConnectionBadge", left+width-(narrow ? 198 : 214), 31, 198, 25);
        write("Connection", 10, 17, 180, 12, true);

        place("IncidentPanel", left, 89, width, narrow ? 705 : 366);
        place("Band", 1, 1, width-2, 44);
        write("IncidentHeading", 17, 30, 173, 21, true);
        write("Description", 195, 30, std::max(1,width-400), 14);
        shell->FindWindow("Description")->Show(!narrow);
        place("Tag", width-181, 10, 157, 25);
        write("Current", 11, 17, 138, 12, true);
        place("Art", narrow ? 8 : 27, narrow ? 49 : 87, narrow ? 85 : 207, narrow ? 75 : 182);
        place("Divider", 246, 60, 1, 237);
        shell->FindWindow("Divider")->Show(!narrow);
        const int start = narrow ? 100 : 266;
        const int body = width-start-21;
        write("Incident", start, 77, body, narrow ? 17 : 24, true);
        write("Target", start, 102, body, narrow ? 12 : 15);
        const int metadata = narrow ? 130 : 115;
        const int pad = narrow ? 15 : start;
        place("Identity", pad, metadata, 105, 25);
        write("Id", 11, 17, 86, 12, true);
        write("Detected", pad+123, metadata+17, 216, 13);
        place("Status", narrow ? pad : width-296, narrow ? 163 : metadata, narrow ? 295 : 274, 25);
        write("State", 11, 17, narrow ? 277 : 256, 12, true);
        const int space = width-pad-21;
        const int one = (space-18)/3;
        int k = 0;
        for (const wxString key : {"Evidence","Plan","Verification"}) {
            const int cw = narrow ? space : (k == 2 ? space-2*one-18 : one);
            place(key+"Box", narrow ? pad : pad+k*(one+9), narrow ? 201+k*126 : 156, cw, 120);
            write(key+"Title", 14, 25, cw-24, 15, true);
            for (int j = 0; j < 4; ++j) write(key+wxString::Format("%d",j), 14, 50+j*20, cw-24, 13);
            ++k;
        }
        write("Alert", pad, narrow ? 594 : 296, space, 12);
        write("Approval", pad, narrow ? 617 : 318, narrow ? space : space-346, 12);
        place("Decline", width-359, narrow ? 642 : 312, 105, 36, 14, true);
        place("Approve", width-244, narrow ? 642 : 312, 223, 36, 13, true);

        const int aw = narrow ? width : 253;
        const int tw = narrow ? width : 303;
        const int hw = narrow ? width : width-580;
        place("ApplicationPanel", left, narrow ? 807 : 470, aw, 236);
        place("ActivityPanel", narrow ? left : left+265, narrow ? 1055 : 470, tw, 236);
        place("HistoryPanel", narrow ? left : left+580, narrow ? 1303 : 470, hw, 236);
        write("AppHeading", 16, 28, aw-28, 19, true);
        write("AppSubtitle", 16, 50, aw-28, 13);
        place("AppTag", 16, 69, 220, 25);
        write("Application", 11, 17, 200, 12, true);
        write("ActivityHeading", 16, 28, tw-28, 19, true);
        write("ActivitySubtitle", 16, 50, tw-28, 13);
        write("HistoryHeading", 16, 28, hw-28, 19, true);
        write("HistorySubtitle", 16, 50, hw-28, 13);
        for (int n = 0; n < 5; ++n) {
            const auto index = wxString::Format("%d", n);
            if (n < 4) write("App"+index, 17, 123+n*26, aw-29, 14);
            write("Event"+index, 16, 80+n*27, tw-26, 12);
        }
        for (int n = 0; n < 4; ++n) {
            const auto index = wxString::Format("%d", n);
            place("Row"+index, 16, 65+n*31, hw-32, 27);
            write("History"+index, 15, 18, 102, 12, n == 0);
            write("Outcome"+index, 122, 18, hw-320, 12, n == 0);
            write("Final"+index, hw-187, 18, 146, 12, n == 0);
        }
        write("History", 22, 118, hw-40, 13);
        write("HistoryNote", 16, 215, hw-28, 11);
        shell->FindWindow("Footer")->SetLabel(narrow ?
            "Local rule-based diagnosis   /   Closing leaves booking running." :
            "Windows x64   /   Local rule-based diagnosis   /   Closing this window leaves booking running.   /   Screen design by Rawaa Hagrs");
        write("Footer", left+1, narrow ? 1561 : 733, width-4, 12);
        shell->Refresh(false);
    });
    const auto work = wxDisplay(frame_).GetClientArea().GetSize();
    frame_->SetMinSize(frame_->FromDIP(wxSize(705, 520)));
    frame_->SetClientSize(frame_->FromDIP(wxSize(1280, 755)));
    auto preferred = frame_->GetSize();
    preferred.DecTo(work);
    frame_->SetSize(preferred);
    frame_->Centre();
    return std::monostate{};
}

void WxDesktopView::show() {
    if (frame_) frame_->Show();
}

void WxDesktopView::postToUi(std::function<void()> work) {
    // Composition must stop producers before releasing the view. The frame
    // owns pending callbacks and removes them when the window is destroyed.
    if (frame_ && work) frame_->CallAfter(std::move(work));
}

void WxDesktopView::showError(const Error& error) {
    if (!frame_) return;
    OperatorView unavailable{};
    unavailable.repairsBlocked = true;
    unavailable.visibleError = error;
    unavailable.historyError = Error{error.code, "History unavailable."};
    render(unavailable);
}

void WxDesktopView::render(const OperatorView& view) {
    if (!frame_) return;
    auto* shell = frame_->FindWindow("Shell");
    const auto put = [shell](const wxString& name, const wxString& value) {
        auto* item = static_cast<wxStaticText*>(shell->FindWindow(name));
        item->SetLabelText(value);
    };
    // Keep displayed metadata bounded and remove embedded line breaks.
    const auto safe = [](const std::string& text) {
        wxString s = wxString::FromUTF8(text.substr(0, 160));
        s.Replace("\n", " ");
        s.Replace("\r", " ");
        s.Replace("\t", " ");
        if (s.empty()) return wxString("Unavailable");
        if (s.size() > 70) return s.Left(67) + "...";
        return s;
    };
    const auto number = [](std::uint64_t n) { return wxString::FromUTF8(std::to_string(n)); };
    const auto utc = [](UtcTime instant) {
        const auto time = std::chrono::system_clock::to_time_t(instant);
        std::tm fields{};
        if (gmtime_s(&fields, &time) != 0) return wxString("Time unknown");
        return wxString::Format("%02d:%02d:%02d", fields.tm_hour, fields.tm_min, fields.tm_sec);
    };
    // Keep every success label consistent with the saved verification summary.
    // The core owns authorization and the full provenance checks.
    const auto confirmedRecovery = [&view](const IncidentRecord& record) {
        const auto& incident = record.incident;
        if (!view.durable || !record.recordVersion || incident.status != IncidentStatus::Recovered ||
            incident.plans.empty() || incident.approvals.empty() ||
            record.attempts.empty() || record.executions.empty() || record.verifications.empty()) return false;
        const auto& plan = incident.plans.back();
        const auto& approval = incident.approvals.back();
        const auto& attempt = record.attempts.back();
        const auto& execution = record.executions.back();
        const auto& proof = record.verifications.back();
        if (plan.action != ActionId::StartStoppedOwnedTarget || plan.incidentId != incident.id ||
            approval.decision != ApprovalDecision::Approve || approval.incidentId != incident.id ||
            approval.planId != plan.id || approval.planRevision != plan.revision ||
            approval.id.empty() || attempt.approvalId != approval.id ||
            attempt.planId != plan.id || attempt.planRevision != plan.revision ||
            attempt.id.empty() || attempt.incidentId != incident.id || !attempt.dispatchClaimedAt ||
            attempt.status != AttemptStatus::Succeeded || execution.attemptId != attempt.id ||
            execution.outcome != ExecutionOutcome::Applied || !execution.resultingProcess ||
            execution.resultingProcess->state != ProcessState::Running || proof.attemptId != attempt.id ||
            proof.processCheck != CheckOutcome::Passed || proof.databaseCheck != CheckOutcome::Passed ||
            proof.functionalCheck != CheckOutcome::Passed || proof.evidence.size() != 3) return false;
        const auto& fresh = execution.resultingProcess->identity;
        if (fresh.controllerSessionId != plan.expectedProcess.controllerSessionId ||
            fresh.generation <= plan.expectedProcess.generation) return false;
        const auto sameGeneration = [](const ProcessIdentity& a, const ProcessIdentity& b) {
            return a.controllerSessionId == b.controllerSessionId && a.generation == b.generation &&
                a.processId == b.processId && a.creationToken == b.creationToken;
        };
        bool process = false, database = false, functional = false;
        for (const auto& e : proof.evidence) {
            if (const auto* p = std::get_if<ProcessObservation>(&e.observation))
                process = e.kind == EvidenceKind::Process && p->state == ProcessState::Running &&
                    sameGeneration(p->identity, fresh);
            else if (const auto* d = std::get_if<DatabaseCheck>(&e.observation))
                database = e.kind == EvidenceKind::Database && d->writersConfirmedStopped &&
                    d->integrity == CheckOutcome::Passed && d->foreignKeys == CheckOutcome::Passed &&
                    sameGeneration(d->checkedGeneration, plan.expectedProcess);
            else if (const auto* h = std::get_if<HttpObservation>(&e.observation))
                functional = e.kind == EvidenceKind::Http && h->method == HttpMethod::Get &&
                    h->outcome == HttpOutcome::Completed && h->statusCode == 200u && !h->captureUncertain &&
                    h->ownerSnapshot && h->ownerSnapshot->expectedTarget &&
                    sameGeneration(*h->ownerSnapshot->expectedTarget, fresh);
        }
        return process && database && functional;
    };
    const auto state = [&confirmedRecovery](const IncidentRecord& record) -> wxString {
        switch (record.incident.status) {
        case IncidentStatus::Detected: return "Detected";
        case IncidentStatus::Diagnosing: return "Diagnosing";
        case IncidentStatus::AwaitingApproval: return "Awaiting approval";
        case IncidentStatus::Executing: return "Executing";
        case IncidentStatus::Verifying: return "Verifying";
        case IncidentStatus::Recovered: return confirmedRecovery(record) ? "Recovered" : "Unconfirmed";
        case IncidentStatus::Declined: return "Declined";
        case IncidentStatus::Unresolved: return "Unresolved";
        case IncidentStatus::NeedsReview: return "Needs review";
        }
        return "Unknown";
    };
    const auto check = [](CheckOutcome outcome) -> wxString {
        switch (outcome) {
        case CheckOutcome::Passed: return "Passed";
        case CheckOutcome::Failed: return "Failed";
        case CheckOutcome::Inconclusive: return "Inconclusive";
        case CheckOutcome::NotRun: return "Not run";
        }
        return "Unknown";
    };
    const auto process = [](ProcessState value) -> wxString {
        switch (value) {
        case ProcessState::Running: return "Running";
        case ProcessState::Exited: return "Exited";
        case ProcessState::NotStarted: return "Not started";
        case ProcessState::Unknown: return "Unknown";
        }
        return "Unknown";
    };
    const auto http = [](const HttpObservation& observation) -> wxString {
        if (observation.outcome == HttpOutcome::ObservationLimitExceeded)
            return "Limit exceeded / inconclusive";
        if (observation.captureUncertain) return "Capture uncertain";
        switch (observation.outcome) {
        case HttpOutcome::Completed: return observation.statusCode
            ? wxString::Format("HTTP %u / complete", *observation.statusCode) : wxString("Complete / status unknown");
        case HttpOutcome::Incomplete: return "Incomplete";
        case HttpOutcome::Unsupported: return "Unsupported";
        default: return "Capture uncertain";
        }
    };

    const auto indexed = [](const wxString& prefix, int n) {
        return prefix + wxString::Format("%d", n);
    };
    wxString target = L"Study-room Booking • local service";
    wxString alert, approval, title, detected, id, badge, details, planDetails;
    wxString connection = "Connection: No data";
    wxString processLine = "Process: No observation";
    if (view.process) {
        processLine = "Process: " + process(view.process->state);
        details = "Session   " + safe(view.process->identity.controllerSessionId) + "\nGeneration   " +
                  number(view.process->identity.generation) + "\nPID   " + number(view.process->identity.processId);
    }
    if (!view.recentActivity.empty()) {
        const auto& snapshot = view.recentActivity.back().ownerSnapshot;
        connection = snapshot && snapshot->attribution == Attribution::SnapshotCandidate
                   ? "Snapshot candidate only" : "Attribution unknown";
    }
    put("App0", "Target: BookingBackend");
    put("App1", "HTTP/1.1 on loopback");
    put("App2", connection);
    put("App3", processLine);
    applicationPanel_->SetLabel(target + "\n" + connection + "\n" + processLine + "\n" + details);

    std::vector<wxString> evidence, plan, verification, events;
    wxString action = "Approve plan";
    wxString planTitle = "Exact recovery";
    wxString incidentDetails;
    bool stale = false;
    if (view.current) {
        const auto& record = *view.current;
        const auto& i = record.incident;
        id = safe(i.id);
        detected = "Detected " + utc(i.detectedAt);
        badge = state(record).Upper();
        switch (i.kind) {
        case IncidentKind::ProcessExited: title = "Owned booking service unavailable"; break;
        case IncidentKind::HttpErrorResponse: title = "HTTP error response observed"; break;
        case IncidentKind::ResponseIncomplete: title = "Incomplete response"; break;
        case IncidentKind::ObservationLimitExceeded: title = "Inconclusive evidence"; break;
        case IncidentKind::DatabaseCheckFailed: title = "Database check failed"; break;
        default: title = "Cause unknown"; break;
        }
        events.push_back(utc(i.detectedAt) + "  Incident detected");
        incidentDetails = id + "   /   Revision " + number(i.revision) + "\n" + state(record) + "\n" + target;
        const auto firstEvidence = i.evidence.size() > 4 ? i.evidence.size() - 4 : 0;
        for (std::size_t n = firstEvidence; n < i.evidence.size(); ++n) {
            const auto& item = i.evidence[n];
            const auto time = utc(item.observedAt) + "  ";
            incidentDetails += "\n" + safe(item.id) + "   ";
            if (const auto* p = std::get_if<ProcessObservation>(&item.observation)) {
                incidentDetails += process(p->state) + "   /   gen. " + number(p->identity.generation);
                events.push_back(time + "Process " + process(p->state).Lower());
            } else if (const auto* db = std::get_if<DatabaseCheck>(&item.observation)) {
                const auto gen = number(db->checkedGeneration.generation);
                incidentDetails += "SQLite   /   gen. " + gen + "   /   " + safe(db->configuredDatabaseKey);
                evidence.push_back(db->writersConfirmedStopped ?
                    "All writers stopped (gen. " + gen + ")." : wxString("Writers unconfirmed."));
                if (db->writersConfirmedStopped && db->integrity == CheckOutcome::Passed &&
                    db->foreignKeys == CheckOutcome::Passed) {
                    evidence.push_back("SQLite check passed after stop,");
                    evidence.push_back("bound to stopped generation " + gen + ".");
                    events.push_back(time + "Read-only SQLite check passed");
                } else {
                    evidence.push_back("Integrity: " + check(db->integrity));
                    evidence.push_back("Foreign keys: " + check(db->foreignKeys));
                    events.push_back(time + "SQLite check recorded");
                }
            } else if (const auto* h = std::get_if<HttpObservation>(&item.observation)) {
                incidentDetails += http(*h);
                evidence.push_back(safe(item.id) + "   " + http(*h));
                events.push_back(time + "HTTP observation " + safe(item.id));
            } else {
                const auto message = safe(std::get<Error>(item.observation).sanitizedMessage);
                incidentDetails += message;
                evidence.push_back(message);
                events.push_back(time + "Error recorded");
            }
        }
        if (evidence.empty() && view.process) evidence.push_back(processLine);
        if (!i.plans.empty()) {
            // A recorded plan is a display value. Only the core can decide
            // whether a particular plan is still eligible or may execute.
            const auto& p = i.plans.back();
            const auto pid = safe(p.id);
            const bool start = p.action == ActionId::StartStoppedOwnedTarget;
            const wxString verb = start ? "Start" : "Force-stop";
            stale = i.status == IncidentStatus::AwaitingApproval &&
                (std::chrono::system_clock::now() >= p.expiresAt ||
                 (view.visibleError && (view.visibleError->code == ErrorCode::Stale ||
                                        view.visibleError->code == ErrorCode::Expired)));
            planTitle += L" · " + verb.Upper();
            badge += L" · PLAN " + pid;
            plan.push_back((stale ? "STALE plan " : "Plan ") + pid + "   /   v" + number(p.revision));
            plan.push_back(safe(p.explanation));
            plan.push_back(stale ? "Await a new proposal." :
                           i.status == IncidentStatus::AwaitingApproval ? "Approval applies to this plan." :
                           "Recorded plan.");
            planDetails = "\n\n" + plan[0] + "   /   incident " + safe(p.incidentId) + "\n" + plan[1];
            planDetails += "\nSession   " + safe(p.expectedProcess.controllerSessionId) + "\nGen " +
                    number(p.expectedProcess.generation) + "   /   PID " + number(p.expectedProcess.processId) +
                    "   /   " + safe(p.expectedProcess.creationToken);
            planDetails += "\nExpires   " + utc(p.expiresAt) + " UTC\nEvidence  ";
            for (std::size_t n = 0; n < p.evidenceRefs.size() && n < 4; ++n)
                planDetails += " " + safe(p.evidenceRefs[n]);
            if (p.evidenceRefs.size() > 4) planDetails += " ...";
            events.push_back(utc(p.createdAt) + "  " + verb + " plan prepared");
            action = "Approve " + verb + " plan " + pid;
            alert = start ? "Force-stop requires a separate plan and approval."
                          : "Starting again requires a confirmed stop, SQLite checks and a new approval.";
            if (!stale && i.status == IncidentStatus::AwaitingApproval)
                events.push_back("Now          Awaiting operator approval");
        }
        if (view.durable && !i.approvals.empty() && !i.plans.empty()) {
            const auto& a = i.approvals.back();
            const auto& planRecord = i.plans.back();
            if (a.incidentId == i.id && a.planId == planRecord.id && a.planRevision == planRecord.revision) {
                approval = a.decision == ApprovalDecision::Approve ? "Recorded approval" : "Recorded rejection";
                approval += "   /   " + safe(a.planId) + " v" + number(a.planRevision) +
                            "   /   " + safe(a.incidentId) + " rev " + number(a.incidentRevision);
            }
        }
        if (!record.verifications.empty()) {
            const auto& v = record.verifications.back();
            verification = {"Attempt " + safe(v.attemptId), "Process: " + check(v.processCheck),
                            "Database: " + check(v.databaseCheck), "Functional: " + check(v.functionalCheck)};
        } else if (view.durable && record.attempts.empty() && record.executions.empty()) {
            verification = {"No execution recorded."};
            if (!i.plans.empty() && i.plans.back().action == ActionId::StartStoppedOwnedTarget)
                verification.insert(verification.end(), {"After Start, check new process,", "functional behavior and evidence."});
        }
    } else {
        id = L"—";
        title = view.historyPending ? "Loading incident history..." :
                view.durable ? "No current incident" : "Incident unavailable";
        badge = view.historyPending ? "LOADING" : "NO DATA";
    }
    const bool waiting = !stale && view.durable && !view.repairsBlocked && view.current &&
        view.current->incident.status == IncidentStatus::AwaitingApproval && !view.current->incident.plans.empty();
    const bool verifying = view.durable && view.current && view.current->incident.status == IncidentStatus::Verifying;
    const auto& current = view.current;
    if (waiting) {
        const auto& item = current->incident;
        const auto& pending = item.plans.back();
        action = pending.action == ActionId::ForceStopOwnedTarget ? "Review force-stop" : "Review new start";
        approval = "PID " + number(pending.expectedProcess.processId) + "  /  Generation " +
            number(pending.expectedProcess.generation) + "  /  Plan v" + number(pending.revision);
        badge = "AWAITING APPROVAL";
        shell->FindWindow("Approve")->SetToolTip(safe(item.id) + "/" + number(item.revision));
    } else {
        shell->FindWindow("Approve")->SetToolTip("");
        action = verifying ? "Check rooms" : "No pending decision";
        if (current) badge = state(*current).Upper();
        if (verifying) alert = "Check rooms sends one read-only GET. No booking will be created.";
        else if (current && current->incident.status == IncidentStatus::NeedsReview)
            alert = "Review the latest evidence. The application will not restart automatically.";
        else if (current && current->incident.status == IncidentStatus::Recovered)
            alert = confirmedRecovery(*current) ? "The new process, SQLite and read-only request were verified."
                                                : "Recovery unconfirmed. Review the saved evidence.";
        else if (current && current->incident.status == IncidentStatus::Declined)
            alert = "Decision saved. No command was issued for this plan.";
    }
    if (stale) {
        badge = "STALE PLAN";
        alert = "The displayed plan is no longer current.";
    }
    shell->FindWindow("Approve")->Enable(waiting || verifying);
    shell->FindWindow("Decline")->Enable(waiting);
    shell->FindWindow("Setup")->Enable(view.durable && !view.repairsBlocked && !current &&
        view.process && view.process->state == ProcessState::NotStarted);
    put("Connection", view.durable ? "LOCAL MONITOR" : "MONITOR BLOCKED");
    if (view.visibleError) alert = safe(view.visibleError->sanitizedMessage);
    if (!view.durable) alert = "BLOCKED   /   " + alert;
    if (view.repairsBlocked && !verifying) alert += "  Repairs blocked.";
    if (approval.empty()) approval = view.durable ? L"No approval recorded  ·  Actions disabled" : L"Approval unconfirmed  ·  Actions disabled";
    const auto flags = static_cast<wxStaticText*>(shell->FindWindow("Alert"));
    flags->SetForegroundColour(view.visibleError || !view.durable ? "#FFCB83" : "#DFC1D9");
    const bool closed = view.durable && current &&
        (confirmedRecovery(*current) ||
         current->incident.status == IncidentStatus::Declined ||
         current->incident.status == IncidentStatus::Unresolved);
    put("Current", closed ? "LAST INCIDENT" : current ? "CURRENT INCIDENT" : "NO INCIDENT");
    put("Id", id);
    put("Detected", detected);
    put("Incident", title);
    put("Target", target);
    put("State", badge);
    put("Alert", alert.Trim().Trim(false));
    put("Approval", approval);
    static_cast<wxButton*>(shell->FindWindow("Approve"))->SetLabelText(action);
    incidentPanel_->SetLabel(title + "\n\n" + incidentDetails + planDetails + "\n\n" + approval + "\n" + alert);

    if (evidence.size() > 4) evidence.erase(evidence.begin(), evidence.end() - 4);
    if (evidence.empty()) evidence.push_back("No evidence");
    if (plan.empty()) plan.push_back(view.durable ? "No proposal" : "No confirmed proposal");
    if (verification.empty()) verification.push_back("No verification reported");
    const auto rows = [&](const wxString& prefix, const std::vector<wxString>& lines, int limit) {
        for (int n = 0; n < limit; ++n)
            put(indexed(prefix, n), n < static_cast<int>(lines.size()) ? lines[n] : wxString{});
    };
    put("EvidenceTitle", L"Evidence · read-only");
    put("PlanTitle", planTitle);
    put("VerificationTitle", "Independent verification");
    rows("Evidence", evidence, 4);
    rows("Plan", plan, 4);
    rows("Verification", verification, 4);
    put("ActivitySubtitle", current && !closed ? L"Current incident · " + id : wxString("Recent observations"));
    const auto firstActivity = view.recentActivity.size() > 3 ? view.recentActivity.size() - 3 : 0;
    for (std::size_t n = firstActivity; n < view.recentActivity.size(); ++n) {
        const auto& h = view.recentActivity[n];
        events.push_back(utc(h.observedAt) + "  " + http(h));
    }
    if (events.empty()) events.push_back("No observations");
    if (events.size() > 5) events.erase(events.begin(), events.end() - 5);
    rows("Event", events, 5);

    wxString history, priorDetails;
    int count = 0;
    if (view.historyError) history = safe(view.historyError->sanitizedMessage);
    else if (view.historyPending) history = "Loading incident history...";
    else {
        // The bounded page contains versions, not one row per incident.
        // Show only the newest loaded version, including a freshly closed case.
        std::vector<IncidentId> shown;
        for (const auto& prior : view.historyPage) {
            if (count == 3) break;
            const auto& key = prior.incident.id;
            if (!prior.recordVersion || key.empty() ||
                std::find(shown.begin(), shown.end(), key) != shown.end()) continue;
            if (current && key == current->incident.id &&
                (!closed || prior.recordVersion != current->recordVersion ||
                 prior.incident.status != current->incident.status)) continue;
            if (std::any_of(view.historyPage.begin(), view.historyPage.end(), [&](const auto& row) {
                    return row.incident.id == key && row.recordVersion > prior.recordVersion;
                })) continue;
            shown.push_back(key);
            ++count;
            const auto outcome = prior.incident.status;
            const auto result = state(prior);
            const bool persisted = view.durable && prior.recordVersion != 0;
            wxString proof = "Inconclusive";
            if (persisted && outcome == IncidentStatus::Declined) proof = "Closure persisted";
            if (confirmedRecovery(prior)) proof = "Verified + persisted";
            put(indexed("History", count), safe(prior.incident.id));
            put(indexed("Outcome", count), result);
            put(indexed("Final", count), proof);
            shell->FindWindow(indexed("Outcome",count))->SetForegroundColour(
                proof == "Verified + persisted" ? "#8CF2C7" : "#DACEED");
            priorDetails += safe(key) + "  v" + number(prior.recordVersion) + "    " + result + "    " + proof + "\n";
        }
        if (!count) history = "No saved outcomes on this page";
    }
    for (int n = 1; n <= 3; ++n) {
        if (n > count) {
            put(indexed("History",n), "");
            put(indexed("Outcome",n), "");
            put(indexed("Final",n), "");
        }
        shell->FindWindow(indexed("Row",n))->Show(n <= count);
    }
    put("History", history);
    shell->FindWindow("History")->Show(!history.empty());
    historyPanel_->SetLabel(history.empty() ? priorDetails : history);
    // Only explicit Home navigation resets the reading position.
    shell->SendSizeEvent();
}

} // namespace rivive::p3_draft
