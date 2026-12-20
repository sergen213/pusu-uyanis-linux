// pusu-installer.exe: the Windows setup wizard (Setup.exe unpacks the runtime and starts it)
// plus the command-line install, uninstall and in-game update steps. Same import core and the
// same look as the Linux installer (installer_main.cpp): the original menu art, the condensed
// heading and the Choose media -> Import -> Play step strip.
#include "importer.hpp"
#include "platform.hpp"
#include "settings.hpp"
#include "updater.hpp"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <algorithm>
// GDI+ headers use min/max, which NOMINMAX (cmake/windows.cmake) removes from windows.h.
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>

#include <array>
#include <atomic>
#include <cmath>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
using pusu::platform::wide;
using pusu::platform::narrow;

constexpr COLORREF background = RGB(10, 10, 12), panel = RGB(28, 28, 30), text_color = RGB(242, 242, 242),
                   dim = RGB(160, 160, 164), blood = RGB(142, 0, 0), badge_gray = RGB(72, 72, 76),
                   badge_done = RGB(78, 14, 14), line_gray = RGB(110, 110, 114);
constexpr UINT progress_message = WM_APP + 1, finished_message = WM_APP + 2;

enum Control : int {
    source_edit = 100, disc_button, zip_button, folder_button, destination_edit, destination_button,
    start_menu_box, desktop_box, install_button, play_button
};

void report_to_console(double fraction, std::string_view message) {
    std::cerr << int(std::clamp(fraction, 0.0, 1.0) * 100) << "% " << message << '\n';
}

struct Wizard {
    HWND window{};
    HFONT heading{}, body{}, bold{}, small{}, action{};
    std::unique_ptr<Gdiplus::Bitmap> art;
    Gdiplus::Rect art_band; // Rows that hold the picture (the menu texture has black letterbox bars).
    HBRUSH edit_brush{};
    int dpi{96};
    std::array<HWND, 2> edits{};
    std::vector<HWND> buttons;
    bool start_menu{true}, desktop{true};
    int step{0};
    bool busy{}, installed{};
    fs::path root, detected;
    std::mutex mutex;
    double fraction{};
    std::string status{"Choose the original game and a folder, then select Install."};
    std::string failure;
    std::thread worker;

    int px(int value) const { return MulDiv(value, dpi, 96); }
};
Wizard* wizard;

// Same rule as setup_art.hpp picture_band: rows where most sampled pixels are not black.
Gdiplus::Rect picture_band(Gdiplus::Bitmap& image) {
    const int width = int(image.GetWidth()), height = int(image.GetHeight());
    Gdiplus::BitmapData data{};
    Gdiplus::Rect all(0, 0, width, height);
    if (image.LockBits(&all, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &data) != Gdiplus::Ok) return all;
    const auto lit = [&](int row) {
        const auto* line = reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(data.Scan0) + std::ptrdiff_t(row) * data.Stride);
        int bright = 0;
        for (int x = 0; x < width; x += 4) {
            const auto p = line[x];
            if (((p >> 16) & 255) + ((p >> 8) & 255) + (p & 255) > 3 * 14) ++bright;
        }
        return bright * 2 > (width + 3) / 4;
    };
    int top = 0, bottom = height;
    while (top < height - 1 && !lit(top)) ++top;
    while (bottom > top + 1 && !lit(bottom - 1)) --bottom;
    image.UnlockBits(&data);
    return {0, top, width, bottom - top};
}

HFONT make_font(int dpi, int points, int weight, const wchar_t* face) {
    return CreateFontW(-MulDiv(points, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

void fonts(Wizard& ui) {
    for (HFONT font : {ui.heading, ui.body, ui.bold, ui.small, ui.action}) if (font) DeleteObject(font);
    ui.action = make_font(ui.dpi, 12, FW_BOLD, L"Segoe UI");
    ui.heading = make_font(ui.dpi, 25, FW_HEAVY, L"Bahnschrift SemiBold SemiConden");
    ui.body = make_font(ui.dpi, 10, FW_NORMAL, L"Segoe UI");
    ui.bold = make_font(ui.dpi, 10, FW_BOLD, L"Segoe UI");
    ui.small = make_font(ui.dpi, 9, FW_NORMAL, L"Segoe UI");
}

std::wstring window_text(HWND control) {
    std::wstring text(std::size_t(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(std::size_t(GetWindowTextW(control, text.data(), int(text.size()))));
    return text;
}

// Layout in 96-dpi units; the right column starts after the artwork band.
struct Layout {
    int left, right, width;
    RECT steps, intro, source_label, source, source_buttons, found, destination_label, destination, boxes,
         progress, status, actions;
};
Layout layout(const Wizard& ui) {
    RECT client{};
    GetClientRect(ui.window, &client);
    Layout l{};
    l.left = ui.px(470);
    l.right = client.right - ui.px(40);
    l.width = l.right - l.left;
    auto row = [&](int top, int height) { return RECT{l.left, ui.px(top), l.right, ui.px(top + height)}; };
    l.steps = row(92, 30);
    l.intro = row(136, 64);
    l.source_label = row(212, 22);
    l.source = row(236, 30);
    l.source_buttons = row(274, 32);
    l.found = row(312, 22);
    l.destination_label = row(346, 22);
    l.destination = row(370, 30);
    l.boxes = row(412, 26);
    l.progress = row(456, 8);
    l.status = row(472, 66);
    l.actions = RECT{l.left, client.bottom - ui.px(80), l.right, client.bottom - ui.px(32)};
    return l;
}

void place_controls(Wizard& ui) {
    const auto l = layout(ui);
    const int browse = ui.px(170);
    MoveWindow(ui.edits[0], l.source.left, l.source.top, l.source.right - l.source.left, l.source.bottom - l.source.top, TRUE);
    const int third = (l.width - ui.px(20)) / 3;
    for (int i = 0; i < 3; ++i)
        MoveWindow(GetDlgItem(ui.window, disc_button + i), l.left + i * (third + ui.px(10)), l.source_buttons.top,
                   third, l.source_buttons.bottom - l.source_buttons.top, TRUE);
    MoveWindow(ui.edits[1], l.left, l.destination.top, l.width - browse - ui.px(10), l.destination.bottom - l.destination.top, TRUE);
    MoveWindow(GetDlgItem(ui.window, destination_button), l.right - browse, l.destination.top, browse,
               l.destination.bottom - l.destination.top, TRUE);
    MoveWindow(GetDlgItem(ui.window, start_menu_box), l.left, l.boxes.top, ui.px(240), l.boxes.bottom - l.boxes.top, TRUE);
    MoveWindow(GetDlgItem(ui.window, desktop_box), l.left + ui.px(250), l.boxes.top, ui.px(240), l.boxes.bottom - l.boxes.top, TRUE);
    const int action = ui.px(180), gap = ui.px(14);
    MoveWindow(GetDlgItem(ui.window, play_button), l.right - action, l.actions.top, action, l.actions.bottom - l.actions.top, TRUE);
    MoveWindow(GetDlgItem(ui.window, install_button), l.right - 2 * action - gap, l.actions.top, action,
               l.actions.bottom - l.actions.top, TRUE);
}

void fill(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

void draw_text(HDC dc, HFONT font, COLORREF color, const std::wstring& text, RECT rect, UINT format) {
    SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.c_str(), int(text.size()), &rect, format | DT_NOPREFIX);
}

void paint(Wizard& ui, HDC target) {
    RECT client{};
    GetClientRect(ui.window, &client);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
    HGDIOBJ old = SelectObject(dc, bitmap);
    fill(dc, client, background);
    {
        Gdiplus::Graphics graphics(dc);
        graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        // The menu illustration (hall and logo) covers the window, anchored at the logo side.
        if (ui.art && ui.art_band.Height > 0) {
            const double scale = std::max(double(client.right) / ui.art_band.Width, double(client.bottom) / ui.art_band.Height);
            const int width = int(std::ceil(ui.art_band.Width * scale)), height = int(std::ceil(ui.art_band.Height * scale));
            Gdiplus::ImageAttributes clamp;
            clamp.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
            graphics.DrawImage(ui.art.get(), Gdiplus::Rect(0, (client.bottom - height) / 2, width, height), ui.art_band.X, ui.art_band.Y,
                               ui.art_band.Width, ui.art_band.Height, Gdiplus::UnitPixel, &clamp);
        }
        // Dark wash behind the form, as in the Linux installer; opaque under the controls.
        Gdiplus::LinearGradientBrush wash(Gdiplus::PointF(Gdiplus::REAL(ui.px(360)), 0), Gdiplus::PointF(Gdiplus::REAL(ui.px(620)), 0),
                                          Gdiplus::Color(0, 10, 10, 12), Gdiplus::Color(255, 10, 10, 12));
        graphics.FillRectangle(&wash, Gdiplus::REAL(ui.px(360)), 0.0f, Gdiplus::REAL(ui.px(260)), Gdiplus::REAL(client.bottom));
        Gdiplus::SolidBrush solid(Gdiplus::Color(255, 10, 10, 12));
        graphics.FillRectangle(&solid, Gdiplus::REAL(ui.px(619)), 0.0f, Gdiplus::REAL(client.right - ui.px(619)), Gdiplus::REAL(client.bottom));
        // Step strip: numbered badges joined by short lines.
        const auto l = layout(ui);
        const std::array<const wchar_t*, 3> names{L"Choose media", L"Import", L"Play"};
        int x = l.left;
        SelectObject(dc, ui.bold);
        for (int i = 0; i < 3; ++i) {
            if (i) {
                Gdiplus::Pen pen(Gdiplus::Color(150, 130, 130, 134), Gdiplus::REAL(ui.px(2)));
                const int y = (l.steps.top + l.steps.bottom) / 2;
                graphics.DrawLine(&pen, x, y, x + ui.px(26), y);
                x += ui.px(36);
            }
            const COLORREF badge = i == ui.step ? blood : i < ui.step ? badge_done : badge_gray;
            Gdiplus::SolidBrush brush(Gdiplus::Color(255, GetRValue(badge), GetGValue(badge), GetBValue(badge)));
            const int size = ui.px(24), top = (l.steps.top + l.steps.bottom - size) / 2;
            graphics.FillEllipse(&brush, x, top, size, size);
            draw_text(dc, ui.bold, i <= ui.step ? RGB(255, 255, 255) : RGB(210, 210, 212), std::to_wstring(i + 1),
                      RECT{x, top, x + size, top + size}, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            x += size + ui.px(8);
            SIZE extent{};
            GetTextExtentPoint32W(dc, names[i], int(wcslen(names[i])), &extent);
            draw_text(dc, ui.bold, i == ui.step ? text_color : RGB(140, 140, 142), names[i],
                      RECT{x, l.steps.top, x + extent.cx + 2, l.steps.bottom}, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            x += extent.cx + ui.px(10);
        }
        // Progress bar.
        fill(dc, l.progress, RGB(48, 48, 52));
        double fraction;
        {
            std::lock_guard lock(ui.mutex);
            fraction = ui.fraction;
        }
        RECT done = l.progress;
        done.right = done.left + LONG(std::lround((l.progress.right - l.progress.left) * std::clamp(fraction, 0.0, 1.0)));
        if (done.right > done.left) fill(dc, done, RGB(180, 20, 20));
    }
    const auto l = layout(ui);
    draw_text(dc, ui.heading, text_color, L"WINDOWS INSTALLATION", RECT{l.left, ui.px(30), l.right, ui.px(88)}, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    draw_text(dc, ui.body, dim,
              L"Install from the original Pusu disc or a disc image (CUE/BIN, ISO), a ZIP of the game or disc files, "
              L"or the original game already installed on this PC. Every file is checked against the original game first. "
              L"Original artwork and assets retain their owners' rights.", l.intro, DT_LEFT | DT_WORDBREAK);
    draw_text(dc, ui.bold, text_color, L"Original game", l.source_label, DT_LEFT | DT_SINGLELINE | DT_BOTTOM);
    draw_text(dc, ui.small, dim, ui.detected.empty() ? L"No installed original game found on this PC."
              : L"Found the installed original game: " + ui.detected.native(), l.found, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    draw_text(dc, ui.bold, text_color, L"Install folder", l.destination_label, DT_LEFT | DT_SINGLELINE | DT_BOTTOM);
    std::wstring status;
    {
        std::lock_guard lock(ui.mutex);
        status = wide(ui.status);
    }
    draw_text(dc, ui.body, RGB(208, 208, 210), status, l.status, DT_LEFT | DT_WORDBREAK);
    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

void draw_button(Wizard& ui, const DRAWITEMSTRUCT& item) {
    const int id = int(item.CtlID);
    const bool disabled = item.itemState & ODS_DISABLED, pressed = item.itemState & ODS_SELECTED;
    const bool box = id == start_menu_box || id == desktop_box;
    HDC dc = item.hDC;
    RECT rect = item.rcItem;
    fill(dc, rect, background);
    // Backdrop under the control is the wash colour; close enough for its small area.
    if (box) {
        const bool checked = id == start_menu_box ? ui.start_menu : ui.desktop;
        const int size = ui.px(18);
        RECT mark{rect.left, (rect.top + rect.bottom - size) / 2, rect.left + size, (rect.top + rect.bottom + size) / 2};
        fill(dc, mark, disabled ? RGB(60, 60, 62) : checked ? blood : RGB(72, 72, 76));
        if (checked) { // A drawn tick: fonts under Wine may lack U+2713.
            Gdiplus::Graphics graphics(dc);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), Gdiplus::REAL(ui.px(2)));
            const Gdiplus::REAL x = Gdiplus::REAL(mark.left), y = Gdiplus::REAL(mark.top), k = Gdiplus::REAL(size) / 18;
            const Gdiplus::PointF tick[] = {{x + 4 * k, y + 9.5f * k}, {x + 7.5f * k, y + 13 * k}, {x + 14 * k, y + 5 * k}};
            graphics.DrawLines(&pen, tick, 3);
        }
        RECT label{mark.right + ui.px(8), rect.top, rect.right, rect.bottom};
        draw_text(dc, ui.body, disabled ? RGB(110, 110, 112) : text_color, window_text(item.hwndItem), label,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    const bool primary = (id == install_button && !ui.installed) || (id == play_button && ui.installed);
    COLORREF face = primary ? (pressed ? RGB(110, 0, 0) : blood) : (pressed ? RGB(40, 40, 42) : RGB(48, 48, 52));
    if (disabled) face = RGB(38, 38, 40);
    fill(dc, rect, face);
    if (!primary && !disabled) {
        HBRUSH frame = CreateSolidBrush(RGB(90, 90, 94));
        FrameRect(dc, &rect, frame);
        DeleteObject(frame);
    }
    const bool action = id == install_button || id == play_button;
    draw_text(dc, action ? ui.action : ui.body,
              disabled ? RGB(110, 110, 112) : RGB(255, 255, 255), window_text(item.hwndItem), rect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (item.itemState & ODS_FOCUS) {
        RECT focus = rect;
        InflateRect(&focus, -ui.px(3), -ui.px(3));
        DrawFocusRect(dc, &focus);
    }
}

std::optional<fs::path> pick(HWND owner, bool folder, const wchar_t* title, const wchar_t* filter_name, const wchar_t* pattern) {
    IFileOpenDialog* dialog{};
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog,
                                reinterpret_cast<void**>(&dialog))))
        return std::nullopt;
    std::optional<fs::path> result;
    DWORD options{};
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
    dialog->SetTitle(title);
    if (!folder) {
        const COMDLG_FILTERSPEC filter{filter_name, pattern};
        dialog->SetFileTypes(1, &filter);
    }
    IShellItem* item{};
    PWSTR path{};
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item)) &&
        SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        result = fs::path(path);
        CoTaskMemFree(path);
    }
    if (item) item->Release();
    dialog->Release();
    return result;
}

void set_busy(Wizard& ui, bool busy) {
    ui.busy = busy;
    for (int id = source_edit; id <= install_button; ++id) EnableWindow(GetDlgItem(ui.window, id), !busy);
    EnableWindow(GetDlgItem(ui.window, play_button), !busy && ui.installed);
}

void start_install(Wizard& ui) {
    pusu::InstallRequest request;
    request.source = fs::path(window_text(ui.edits[0]));
    request.destination = fs::path(window_text(ui.edits[1]));
    if (request.source.empty() || request.destination.empty()) {
        MessageBoxW(ui.window, L"Choose the original game and an install folder.", L"Pusu setup", MB_OK | MB_ICONWARNING);
        return;
    }
    request.runtime_directory = pusu::executable_directory();
    if (ui.start_menu) request.applications_directory = pusu::platform::start_menu_programs();
    if (ui.desktop) request.desktop_directory = pusu::platform::desktop_folder();
    ui.root = fs::absolute(request.destination).lexically_normal();
    ui.step = 1;
    {
        std::lock_guard lock(ui.mutex);
        ui.fraction = 0;
        ui.status = "Reading the original game...";
        ui.failure.clear();
    }
    set_busy(ui, true);
    InvalidateRect(ui.window, nullptr, FALSE);
    if (ui.worker.joinable()) ui.worker.join();
    ui.worker = std::thread([&ui, request] {
        std::string failure;
        try {
            pusu::install_source(request, [&ui](double fraction, std::string_view message) {
                report_to_console(fraction, message);
                {
                    std::lock_guard lock(ui.mutex);
                    ui.fraction = fraction;
                    ui.status = message;
                }
                PostMessageW(ui.window, progress_message, 0, 0);
            });
        } catch (const std::exception& error) { failure = error.what(); }
        catch (...) { failure = "Unknown installation failure"; }
        {
            std::lock_guard lock(ui.mutex);
            ui.failure = failure;
        }
        PostMessageW(ui.window, finished_message, 0, 0);
    });
}

void finished(Wizard& ui) {
    std::string failure;
    {
        std::lock_guard lock(ui.mutex);
        failure = ui.failure;
        if (failure.empty()) { ui.fraction = 1; ui.status = "Installation complete. Play Pusu: settings are in the game's AYARLAR menu."; }
        else ui.status = failure;
    }
    ui.installed = failure.empty();
    ui.step = ui.installed ? 2 : 0;
    set_busy(ui, false);
    InvalidateRect(ui.window, nullptr, FALSE);
    for (HWND button : ui.buttons) InvalidateRect(button, nullptr, FALSE);
    if (ui.installed) SetFocus(GetDlgItem(ui.window, play_button));
    else MessageBoxW(ui.window, wide(failure).c_str(), L"Pusu setup", MB_OK | MB_ICONERROR);
}

void play(Wizard& ui) {
    try {
        pusu::platform::start_process(ui.root / "bin" / "pusu-game.exe", {"--data", (ui.root / "data").string()});
        DestroyWindow(ui.window);
    } catch (const std::exception& error) {
        MessageBoxW(ui.window, wide(error.what()).c_str(), L"Pusu setup", MB_OK | MB_ICONERROR);
    }
}

LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    auto& ui = *wizard;
    switch (message) {
    case WM_CREATE: {
        ui.window = window;
        ui.dpi = int(GetDpiForWindow(window));
        fonts(ui);
        ui.edit_brush = CreateSolidBrush(panel);
        auto edit = [&](int id, const std::wstring& text) {
            HWND control = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | WS_BORDER,
                                           0, 0, 10, 10, window, HMENU(INT_PTR(id)), nullptr, nullptr);
            SendMessageW(control, WM_SETFONT, WPARAM(ui.body), TRUE);
            return control;
        };
        auto button = [&](int id, const wchar_t* text) {
            HWND control = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                           0, 0, 10, 10, window, HMENU(INT_PTR(id)), nullptr, nullptr);
            ui.buttons.push_back(control);
            return control;
        };
        const auto found = pusu::find_original_games();
        if (!found.empty()) ui.detected = found.front();
        ui.edits[0] = edit(source_edit, ui.detected.native());
        button(disc_button, L"Disc or image\u2026");
        button(zip_button, L"ZIP archive\u2026");
        button(folder_button, L"Installed game\u2026");
        ui.edits[1] = edit(destination_edit, (pusu::platform::local_app_data() / L"Programs" / L"Pusu Uyan\u0131\u015f").native());
        button(destination_button, L"Choose folder\u2026");
        button(start_menu_box, L"Start menu shortcut");
        button(desktop_box, L"Desktop shortcut");
        button(install_button, L"Install");
        button(play_button, L"Play Pusu");
        EnableWindow(GetDlgItem(window, play_button), FALSE);
        place_controls(ui);
        return 0;
    }
    case WM_DPICHANGED: {
        ui.dpi = HIWORD(w);
        fonts(ui);
        for (HWND control : ui.edits) SendMessageW(control, WM_SETFONT, WPARAM(ui.body), TRUE);
        const auto* suggested = reinterpret_cast<const RECT*>(l);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SIZE:
        place_controls(ui);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        paint(ui, dc);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: // Read-only and disabled edits (during installation).
        SetTextColor(HDC(w), message == WM_CTLCOLORSTATIC ? dim : text_color);
        SetBkColor(HDC(w), panel);
        return LRESULT(ui.edit_brush);
    case WM_DRAWITEM:
        draw_button(ui, *reinterpret_cast<const DRAWITEMSTRUCT*>(l));
        return TRUE;
    case WM_COMMAND:
        if (HIWORD(w) != BN_CLICKED) break;
        switch (LOWORD(w)) {
        case disc_button:
            if (auto path = pick(window, false, L"Select the original Pusu disc image", L"Disc images and MSI (*.cue;*.bin;*.iso;*.msi)",
                                 L"*.cue;*.bin;*.iso;*.msi")) SetWindowTextW(ui.edits[0], path->c_str());
            break;
        case zip_button:
            if (auto path = pick(window, false, L"Select a ZIP of the game or disc files", L"ZIP archives (*.zip)", L"*.zip"))
                SetWindowTextW(ui.edits[0], path->c_str());
            break;
        case folder_button:
            if (auto path = pick(window, true, L"Select the installed original game folder (or the disc drive)", nullptr, nullptr))
                SetWindowTextW(ui.edits[0], path->c_str());
            break;
        case destination_button:
            if (auto path = pick(window, true, L"Select the install folder", nullptr, nullptr)) SetWindowTextW(ui.edits[1], path->c_str());
            break;
        case start_menu_box: ui.start_menu = !ui.start_menu; InvalidateRect(HWND(l), nullptr, FALSE); break;
        case desktop_box: ui.desktop = !ui.desktop; InvalidateRect(HWND(l), nullptr, FALSE); break;
        case install_button: start_install(ui); break;
        case play_button: play(ui); break;
        }
        return 0;
    case progress_message:
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case finished_message:
        if (ui.worker.joinable()) ui.worker.join();
        finished(ui);
        return 0;
    case WM_CLOSE:
        if (ui.busy) {
            MessageBoxW(window, L"Installation is in progress. Wait for it to finish before closing this window.", L"Pusu setup",
                        MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

int graphical_install() {
    Wizard ui;
    wizard = &ui;
    ULONG_PTR gdiplus{};
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&gdiplus, &input, nullptr);
    {
        const auto art = pusu::executable_directory().parent_path() / "share" / "pusu" / "installer.png";
        if (fs::exists(art)) {
            ui.art = std::make_unique<Gdiplus::Bitmap>(art.c_str());
            if (ui.art->GetLastStatus() != Gdiplus::Ok) ui.art.reset();
            else ui.art_band = picture_band(*ui.art);
        }
        WNDCLASSEXW type{sizeof type};
        type.lpfnWndProc = procedure;
        type.hInstance = GetModuleHandleW(nullptr);
        type.hIcon = LoadIconW(type.hInstance, MAKEINTRESOURCEW(1));
        type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)) /* IDC_ARROW */;
        type.lpszClassName = L"PusuSetup";
        RegisterClassExW(&type);
        const UINT dpi = GetDpiForSystem();
        RECT frame{0, 0, MulDiv(1100, int(dpi), 96), MulDiv(680, int(dpi), 96)};
        AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, FALSE, 0, dpi);
        HWND window = CreateWindowExW(0, type.lpszClassName, L"Pusu: Uyan\u0131\u015f \u2014 Setup",
                                      WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                      frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr, type.hInstance, nullptr);
        if (!window) throw std::runtime_error("Cannot open the setup window");
        ShowWindow(window, SW_SHOWNORMAL);
        SetFocus(ui.edits[0]);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (IsDialogMessageW(window, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (ui.worker.joinable()) ui.worker.join();
        ui.art.reset();
        for (HFONT font : {ui.heading, ui.body, ui.bold, ui.small, ui.action}) DeleteObject(font);
        DeleteObject(ui.edit_brush);
    }
    Gdiplus::GdiplusShutdown(gdiplus);
    return 0;
}

// Second half of an in-game update (updater.cpp): the old game started this installer from the
// verified release it extracted into `workspace` and exited. Install it, start the new game,
// and remove the workspace once this process has gone. On failure the old game starts with the reason.
int finish_update(const fs::path& root, const fs::path& data, const fs::path& settings, const fs::path& workspace,
                  const std::string& version, std::uint32_t game) {
    const auto own = fs::weakly_canonical(pusu::executable_directory());
    const auto space = fs::weakly_canonical(workspace);
    const auto inside = own.lexically_relative(space);
    if (!workspace.is_absolute() || !space.filename().string().starts_with("pusu-update-") ||
        inside.empty() || *inside.begin() == "..")
        throw std::runtime_error("--finish-update must run from its own update workspace");
    std::string failure;
    if (!pusu::platform::wait_for_exit(game, 60000)) failure = "The game did not close for the update";
    else {
        try { pusu::update_runtime(root, own.parent_path(), report_to_console); }
        catch (const std::exception& error) { failure = error.what(); }
    }
    const std::vector<std::string> common{"--data", data.string(), "--settings", settings.string()};
    auto arguments = common;
    if (failure.empty()) arguments.insert(arguments.end(), {"--updated", version});
    else arguments.insert(arguments.end(), {"--update-failed", failure});
    std::cerr << "pusu-installer: " << (failure.empty() ? "installed " + version : "update failed: " + failure) << '\n';
    pusu::platform::start_process(root / "bin" / "pusu-game.exe", arguments);
    pusu::platform::remove_after_exit({}, {space}, {});
    return failure.empty() ? 0 : 1;
}

int uninstall(const fs::path& root, bool quiet) {
    if (!quiet && MessageBoxW(nullptr, (L"Remove Pusu: Uyan\u0131\u015f from " + root.native() +
                                        L"?\n\nSaved games and settings are kept.").c_str(),
                              L"Pusu setup", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return 1;
    pusu::uninstall(root, report_to_console);
    if (!quiet) MessageBoxW(nullptr, L"Pusu was removed. Saved games and settings were kept.", L"Pusu setup", MB_OK | MB_ICONINFORMATION);
    return 0;
}

void usage() {
    std::cout << "Pusu setup (Windows)\n"
        "  pusu-installer                          open setup\n"
        "  pusu-installer --install --source SOURCE --destination DIR [--start-menu] [--desktop]\n"
        "  pusu-installer --extract-only SOURCE --destination DIR\n"
        "  pusu-installer --uninstall DIR [--quiet]\n"
        "  pusu-installer --find-original\n"
        "SOURCE: the disc drive or a disc image (CUE, BIN, ISO, MSI), a ZIP of the game or disc files,\n"
        "or the folder of the original game installed on this PC.\n";
}
} // namespace

int wmain(int argc, wchar_t** wargv) {
    const bool console = pusu::platform::attach_parent_console();
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.push_back(narrow(wargv[i]));
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int result = 1;
    try {
        if (args.size() == 1 || (args.size() == 2 && args[1] == "--setup")) result = graphical_install();
        else if (args[1] == "--help") { usage(); result = 0; }
        else if (args[1] == "--find-original") {
            for (const auto& path : pusu::find_original_games()) std::cout << path.string() << '\n';
            result = 0;
        } else if (args[1] == "--uninstall" && (args.size() == 3 || (args.size() == 4 && args[3] == "--quiet")))
            result = uninstall(fs::path(wide(args[2])), args.size() == 4);
        else if (args[1] == "--finish-update") {
            fs::path root, data, settings, workspace;
            std::string version;
            std::uint32_t game = 0;
            for (std::size_t i = 2; i + 1 < args.size(); i += 2) {
                const auto& option = args[i];
                const auto& value = args[i + 1];
                if (option == "--destination") root = wide(value);
                else if (option == "--data") data = wide(value);
                else if (option == "--settings") settings = wide(value);
                else if (option == "--workspace") workspace = wide(value);
                else if (option == "--version") version = value;
                else if (option == "--wait-pid") game = std::uint32_t(std::stoul(value));
                else throw std::runtime_error("Unknown --finish-update option: " + option);
            }
            if (root.empty() || data.empty() || settings.empty() || workspace.empty() || version.empty() || !game)
                throw std::runtime_error("--finish-update needs --destination, --data, --settings, --workspace, --version and --wait-pid");
            result = finish_update(root, data, settings, workspace, version, game);
        } else {
            pusu::InstallRequest request;
            bool extract = false, install = false, start_menu = false, desktop = false;
            for (std::size_t i = 1; i < args.size(); ++i) {
                const auto& argument = args[i];
                auto value = [&]() -> fs::path {
                    if (++i >= args.size() || args[i].empty()) throw std::runtime_error("Missing value for " + argument);
                    return fs::path(wide(args[i]));
                };
                if (argument == "--extract-only") { extract = true; request.source = value(); }
                else if (argument == "--install") install = true;
                else if (argument == "--source") request.source = value();
                else if (argument == "--destination") request.destination = value();
                else if (argument == "--start-menu") start_menu = true;
                else if (argument == "--desktop") desktop = true;
                else throw std::runtime_error("Unknown argument: " + argument);
            }
            if (extract == install || request.source.empty() || request.destination.empty())
                throw std::runtime_error("Specify exactly one of --extract-only SOURCE or --install --source SOURCE, and --destination DIR.");
            if (extract) pusu::extract_source(request.source, request.destination, report_to_console);
            else {
                request.runtime_directory = pusu::executable_directory();
                if (start_menu) request.applications_directory = pusu::platform::start_menu_programs();
                if (desktop) request.desktop_directory = pusu::platform::desktop_folder();
                pusu::install_source(request, report_to_console);
            }
            result = 0;
        }
    } catch (const std::exception& error) {
        std::cerr << "pusu-installer: " << error.what() << '\n';
        if (!console) pusu::platform::message_box("Pusu setup", error.what(), true);
        result = 1;
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
