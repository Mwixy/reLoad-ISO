// reLoad ISO - native Win32 user interface.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "common.h"
#include "guard.h"
#include "storage.h"
#include "iso.h"
#include "writer.h"
#include "boot.h"
#include "../res/resource.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <thread>
#include <gdiplus.h>

using namespace rl;
namespace G = Gdiplus;

namespace {

// ---------------------------------------------------------------- constants
enum { IDC_PART = 101, IDC_SELECT, IDC_VERIFY, IDC_BOOT, IDC_START, IDC_CLOSE, IDC_ABOUT, IDC_LOG, IDC_DRIVE, IDC_REBOOT };
enum { WM_APP_LOG = WM_APP + 1, WM_APP_STATUS, WM_APP_DONE, WM_APP_ISO };
enum class Op { None, Create, Remove, Scan, Write, Reboot };
enum class Kind { Primary, Secondary, Danger, Check, Drop };
constexpr UINT_PTR kTimerMarquee = 1;
constexpr int kW = 560, kH = 694;  // logical client size (96 dpi)

const COLORREF cBg = RGB(15, 17, 22), cCard = RGB(24, 27, 34), cBorder = RGB(40, 44, 54), cInput = RGB(17, 19, 25),
               cText = RGB(234, 236, 240), cDim = RGB(150, 156, 168), cFaint = RGB(98, 104, 116),
               cAcc1 = RGB(59, 130, 246), cAcc2 = RGB(139, 92, 246), cGreen = RGB(34, 197, 94),
               cAmber = RGB(245, 158, 11), cRed = RGB(239, 68, 68), cRaised = RGB(36, 40, 50), cRaisedHot = RGB(46, 51, 63);

struct Rc { int l, t, r, b; };
const Rc rcPartCard{16, 84, 544, 212}, rcBtnPart{420, 110, 528, 146}, rcBtnDrive{150, 168, 528, 200};
const Rc rcImgCard{16, 224, 544, 336}, rcPath{32, 254, 404, 290}, rcBtnSelect{412, 254, 528, 290};
const Rc rcOptCard{16, 348, 544, 444}, rcChkVerify{26, 376, 528, 404}, rcChkBoot{26, 406, 528, 434};
const Rc rcProg{16, 458, 544, 494};
const Rc rcLogCard{16, 506, 544, 628}, rcLog{28, 516, 534, 620};
const Rc rcBtnAbout{16, 642, 112, 678}, rcBtnReboot{120, 642, 300, 678}, rcBtnStart{320, 642, 436, 678},
    rcBtnClose{448, 642, 544, 678};

// ---------------------------------------------------------------- state
struct State {
    HINSTANCE inst{};
    HWND hwnd{}, btnPart{}, btnSelect{}, chkVerify{}, chkBoot{}, btnStart{}, btnClose{}, btnAbout{}, edLog{}, hot{};
    HWND btnDrive{}, btnReboot{};
    std::vector<SourceDrive> drives;
    int srcSel = -1;          // index into drives
    bool bootable = false;    // reLoad partition holds a UEFI loader
    bool fsOk = false;        // reLoad partition is FAT32/RELOADISO
    RlImageInfo img{};        // Rufus' analysis of the selected image
    std::wstring createVol;   // source volume of the last Create attempt
    wchar_t createLetter = 0;
    UINT dpi = 96;
    HFONT fTitle{}, fSub{}, fBody{}, fBold{}, fSmall{}, fSection{}, fBtn{}, fMono{};
    HBRUSH brCard{};
    ULONG_PTR gdiplus = 0;
    ITaskbarList3* taskbar = nullptr;
    UINT msgTaskbar = 0;

    Op op = Op::None;
    std::atomic<bool> cancel{false};
    bool closeAfter = false;

    SystemInfo sys;
    enum class Part { None, Ready, Locked, Unsupported } part = Part::None;
    std::wstring partMain, partSub;
    Record rec;

    std::wstring isoPath;
    bool isoOk = false;
    std::wstring isoInfo;
    COLORREF isoInfoColor = cDim;

    bool optVerify = true, optBoot = true;
    double prog = 0;
    bool marquee = false;
    int marqueePos = 0;
    std::wstring status = L"Ready";
    COLORREF statusColor = cDim;
};
State S;

int Sc(int v) { return MulDiv(v, (int)S.dpi, 96); }
RECT R(const Rc& r) { return {Sc(r.l), Sc(r.t), Sc(r.r), Sc(r.b)}; }
G::Color Gc(COLORREF c, BYTE a = 255) { return G::Color(a, GetRValue(c), GetGValue(c), GetBValue(c)); }
bool Busy() { return S.op != Op::None; }

// ---------------------------------------------------------------- drawing helpers
void RoundPath(G::GraphicsPath& p, G::RectF r, float rad) {
    float d = rad * 2;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p.CloseFigure();
}

G::RectF Rf(const RECT& r) { return G::RectF((float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top)); }

void FillRound(G::Graphics& g, const RECT& r, float rad, const G::Brush& b, const G::Color* border = nullptr) {
    G::GraphicsPath p;
    G::RectF f = Rf(r);
    if (border) { f.X += 0.5f; f.Y += 0.5f; f.Width -= 1; f.Height -= 1; }
    RoundPath(p, f, rad);
    g.FillPath(&b, &p);
    if (border) {
        G::Pen pen(*border, 1.0f);
        g.DrawPath(&pen, &p);
    }
}

void Card(G::Graphics& g, const RECT& r) {
    G::SolidBrush b(Gc(cCard));
    G::Color bc = Gc(cBorder);
    FillRound(g, r, (float)Sc(10), b, &bc);
}

void Txt(HDC dc, const std::wstring& s, HFONT f, COLORREF c, RECT r,
         UINT fmt = DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX) {
    SelectObject(dc, f);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), -1, &r, fmt);
}

void DrawLogo(G::Graphics& g, float x, float y, float s) {
    G::GraphicsPath bg;
    RoundPath(bg, G::RectF(x, y, s, s), s * 0.24f);
    G::LinearGradientBrush lg(G::PointF(x, y), G::PointF(x + s, y + s), Gc(cAcc1), Gc(cAcc2));
    g.FillPath(&lg, &bg);
    float m = s * 0.25f, d = s - 2 * m, cx = x + s / 2, cy = y + s / 2, rad = d / 2;
    G::Pen pen(G::Color(255, 255, 255, 255), s * 0.085f);
    pen.SetStartCap(G::LineCapRound);
    pen.SetEndCap(G::LineCapRound);
    g.DrawArc(&pen, x + m, y + m, d, d, -50.0f, 290.0f);
    double a = (-50.0 + 290.0) * 3.14159265 / 180.0;
    float ex = cx + rad * (float)cos(a), ey = cy + rad * (float)sin(a);
    float tx = -(float)sin(a), ty = (float)cos(a), nx = (float)cos(a), ny = (float)sin(a), L = s * 0.16f;
    G::PointF tri[3] = {G::PointF(ex + tx * L, ey + ty * L), G::PointF(ex + nx * L * 0.75f, ey + ny * L * 0.75f),
                        G::PointF(ex - nx * L * 0.75f, ey - ny * L * 0.75f)};
    G::SolidBrush white(G::Color(255, 255, 255, 255));
    g.FillPolygon(&white, tri, 3);
    g.FillEllipse(&white, cx - s * 0.07f, cy - s * 0.07f, s * 0.14f, s * 0.14f);
}

// ---------------------------------------------------------------- paint
void Paint(HDC hdc) {
    RECT cr;
    GetClientRect(S.hwnd, &cr);
    int w = cr.right, h = cr.bottom;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    HGDIOBJ oldFont = SelectObject(mem, S.fBody);
    SetBkMode(mem, TRANSPARENT);

    {
        G::Graphics g(mem);
        g.SetSmoothingMode(G::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(G::PixelOffsetModeHalf);
        g.Clear(Gc(cBg));
        DrawLogo(g, (float)Sc(24), (float)Sc(22), (float)Sc(34));

        Card(g, R(rcPartCard));
        Card(g, R(rcImgCard));
        Card(g, R(rcOptCard));
        Card(g, R(rcLogCard));

        // path box
        G::SolidBrush ib(Gc(cInput));
        G::Color ibc = Gc(cBorder);
        FillRound(g, R(rcPath), (float)Sc(8), ib, &ibc);

        // progress bar
        RECT pr = R(rcProg);
        G::SolidBrush track(Gc(cCard));
        G::Color tb = Gc(cBorder);
        FillRound(g, pr, (float)Sc(9), track, &tb);
        int pw = pr.right - pr.left;
        RECT fill = pr;
        bool drawFill = false;
        if (S.marquee) {
            int seg = pw / 3, pos = (S.marqueePos % (pw + seg)) - seg;
            fill.left = pr.left + std::max(0, pos);
            fill.right = pr.left + std::min(pw, pos + seg);
            drawFill = fill.right > fill.left + Sc(4);
        } else if (S.prog > 0) {
            fill.right = pr.left + std::max(Sc(18), (int)(pw * std::min(1.0, S.prog)));
            drawFill = true;
        }
        if (drawFill) {
            G::GraphicsPath clip;
            RoundPath(clip, Rf(pr), (float)Sc(9));
            g.SetClip(&clip);
            G::SolidBrush pg(Gc(cAcc1));
            G::GraphicsPath fp;
            RoundPath(fp, Rf(fill), (float)Sc(9));
            g.FillPath(&pg, &fp);
            g.ResetClip();
        }
    }

    // ---- text (GDI, ClearType)
    Txt(mem, kAppName, S.fTitle, cText, RECT{Sc(70), Sc(18), Sc(320), Sc(44)});
    Txt(mem, L"Install an OS from your own drive - no USB stick.", S.fSub, cDim, RECT{Sc(70), Sc(43), Sc(360), Sc(62)});
    Txt(mem, L"BOOT PARTITION", S.fSection, cFaint, RECT{Sc(32), Sc(92), Sc(300), Sc(108)});
    Txt(mem, S.partMain, S.fBold, cText, RECT{Sc(32), Sc(113), Sc(410), Sc(136)});
    Txt(mem, S.partSub, S.fSmall, cDim, RECT{Sc(32), Sc(138), Sc(412), Sc(160)});
    Txt(mem, S.part == State::Part::Ready ? L"Taken from" : L"Take space from", S.fBody, cDim, RECT{Sc(32), Sc(168), Sc(148), Sc(200)});

    Txt(mem, L"IMAGE", S.fSection, cFaint, RECT{Sc(32), Sc(232), Sc(300), Sc(248)});
    RECT pt = R(rcPath);
    pt.left += Sc(12);
    pt.right -= Sc(10);
    if (S.isoPath.empty()) Txt(mem, L"Drop an .iso here, or click SELECT", S.fBody, cFaint, pt);
    else Txt(mem, S.isoPath, S.fBody, cText, pt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS | DT_NOPREFIX);
    if (S.isoInfo.empty())
        Txt(mem, L"Windows 10/11 setup and UEFI Linux ISOs. Up to 8 GB; a large install.wim is split automatically.", S.fSmall, cFaint,
            RECT{Sc(32), Sc(298), Sc(528), Sc(324)});
    else
        Txt(mem, S.isoInfo, S.fSmall, S.isoInfoColor, RECT{Sc(32), Sc(298), Sc(528), Sc(324)});

    Txt(mem, L"OPTIONS", S.fSection, cFaint, RECT{Sc(32), Sc(356), Sc(300), Sc(372)});

    RECT pr = R(rcProg);
    RECT st{pr.left + Sc(14), pr.top, pr.right - Sc(54), pr.bottom};
    COLORREF sc = (S.prog > 0.02 || S.marquee) ? RGB(255, 255, 255) : S.statusColor;
    Txt(mem, S.status, S.fBody, sc, st);
    if (!S.marquee && S.prog > 0 && Busy())
        Txt(mem, Fmt(L"%d%%", (int)(S.prog * 100)), S.fBold, RGB(255, 255, 255), RECT{pr.right - Sc(60), pr.top, pr.right - Sc(14), pr.bottom},
            DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldFont);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

// ---------------------------------------------------------------- Rufus WUE options
// Rufus' "Customize Windows installation?" options (same flags as rufus.h UNATTEND_*).
enum { IDC_WUE_FIRST = 300, IDC_WUE_USER = 310, IDC_WUE_OK = 311, IDC_WUE_CANCEL = 312 };
struct WueOpt { int flag; const wchar_t* text; bool on; };
WueOpt g_wue[] = {
    {RL_WUE_BYPASS_TPM_SB_RAM, L"Remove requirement for 4GB+ RAM, Secure Boot and TPM 2.0", true},
    {RL_WUE_NO_ONLINE_ACCOUNT, L"Remove requirement for an online Microsoft account", true},
    {RL_WUE_SET_USER, L"Create a local account with username:", false},
    {RL_WUE_DUPLICATE_LOCALE, L"Set regional options to the same values as this PC's", false},
    {RL_WUE_NO_DATA_COLLECTION, L"Disable data collection (skip privacy questions)", false},
    {RL_WUE_DISABLE_BITLOCKER, L"Disable BitLocker automatic device encryption", false},
};
constexpr int kWueCount = (int)(sizeof(g_wue) / sizeof(g_wue[0]));

bool CheckOn(int id) {
    if (id == IDC_VERIFY) return S.optVerify;
    if (id == IDC_BOOT) return S.optBoot;
    if (id >= IDC_WUE_FIRST && id < IDC_WUE_FIRST + kWueCount) return g_wue[id - IDC_WUE_FIRST].on;
    return false;
}

Kind KindOf(int id) {
    if (id >= IDC_WUE_FIRST && id < IDC_WUE_FIRST + kWueCount) return Kind::Check;
    if (id == IDC_WUE_OK) return Kind::Primary;
    switch (id) {
        case IDC_START: return Kind::Primary;
        case IDC_VERIFY: case IDC_BOOT: return Kind::Check;
        case IDC_DRIVE: return Kind::Drop;
        case IDC_PART:
            return S.part == State::Part::Ready ? Kind::Danger : S.part == State::Part::None ? Kind::Primary : Kind::Secondary;
        default: return Kind::Secondary;
    }
}

void DrawButton(const DRAWITEMSTRUCT* d) {
    RECT r = d->rcItem;
    int w = r.right - r.left, h = r.bottom - r.top;
    HDC mem = CreateCompatibleDC(d->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(d->hDC, w, h);
    HGDIOBJ ob = SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);
    int id = (int)d->CtlID;
    bool onCard = id == IDC_PART || id == IDC_SELECT || id == IDC_VERIFY || id == IDC_BOOT || id == IDC_DRIVE || id >= 300;
    bool dis = d->itemState & ODS_DISABLED, down = d->itemState & ODS_SELECTED, hot = S.hot == d->hwndItem && !dis;
    bool focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    Kind k = KindOf(id);
    wchar_t text[128];
    GetWindowTextW(d->hwndItem, text, 128);
    COLORREF tc = cText;
    RECT tr{0, 0, w, h};
    {
        G::Graphics g(mem);
        g.SetSmoothingMode(G::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(G::PixelOffsetModeHalf);
        g.Clear(Gc(onCard ? cCard : cBg));
        RECT br{0, 0, w, h};
        float rad = (float)Sc(8);
        if (k == Kind::Check) {
            bool on = CheckOn(id);
            int bs = Sc(18), by = (h - bs) / 2, bx = Sc(6);
            RECT box{bx, by, bx + bs, by + bs};
            if (on) {
                G::SolidBrush cb(Gc(dis ? cFaint : cAcc1));
                FillRound(g, box, (float)Sc(5), cb);
                G::Pen pen(G::Color(255, 255, 255, 255), (float)Sc(2));
                pen.SetStartCap(G::LineCapRound);
                pen.SetEndCap(G::LineCapRound);
                pen.SetLineJoin(G::LineJoinRound);
                G::PointF pts[3] = {G::PointF(bx + bs * 0.26f, by + bs * 0.52f), G::PointF(bx + bs * 0.44f, by + bs * 0.70f),
                                    G::PointF(bx + bs * 0.76f, by + bs * 0.32f)};
                g.DrawLines(&pen, pts, 3);
            } else {
                G::SolidBrush ib(Gc(cInput));
                G::Color bc = Gc(hot ? cDim : cBorder);
                FillRound(g, box, (float)Sc(5), ib, &bc);
            }
            tr.left = bx + bs + Sc(10);
            tc = dis ? cFaint : hot ? RGB(255, 255, 255) : cText;
        } else if (k == Kind::Primary) {
            if (dis) {
                G::SolidBrush b(Gc(cRaised));
                FillRound(g, br, rad, b);
                tc = cFaint;
            } else {
                COLORREF a = down ? RGB(44, 110, 220) : hot ? RGB(84, 148, 255) : cAcc1;
                G::SolidBrush sb(Gc(a));
                FillRound(g, br, rad, sb);
                tc = RGB(255, 255, 255);
            }
        } else if (k == Kind::Drop) {
            G::SolidBrush b(Gc(cInput));
            G::Color bc = Gc(hot ? RGB(64, 70, 84) : cBorder);
            FillRound(g, br, rad, b, &bc);
            if (!dis) {  // chevron
                float cx = w - (float)Sc(18), cy = h / 2.0f, s = (float)Sc(4);
                G::Pen pen(Gc(cDim), (float)Sc(1) * 1.6f);
                pen.SetStartCap(G::LineCapRound);
                pen.SetEndCap(G::LineCapRound);
                G::PointF pts[3] = {G::PointF(cx - s, cy - s / 2), G::PointF(cx, cy + s / 2), G::PointF(cx + s, cy - s / 2)};
                g.DrawLines(&pen, pts, 3);
            }
            tr.left = Sc(12);
            tr.right = w - Sc(32);
            tc = dis ? cDim : cText;
        } else if (k == Kind::Danger) {
            G::SolidBrush b(Gc(dis ? cRaised : hot ? RGB(70, 30, 34) : RGB(52, 26, 30)));
            G::Color bc = Gc(dis ? cBorder : cRed, dis ? 255 : 150);
            FillRound(g, br, rad, b, &bc);
            tc = dis ? cFaint : RGB(255, 170, 170);
        } else {
            G::SolidBrush b(Gc(dis ? cRaised : down ? cRaised : hot ? cRaisedHot : cRaised));
            G::Color bc = Gc(hot ? RGB(64, 70, 84) : cBorder);
            FillRound(g, br, rad, b, &bc);
            tc = dis ? cFaint : cText;
        }
        if (focus && k != Kind::Check) {
            G::Color fc = Gc(cAcc1, 200);
            G::Pen fp(fc, 1.5f);
            G::GraphicsPath p;
            RoundPath(p, G::RectF(1.5f, 1.5f, w - 3.0f, h - 3.0f), rad - 1);
            g.DrawPath(&fp, &p);
        }
    }
    bool left = k == Kind::Check || k == Kind::Drop;
    UINT fmt = (left ? DT_LEFT : DT_CENTER) | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    Txt(mem, text, left ? S.fBody : S.fBtn, tc, tr, fmt);
    BitBlt(d->hDC, r.left, r.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
}

// ---------------------------------------------------------------- fonts & layout
bool FontExists(const wchar_t* face) {
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    bool found = false;
    HDC dc = GetDC(nullptr);
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int { *(bool*)p = true; return 0; },
                        (LPARAM)&found, 0);
    ReleaseDC(nullptr, dc);
    return found;
}

HFONT MakeFont(int px, int weight, const wchar_t* face) {
    return CreateFontW(-Sc(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

void CreateFonts() {
    for (HFONT f : {S.fTitle, S.fSub, S.fBody, S.fBold, S.fSmall, S.fSection, S.fBtn, S.fMono}) if (f) DeleteObject(f);
    static const wchar_t* ui = FontExists(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    static const wchar_t* disp = FontExists(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    static const wchar_t* mono = FontExists(L"Cascadia Mono") ? L"Cascadia Mono" : L"Consolas";
    S.fTitle = MakeFont(23, FW_BOLD, disp);
    S.fSub = MakeFont(13, FW_NORMAL, ui);
    S.fBody = MakeFont(14, FW_NORMAL, ui);
    S.fBold = MakeFont(14, FW_SEMIBOLD, ui);
    S.fSmall = MakeFont(12, FW_NORMAL, ui);
    S.fSection = MakeFont(11, FW_BOLD, ui);
    S.fBtn = MakeFont(13, FW_SEMIBOLD, ui);
    S.fMono = MakeFont(12, FW_NORMAL, mono);
}

void Place(HWND h, const Rc& r) {
    RECT x = R(r);
    SetWindowPos(h, nullptr, x.left, x.top, x.right - x.left, x.bottom - x.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Layout() {
    Place(S.btnPart, rcBtnPart);
    Place(S.btnSelect, rcBtnSelect);
    Place(S.chkVerify, rcChkVerify);
    Place(S.chkBoot, rcChkBoot);
    Place(S.edLog, rcLog);
    Place(S.btnAbout, rcBtnAbout);
    Place(S.btnStart, rcBtnStart);
    Place(S.btnDrive, rcBtnDrive);
    Place(S.btnReboot, rcBtnReboot);
    Place(S.btnClose, rcBtnClose);
    SendMessageW(S.edLog, WM_SETFONT, (WPARAM)S.fMono, TRUE);
}

void FitWindow(const RECT* suggested) {
    RECT r{0, 0, Sc(kW), Sc(kH)};
    DWORD style = (DWORD)GetWindowLongPtrW(S.hwnd, GWL_STYLE), ex = (DWORD)GetWindowLongPtrW(S.hwnd, GWL_EXSTYLE);
    AdjustWindowRectExForDpi(&r, style, FALSE, ex, S.dpi);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    if (suggested) {
        SetWindowPos(S.hwnd, nullptr, suggested->left, suggested->top, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(S.hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - ww) / 2;
        int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - wh) / 2;
        SetWindowPos(S.hwnd, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

// ---------------------------------------------------------------- log/status
void AppendLog(const std::wstring& s) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::wstring line = Fmt(L"%02d:%02d:%02d  ", t.wHour, t.wMinute, t.wSecond) + s;
    for (size_t i = 0; (i = line.find(L'\n', i)) != std::wstring::npos; i += 2) line.replace(i, 1, L"\r\n");
    int len = GetWindowTextLengthW(S.edLog);
    if (len > 400000) { SendMessageW(S.edLog, EM_SETSEL, 0, 200000); SendMessageW(S.edLog, EM_REPLACESEL, FALSE, (LPARAM)L""); len = GetWindowTextLengthW(S.edLog); }
    // Rufus' own log lines (written straight into this control) end with CRLF; ours don't.
    int lastLine = (int)SendMessageW(S.edLog, EM_GETLINECOUNT, 0, 0) - 1;
    bool endsWithNewline = len == 0 || (int)SendMessageW(S.edLog, EM_LINEINDEX, lastLine, 0) == len;
    line += L"\r\n";
    SendMessageW(S.edLog, EM_SETSEL, len, len);
    SendMessageW(S.edLog, EM_REPLACESEL, FALSE, (LPARAM)((endsWithNewline ? L"" : L"\r\n") + line).c_str());
    SendMessageW(S.edLog, WM_VSCROLL, SB_BOTTOM, 0);
}

void InvalidateProgress() {
    RECT r = R(rcProg);
    InvalidateRect(S.hwnd, &r, FALSE);
}

void SetStatus(double frac, const std::wstring& text, COLORREF idleColor = cDim) {
    bool m = frac < 0;
    if (m != S.marquee) {
        S.marquee = m;
        if (m) SetTimer(S.hwnd, kTimerMarquee, 16, nullptr); else KillTimer(S.hwnd, kTimerMarquee);
    }
    S.prog = m ? 0 : frac;
    S.status = text;
    S.statusColor = idleColor;
    if (S.taskbar) {
        if (!Busy()) S.taskbar->SetProgressState(S.hwnd, TBPF_NOPROGRESS);
        else if (m) S.taskbar->SetProgressState(S.hwnd, TBPF_INDETERMINATE);
        else { S.taskbar->SetProgressState(S.hwnd, TBPF_NORMAL); S.taskbar->SetProgressValue(S.hwnd, (ULONGLONG)(frac * 1000), 1000); }
    }
    InvalidateProgress();
}

// ---------------------------------------------------------------- state refresh
void RefreshSystem() { S.sys = QuerySystem(); }

std::wstring DriveText(const SourceDrive& d) {
    std::wstring name = d.windows ? L"Windows" : d.label.empty() ? L"Local Disk" : d.label;
    std::wstring s = Fmt(L"%lc:   %ls   -   %ls free", d.letter, name.c_str(), HumanSize(d.freeBytes).c_str());
    if (!d.eligible) s += L"   (" + d.why + L")";
    return s;
}

const SourceDrive* SelDrive() { return S.srcSel >= 0 && S.srcSel < (int)S.drives.size() ? &S.drives[S.srcSel] : nullptr; }

void RefreshDrives() {
    wchar_t keep = SelDrive() ? SelDrive()->letter : 0;
    S.drives = ListSourceDrives();
    S.srcSel = -1;
    for (size_t i = 0; i < S.drives.size(); ++i) if (S.drives[i].letter == keep) S.srcSel = (int)i;
    if (S.srcSel < 0) for (size_t i = 0; i < S.drives.size(); ++i) if (S.drives[i].windows && S.drives[i].eligible) S.srcSel = (int)i;
    if (S.srcSel < 0) for (size_t i = 0; i < S.drives.size(); ++i) if (S.drives[i].eligible) { S.srcSel = (int)i; break; }
    if (S.srcSel < 0) for (size_t i = 0; i < S.drives.size(); ++i) if (S.drives[i].windows) S.srcSel = (int)i;
}

void RefreshPartition() {
    Record r;
    std::wstring why;
    std::wstring btn;
    S.bootable = false;
    if (!S.sys.uefi || !S.sys.gpt) {
        S.part = State::Part::Unsupported;
        S.partMain = L"Not supported on this PC";
        S.partSub = !S.sys.uefi ? L"Windows is booted in legacy BIOS mode - reLoad ISO needs UEFI."
                                : L"The Windows disk uses MBR - reLoad ISO needs a GPT disk.";
        btn = L"Create";
    } else if (VerifyTarget(false, r, &why)) {
        S.rec = r;
        wchar_t label[64] = {}, fs[32] = {};
        bool fsOk = GetVolumeInformationW(r.volPath.c_str(), label, 64, nullptr, nullptr, nullptr, fs, 32) &&
                    !_wcsicmp(label, kLabel) && !_wcsicmp(fs, L"FAT32");
        S.part = State::Part::Ready;
        S.fsOk = fsOk;
        S.bootable = fsOk && GetFileAttributesW((r.volPath + L"EFI\\BOOT\\BOOTX64.EFI").c_str()) != INVALID_FILE_ATTRIBUTES;
        S.partMain = Fmt(L"Ready  -  %ls %ls partition", HumanSize(r.length).c_str(), fsOk ? L"FAT32" : L"(unformatted)");
        S.partSub = !fsOk ? Fmt(L"Disk %lu  -  not formatted yet; START will format it", r.disk)
                          : Fmt(L"Disk %lu  -  label %ls  -  %ls", r.disk, kLabel, S.bootable ? L"image written, ready to boot" : L"no image yet");
        btn = L"Remove";
    } else if (LoadRecord(r)) {
        S.part = State::Part::Locked;
        S.partMain = L"Locked  -  partition changed outside reLoad ISO";
        S.partSub = why;
        btn = L"Forget";
    } else {
        S.part = State::Part::None;
        S.partMain = L"No reLoad partition yet";
        const SourceDrive* d = SelDrive();
        if (!d) S.partSub = L"No fixed NTFS drive found to take space from.";
        else if (!d->eligible) S.partSub = Fmt(L"%lc: can't be used: %ls.", d->letter, d->why.c_str());
        else S.partSub = Fmt(L"Takes exactly 8 GB from %lc:. Nothing else is touched.", d->letter);
        btn = L"Create";
    }
    // Drive selector text
    std::wstring dt = L"No drive available";
    if (S.part == State::Part::Ready || S.part == State::Part::Locked) {
        dt = Fmt(L"Disk %lu", r.disk);
        for (auto& d : S.drives)
            if (d.disk == r.disk && d.offset == r.srcOffset) dt = Fmt(L"%lc:   %ls", d.letter, d.windows ? L"Windows" : d.label.empty() ? L"Local Disk" : d.label.c_str());
    } else if (SelDrive()) {
        dt = DriveText(*SelDrive());
    }
    SetWindowTextW(S.btnDrive, dt.c_str());
    InvalidateRect(S.btnDrive, nullptr, FALSE);
    SetWindowTextW(S.btnPart, btn.c_str());
    InvalidateRect(S.hwnd, nullptr, FALSE);
    InvalidateRect(S.btnPart, nullptr, FALSE);
}

void UpdateControls() {
    bool busy = Busy();
    bool noSrc = S.part == State::Part::None && !(SelDrive() && SelDrive()->eligible);
    EnableWindow(S.btnPart, !busy && S.part != State::Part::Unsupported && !noSrc);
    EnableWindow(S.btnDrive, !busy && S.part == State::Part::None && !S.drives.empty());
    EnableWindow(S.btnReboot, !busy && S.part == State::Part::Ready && S.bootable);
    EnableWindow(S.btnSelect, !busy);
    EnableWindow(S.chkVerify, !busy);
    EnableWindow(S.chkBoot, !busy);
    EnableWindow(S.btnAbout, !busy);
    EnableWindow(S.btnStart, !busy && S.part == State::Part::Ready && S.isoOk);
    bool cancellable = S.op == Op::Write || S.op == Op::Scan;
    SetWindowTextW(S.btnClose, busy ? L"Cancel" : L"Close");
    EnableWindow(S.btnClose, !busy || cancellable);
    for (HWND h : {S.btnPart, S.btnSelect, S.chkVerify, S.chkBoot, S.btnAbout, S.btnStart, S.btnClose, S.btnDrive, S.btnReboot})
        InvalidateRect(h, nullptr, FALSE);
}

// ---------------------------------------------------------------- dialogs
int Ask(const wchar_t* title, const wchar_t* main, const std::wstring& content, const wchar_t* yes, bool warn = true) {
    TASKDIALOG_BUTTON b[] = {{IDOK, yes}, {IDCANCEL, L"Cancel"}};
    TASKDIALOGCONFIG c{};
    c.cbSize = sizeof(c);
    c.hwndParent = S.hwnd;
    c.hInstance = S.inst;
    c.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    c.pszWindowTitle = title;
    c.pszMainIcon = warn ? TD_WARNING_ICON : TD_INFORMATION_ICON;
    c.pszMainInstruction = main;
    c.pszContent = content.c_str();
    c.cButtons = 2;
    c.pButtons = b;
    c.nDefaultButton = IDCANCEL;
    int r = IDCANCEL;
    TaskDialogIndirect(&c, &r, nullptr, nullptr);
    return r;
}

void Info(const wchar_t* main, const std::wstring& content, PCWSTR icon) {
    TASKDIALOGCONFIG c{};
    c.cbSize = sizeof(c);
    c.hwndParent = S.hwnd;
    c.hInstance = S.inst;
    c.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    c.pszWindowTitle = kAppName;
    c.pszMainIcon = icon;
    c.pszMainInstruction = main;
    c.pszContent = content.c_str();
    c.dwCommonButtons = TDCBF_OK_BUTTON;
    TaskDialogIndirect(&c, nullptr, nullptr, nullptr);
}

// ---------------------------------------------------------------- background ops
Progress MakeProgress() {
    Progress p;
    HWND h = S.hwnd;
    p.onLog = [h](const std::wstring& s) { PostMessageW(h, WM_APP_LOG, 0, (LPARAM) new std::wstring(s)); };
    p.onStatus = [h](double f, const std::wstring& s) {
        PostMessageW(h, WM_APP_STATUS, (WPARAM)(f < 0 ? -1 : (LONG_PTR)(f * 10000)), (LPARAM) new std::wstring(s));
    };
    p.cancel = &S.cancel;
    return p;
}

struct DoneMsg { bool ok; std::wstring err, warn; };

void Start(Op op, std::function<bool(const Progress&, std::wstring*, std::wstring*)> fn) {
    S.op = op;
    S.cancel = false;
    UpdateControls();
    SetStatus(-1, L"Working...");
    Progress p = MakeProgress();
    HWND h = S.hwnd;
    std::thread([p, fn, h]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
        auto* d = new DoneMsg{};
        d->ok = fn(p, &d->err, &d->warn);
        SetThreadExecutionState(ES_CONTINUOUS);
        CoUninitialize();
        PostMessageW(h, WM_APP_DONE, 0, (LPARAM)d);
    }).detach();
}

struct ScanResult { RlImageInfo info; std::wstring err; };

void SelectIso(const std::wstring& path) {
    if (Busy()) return;
    std::wstring ext = Lower(path.size() > 4 ? path.substr(path.size() - 4) : L"");
    if (ext != L".iso") { Info(L"That is not an ISO file", L"Please choose a .iso disk image.", TD_WARNING_ICON); return; }
    S.isoPath = path;
    S.isoOk = false;
    S.isoInfo = L"Reading image...";
    S.isoInfoColor = cDim;
    InvalidateRect(S.hwnd, nullptr, FALSE);
    AppendLog(L"Selected " + path);
    auto* res = new ScanResult();
    HWND h = S.hwnd;
    Start(Op::Scan, [path, res, h](const Progress& p, std::wstring* err, std::wstring*) {
        bool ok = RufusScan(path, res->info, p, err);
        res->err = *err;
        PostMessageW(h, WM_APP_ISO, ok, (LPARAM)res);
        return ok;
    });
}

std::wstring U8(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, 0);
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

void OnIsoScanned(bool ok, void* p) {
    auto* res = (ScanResult*)p;
    const RlImageInfo& s = res->info;
    S.img = s;
    if (!ok) {
        S.isoOk = false;
        S.isoInfo = res->err.empty() ? L"Rufus could not read this image." : res->err;
        S.isoInfoColor = cRed;
    } else {
        std::wstring bits = U8(s.kind);
        if (s.label[0]) bits += L"  -  " + U8(s.label);
        bits += L"  -  " + HumanSize(s.image_size);
        if (!s.efi_x64) {
            S.isoOk = false;
            S.isoInfo = bits + L"  -  no x64 UEFI boot loader, cannot boot";
            S.isoInfoColor = cRed;
        } else if (s.big_file_unsupported) {
            S.isoOk = false;
            S.isoInfo = bits + L"  -  has a file over 4 GB Rufus can't split for FAT32";
            S.isoInfoColor = cRed;
        } else if (s.image_size + 64 * kMiB > kPartSize) {
            S.isoOk = false;
            S.isoInfo = bits + L"  -  too large for 8 GB";
            S.isoInfoColor = cRed;
        } else if (s.sb_revoked && S.sys.secureBoot) {
            S.isoOk = true;
            S.isoInfo = bits + L"  -  revoked boot loader: turn Secure Boot off to boot it";
            S.isoInfoColor = cAmber;
        } else {
            S.isoOk = true;
            S.isoInfo = bits + L"  -  UEFI ready" + (s.wim_split ? L"  -  install.wim will be split" : L"") +
                        (s.windows ? L"  -  Windows options available" : L"");
            S.isoInfoColor = cGreen;
        }
    }
    delete res;
    InvalidateRect(S.hwnd, nullptr, FALSE);
}

void OnPartButton() {
    if (S.part == State::Part::None) {
        const SourceDrive* d = SelDrive();
        if (!d || !d->eligible) return;
        wchar_t L = d->letter;
        std::wstring c = Fmt(
            L"reLoad ISO will shrink %lc: by exactly 8 GB and create a new 8 GB FAT32 partition (RELOADISO) in that space.\n\n"
            L"Your files on %lc: stay where they are; Windows' own shrink function is used. No other partition is touched. "
            L"You can remove it later and the space goes back to %lc:.\n\n"
            L"If BitLocker is on, make sure you have your recovery key. Backups are always a good idea.",
            L, L, L);
        if (Ask(kAppName, Fmt(L"Take 8 GB from %lc:?", L).c_str(), c, L"Create partition") != IDOK) return;
        AppendLog(Fmt(L"Creating the reLoad partition from %lc:...", L));
        std::wstring vol = d->volPath;
        S.createVol = vol;
        S.createLetter = L;
        Start(Op::Create, [vol](const Progress& p, std::wstring* e, std::wstring* w) {
            bool usn = false;
            bool ok = CreateReloadPartition(vol, p, e, &usn);
            if (usn) *w = L"#USN";
            return ok;
        });
    } else if (S.part == State::Part::Ready) {
        // Where did the 8 GB come from, and is that drive still directly in front of the reLoad partition?
        std::wstring dest = L"the drive it was taken from";
        bool adjacent = false;
        for (auto& d : S.drives) {
            if (d.disk != S.rec.disk || d.offset != S.rec.srcOffset) continue;
            dest = Fmt(L"%lc:", d.letter);
            VolumeId sv;
            if (QueryVolumeId(d.volPath, sv, nullptr))
                adjacent = ((sv.offset + sv.length + kMiB - 1) & ~(kMiB - 1)) == S.rec.offset;
        }
        std::wstring space = adjacent
            ? L"the space given back to " + dest + L"."
            : L"the 8 GB left as unallocated space. It can't be merged back into " + dest +
                  L" automatically, because another partition now sits between them (for example one an OS installer created). "
                  L"No other partition is touched.";
        std::wstring c = L"The 8 GB reLoad partition and everything on it will be deleted, its boot entry removed, and " + space +
                         L"\n\nDo not do this while you are still installing an OS from it.";
        if (Ask(kAppName, L"Remove the reLoad partition?", c, L"Remove partition") != IDOK) return;
        AppendLog(L"Removing the reLoad partition...");
        Start(Op::Remove, [](const Progress& p, std::wstring* e, std::wstring*) { return RemoveReloadPartition(p, e); });
    } else if (S.part == State::Part::Locked) {
        std::wstring c = L"The registered partition no longer matches what reLoad ISO created, so the app has locked itself and will not write to it.\n\n"
                         L"\"Forget\" only removes reLoad ISO's record. It does NOT touch any disk. You can then delete the old partition yourself in Disk Management and create a new one here.";
        if (Ask(kAppName, L"Forget the old partition record?", c, L"Forget record", false) != IDOK) return;
        ClearRecord();
        AppendLog(L"Partition record cleared. No disk was modified.");
        RefreshSystem();
        RefreshPartition();
        UpdateControls();
    }
}

void OnDriveMenu() {
    if (Busy() || S.part != State::Part::None) return;
    RefreshDrives();
    HMENU m = CreatePopupMenu();
    for (size_t i = 0; i < S.drives.size(); ++i)
        AppendMenuW(m, MF_STRING | (S.drives[i].eligible ? 0 : MF_GRAYED) | ((int)i == S.srcSel ? MF_CHECKED : 0), 1000 + i,
                    DriveText(S.drives[i]).c_str());
    RECT r;
    GetWindowRect(S.btnDrive, &r);
    TPMPARAMS tp{sizeof(tp), r};
    int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_VERTICAL, r.left, r.bottom + Sc(2), S.hwnd, &tp);
    DestroyMenu(m);
    if (cmd >= 1000 && cmd < 1000 + (int)S.drives.size()) S.srcSel = cmd - 1000;
    RefreshPartition();
    UpdateControls();
}

void OnReboot() {
    if (Busy() || S.part != State::Part::Ready || !S.bootable) return;
    if (Ask(kAppName, L"Restart into the reLoad partition now?",
            L"Your PC will restart and boot the image on the RELOADISO partition once. The next normal restart goes back to Windows.\n\n"
            L"Save your work first - open apps will be closed.",
            L"Restart now") != IDOK)
        return;
    AppendLog(L"Setting one-time boot to the reLoad partition...");
    Start(Op::Reboot, [](const Progress& p, std::wstring* e, std::wstring*) {
        Record r;
        std::wstring why;
        if (!VerifyTarget(true, r, &why)) { *e = L"Safety check failed: " + why; return false; }
        if (GetFileAttributesW((r.volPath + L"EFI\\BOOT\\BOOTX64.EFI").c_str()) == INVALID_FILE_ATTRIBUTES) {
            *e = L"The reLoad partition has no UEFI boot loader. Write an ISO first.";
            return false;
        }
        return CreateBootEntry(r, p, e);
    });
}

bool WueDialog(int& flags, std::string& user);

void OnStart() {
    if (S.part != State::Part::Ready || !S.isoOk) return;
    int wue = 0;
    std::string user;
    if (S.img.windows && !WueDialog(wue, user)) return;
    std::wstring c = L"Everything currently on the 8 GB reLoad partition will be erased and replaced with:\n" + S.isoPath +
                     L"\n\nThe Rufus engine extracts the image (with its boot-config patching and WIM splitting). "
                     L"Nothing outside the reLoad partition is written.";
    if (wue) c += L"\n\nRufus Windows customization will be applied.";
    if (S.optBoot) c += L"\n\nAfterwards, your PC will boot this image once on the next restart. Windows stays the default.";
    if (Ask(kAppName, L"Write the image to the reLoad partition?", c, L"Write") != IDOK) return;
    WriteJob j{S.isoPath, S.optVerify, S.optBoot, wue, user};
    AppendLog(L"Starting write...");
    Start(Op::Write, [j](const Progress& p, std::wstring* e, std::wstring* w) { return RunWrite(j, p, e, w); });
}

void OnDone(DoneMsg* d) {
    Op op = S.op;
    S.op = Op::None;
    if (d->ok) {
        if (op != Op::Scan) AppendLog(L"Done.");
        SetStatus(op == Op::Write ? 1.0 : 0, op == Op::Write ? L"Done - ready to boot" : L"Ready", op == Op::Write ? cGreen : cDim);
        if (S.taskbar) S.taskbar->SetProgressState(S.hwnd, TBPF_NOPROGRESS);
    } else {
        bool cancelled = d->err == L"Cancelled.";
        AppendLog((cancelled ? L"Cancelled." : L"ERROR: " + d->err));
        SetStatus(0, cancelled ? L"Cancelled" : L"Failed - see log", cancelled ? cDim : cRed);
        if (S.taskbar) { S.taskbar->SetProgressState(S.hwnd, TBPF_ERROR); S.taskbar->SetProgressValue(S.hwnd, 1, 1); }
    }
    if (op == Op::Create || op == Op::Remove) { RefreshSystem(); RefreshDrives(); }
    RefreshPartition();
    UpdateControls();
    if (S.closeAfter) { DestroyWindow(S.hwnd); delete d; return; }
    if (op == Op::Reboot) {
        std::wstring err;
        if (!d->ok) Info(L"Could not set the boot entry", d->err, TD_ERROR_ICON);
        else if (!RestartNow(&err)) Info(L"Could not restart", err, TD_ERROR_ICON);
        else AppendLog(L"Restarting...");
        delete d;
        return;
    }

    if (!d->ok && op == Op::Create && d->warn == L"#USN" && S.createLetter) {
        wchar_t L = S.createLetter;
        std::wstring vol = S.createVol;
        std::wstring c = Fmt(
            L"%ls\n\n"
            L"reLoad ISO can fix this by running:\n\n"
            L"    fsutil usn deletejournal /d %lc:\n\n"
            L"What this does:\n"
            L"- Deletes the NTFS change journal on %lc: - a log of which files changed recently. Your files are NOT deleted.\n"
            L"- Windows creates a new, empty journal automatically when it needs one.\n"
            L"- Windows Search, backup, sync or antivirus tools may re-scan %lc: once, which can take a while.\n\n"
            L"After that, reLoad ISO tries to create the partition again.",
            d->err.c_str(), L, L, L);
        delete d;
        if (Ask(kAppName, Fmt(L"Run fsutil to clear the change journal on %lc:?", L).c_str(), c, L"Run fsutil and retry") != IDOK) return;
        AppendLog(Fmt(L"Clearing the change journal on %lc: and retrying...", L));
        Start(Op::Create, [vol, L](const Progress& p, std::wstring* e, std::wstring*) {
            if (!DeleteUsnJournal(L, p, e)) return false;
            return CreateReloadPartition(vol, p, e);  // no second offer if it's still blocked
        });
        return;
    }
    if (!d->ok && op != Op::Scan && d->err != L"Cancelled.") {
        MessageBeep(MB_ICONERROR);
        Info(op == Op::Create ? L"Could not create the partition" : op == Op::Remove ? L"Could not remove the partition" : L"Write failed",
             d->err, TD_ERROR_ICON);
    } else if (d->ok && op == Op::Create) {
        Info(L"reLoad partition created", L"The 8 GB FAT32 partition is ready. Now select an ISO and press START.", TD_INFORMATION_ICON);
    } else if (d->ok && op == Op::Write) {
        MessageBeep(MB_OK);
        if (!d->warn.empty()) {
            Info(L"Image written", d->warn, TD_WARNING_ICON);
        } else if (S.optBoot) {
            TASKDIALOG_BUTTON b[] = {{IDYES, L"Restart now"}, {IDNO, L"Later"}};
            TASKDIALOGCONFIG c{};
            c.cbSize = sizeof(c);
            c.hwndParent = S.hwnd;
            c.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
            c.pszWindowTitle = kAppName;
            c.pszMainIcon = TD_INFORMATION_ICON;
            c.pszMainInstruction = L"Ready to boot";
            c.pszContent = L"The image is on the reLoad partition and your PC will boot it once on the next restart.\n\n"
                           L"Installing Windows? When asked where to install, do NOT delete or format the RELOADISO partition.";
            c.cButtons = 2;
            c.pButtons = b;
            c.nDefaultButton = IDNO;
            int r = IDNO;
            TaskDialogIndirect(&c, &r, nullptr, nullptr);
            std::wstring err;
            if (r == IDYES && !RestartNow(&err)) Info(L"Could not restart", err, TD_ERROR_ICON);
        } else {
            Info(L"Image written", L"Pick \"reLoad ISO\" or the RELOADISO partition from your PC's boot menu (usually F12, F8, F11 or Esc at power-on).",
                 TD_INFORMATION_ICON);
        }
    }
    delete d;
}

void BrowseIso() {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void**)&dlg))) return;
    COMDLG_FILTERSPEC f[] = {{L"Disk images (*.iso)", L"*.iso"}};
    dlg->SetFileTypes(1, f);
    dlg->SetTitle(L"Select an ISO image");
    DWORD o = 0;
    dlg->GetOptions(&o);
    dlg->SetOptions(o | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    if (SUCCEEDED(dlg->Show(S.hwnd))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(dlg->GetResult(&it))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                SelectIso(p);
                CoTaskMemFree(p);
            }
            it->Release();
        }
    }
    dlg->Release();
}

void About() {
    std::wstring c = Fmt(L"Version %ls\n\n"
                         L"Writes a bootable ISO to a dedicated 8 GB partition on your own drive, so you can install an OS without a USB stick.\n\n"
                         L"Safety: reLoad ISO only ever formats, writes or deletes the one 8 GB partition it created itself. "
                         L"Before every action it re-checks the partition's GPT GUID, disk, offset, size and type at the driver level.\n\n"
                         L"Powered by the Rufus engine (Rufus 4.17, (c) Pete Batard, https://github.com/pbatard/rufus): "
                         L"libcdio ISO/UDF extraction, GRUB/Syslinux config patching, wimlib WIM splitting, Secure Boot revocation "
                         L"checks and Windows User Experience customization. Rufus' whole-disk formatting code is not included.\n\n"
                         L"Free software under the GNU GPL v3.",
                         kVersion);
    Info(L"reLoad ISO", c, TD_INFORMATION_ICON);
}

// ---------------------------------------------------------------- subclass for hover
LRESULT CALLBACK BtnProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (m) {
        case WM_MOUSEMOVE:
            if (S.hot != h) {
                HWND old = S.hot;
                S.hot = h;
                if (old) InvalidateRect(old, nullptr, FALSE);
                InvalidateRect(h, nullptr, FALSE);
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
            }
            break;
        case WM_MOUSELEAVE:
            if (S.hot == h) { S.hot = nullptr; InvalidateRect(h, nullptr, FALSE); }
            break;
        case WM_SETCURSOR:
            if (IsWindowEnabled(h)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
            break;
        case WM_ERASEBKGND: return 1;
    }
    return DefSubclassProc(h, m, w, l);
}

HWND MakeButton(int id, const wchar_t* text, HWND parent = nullptr) {
    HWND h = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 10, 10,
                             parent ? parent : S.hwnd, (HMENU)(INT_PTR)id, S.inst, nullptr);
    SetWindowSubclass(h, BtnProc, 1, 0);
    return h;
}

// ---------------------------------------------------------------- Windows options dialog
// reLoad ISO's take on Rufus' "Customize Windows installation?" dialog (same options/flags).
struct WueDlg { int result = -1; HWND user = nullptr; HBRUSH brInput = nullptr; std::wstring userText; };
WueDlg g_wd;
constexpr int kWueW = 540, kWueRow0 = 96, kWueRowH = 32;
constexpr int kWueH = kWueRow0 + kWueCount * kWueRowH + 70;

LRESULT CALLBACK WueProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT cr;
            GetClientRect(h, &cr);
            HBRUSH b = CreateSolidBrush(cCard);
            FillRect(dc, &cr, b);
            DeleteObject(b);
            SetBkMode(dc, TRANSPARENT);
            Txt(dc, L"Customize Windows installation?", S.fBold, cText, RECT{Sc(24), Sc(18), Sc(kWueW - 24), Sc(42)});
            Txt(dc, L"Rufus' Windows User Experience options. They change only the Windows setup files on the reLoad partition.",
                S.fSmall, cDim, RECT{Sc(24), Sc(46), Sc(kWueW - 24), Sc(84)}, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC:  // disabled edit
            SetTextColor((HDC)w, m == WM_CTLCOLOREDIT ? cText : cFaint);
            SetBkColor((HDC)w, cInput);
            return (LRESULT)g_wd.brInput;
        case WM_DRAWITEM: DrawButton((const DRAWITEMSTRUCT*)l); return TRUE;
        case WM_COMMAND: {
            int id = LOWORD(w), code = HIWORD(w);
            if (id >= IDC_WUE_FIRST && id < IDC_WUE_FIRST + kWueCount && (code == BN_CLICKED || code == BN_DOUBLECLICKED)) {
                g_wue[id - IDC_WUE_FIRST].on = !g_wue[id - IDC_WUE_FIRST].on;
                InvalidateRect((HWND)l, nullptr, FALSE);
                if (g_wue[id - IDC_WUE_FIRST].flag == RL_WUE_SET_USER) {
                    EnableWindow(g_wd.user, g_wue[id - IDC_WUE_FIRST].on);
                    if (g_wue[id - IDC_WUE_FIRST].on) SetFocus(g_wd.user);
                }
            } else if (id == IDC_WUE_OK || id == IDOK) {
                wchar_t buf[128] = {};
                GetWindowTextW(g_wd.user, buf, 128);
                g_wd.userText = Trim(buf);
                bool needUser = false;
                for (auto& o : g_wue) if (o.flag == RL_WUE_SET_USER && o.on) needUser = true;
                if (needUser && g_wd.userText.empty()) { MessageBeep(MB_ICONWARNING); SetFocus(g_wd.user); return 0; }
                g_wd.result = 1;
            } else if (id == IDC_WUE_CANCEL || id == IDCANCEL) {
                g_wd.result = 0;
            }
            return 0;
        }
        case WM_CLOSE: g_wd.result = 0; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// Returns false if the user cancelled. Fills Rufus WUE flags and the local user name.
bool WueDialog(int& flags, std::string& user) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = WueProc;
        wc.hInstance = S.inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"reLoadISO.Wue";
        RegisterClassExW(&wc);
        registered = true;
    }
    // The TPM/Secure Boot/RAM bypass only matters for Windows 11 images.
    bool win11 = S.img.win_major == 0 || S.img.win_major >= 11 || S.img.win_build >= 22000;
    RECT r{0, 0, Sc(kWueW), Sc(kWueH)};
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    AdjustWindowRectExForDpi(&r, style, FALSE, WS_EX_DLGMODALFRAME, S.dpi);
    RECT mr;
    GetWindowRect(S.hwnd, &mr);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"reLoadISO.Wue", L"Windows setup options", style,
                               mr.left + ((mr.right - mr.left) - ww) / 2, mr.top + ((mr.bottom - mr.top) - wh) / 2, ww, wh,
                               S.hwnd, nullptr, S.inst, nullptr);
    if (!dlg) return true;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(dlg, 20, &dark, sizeof(dark));
    COLORREF cap = cCard;
    DwmSetWindowAttribute(dlg, 35, &cap, sizeof(cap));
    g_wd = WueDlg{};
    g_wd.brInput = CreateSolidBrush(cInput);
    for (int i = 0; i < kWueCount; ++i) {
        if (g_wue[i].flag == RL_WUE_BYPASS_TPM_SB_RAM && !win11) g_wue[i].on = false;
        HWND b = MakeButton(IDC_WUE_FIRST + i, g_wue[i].text, dlg);
        int y = kWueRow0 + i * kWueRowH;
        int right = g_wue[i].flag == RL_WUE_SET_USER ? 340 : kWueW - 20;
        SetWindowPos(b, nullptr, Sc(16), Sc(y), Sc(right - 16), Sc(28), SWP_NOZORDER);
        if (g_wue[i].flag == RL_WUE_BYPASS_TPM_SB_RAM && !win11) EnableWindow(b, FALSE);
        if (g_wue[i].flag == RL_WUE_SET_USER) {
            g_wd.user = CreateWindowExW(0, L"EDIT", g_wd.userText.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | WS_BORDER,
                                        Sc(346), Sc(y + 2), Sc(kWueW - 24 - 346), Sc(24), dlg, (HMENU)(INT_PTR)IDC_WUE_USER, S.inst, nullptr);
            SendMessageW(g_wd.user, WM_SETFONT, (WPARAM)S.fBody, TRUE);
            SendMessageW(g_wd.user, EM_LIMITTEXT, 20, 0);   // Windows local account names: max 20 chars
            SetWindowTheme(g_wd.user, L"DarkMode_CFD", nullptr);
            EnableWindow(g_wd.user, g_wue[i].on);
        }
    }
    int by = kWueRow0 + kWueCount * kWueRowH + 18;
    HWND ok = MakeButton(IDC_WUE_OK, L"OK", dlg), cancel = MakeButton(IDC_WUE_CANCEL, L"Cancel", dlg);
    SetWindowPos(ok, nullptr, Sc(kWueW - 24 - 96 - 8 - 96), Sc(by), Sc(96), Sc(36), SWP_NOZORDER);
    SetWindowPos(cancel, nullptr, Sc(kWueW - 24 - 96), Sc(by), Sc(96), Sc(36), SWP_NOZORDER);

    EnableWindow(S.hwnd, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(ok);
    MSG msg;
    while (g_wd.result < 0 && GetMessageW(&msg, nullptr, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { g_wd.result = 0; break; }
        if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    if (msg.message == WM_QUIT) PostQuitMessage((int)msg.wParam);
    EnableWindow(S.hwnd, TRUE);
    DestroyWindow(dlg);
    DeleteObject(g_wd.brInput);
    SetForegroundWindow(S.hwnd);
    if (g_wd.result != 1) return false;
    flags = 0;
    for (auto& o : g_wue) if (o.on) flags |= o.flag;
    user.clear();
    if (flags & RL_WUE_SET_USER) {
        int n = WideCharToMultiByte(CP_UTF8, 0, g_wd.userText.c_str(), -1, nullptr, 0, nullptr, nullptr);
        user.resize(n > 0 ? n - 1 : 0);
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, g_wd.userText.c_str(), -1, &user[0], n, nullptr, nullptr);
    }
    return true;
}

// ---------------------------------------------------------------- window proc
LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (S.msgTaskbar && m == S.msgTaskbar) {
        if (!S.taskbar) CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskbarList3, (void**)&S.taskbar);
        if (S.taskbar) S.taskbar->HrInit();
        return 0;
    }
    switch (m) {
        case WM_CREATE: {
            S.hwnd = h;
            S.dpi = GetDpiForWindow(h);
            BOOL dark = TRUE;
            DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
            COLORREF cap = cBg;
            DwmSetWindowAttribute(h, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof(cap));
            CreateFonts();
            S.brCard = CreateSolidBrush(cCard);
            S.btnPart = MakeButton(IDC_PART, L"Create");
            S.btnSelect = MakeButton(IDC_SELECT, L"SELECT");
            S.chkVerify = MakeButton(IDC_VERIFY, L"Verify every byte after writing (slower, safer)");
            S.chkBoot = MakeButton(IDC_BOOT, L"Boot reLoad ISO on the next restart (one time, Windows stays default)");
            S.btnAbout = MakeButton(IDC_ABOUT, L"About");
            S.btnDrive = MakeButton(IDC_DRIVE, L"");
            S.btnReboot = MakeButton(IDC_REBOOT, L"Restart into ISO");
            S.btnStart = MakeButton(IDC_START, L"START");
            S.btnClose = MakeButton(IDC_CLOSE, L"Close");
            S.edLog = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                      0, 0, 10, 10, h, (HMENU)(INT_PTR)IDC_LOG, S.inst, nullptr);
            SetWindowTheme(S.edLog, L"DarkMode_Explorer", nullptr);
            SendMessageW(S.edLog, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
            Layout();
            DragAcceptFiles(h, TRUE);
            ChangeWindowMessageFilterEx(h, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
            ChangeWindowMessageFilterEx(h, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
            ChangeWindowMessageFilterEx(h, 0x0049 /*WM_COPYGLOBALDATA*/, MSGFLT_ALLOW, nullptr);
            S.msgTaskbar = RegisterWindowMessageW(L"TaskbarButtonCreated");
            ChangeWindowMessageFilterEx(h, S.msgTaskbar, MSGFLT_ALLOW, nullptr);
            RefreshSystem();
            RefreshDrives();
            RefreshPartition();
            UpdateControls();
            if (!InitRufusEngine(S.inst, S.edLog)) AppendLog(L"WARNING: Rufus engine message table failed to load.");
            AppendLog(Fmt(L"reLoad ISO %ls  -  firmware %ls, Secure Boot %ls, Windows disk %ls.", kVersion, S.sys.uefi ? L"UEFI" : L"BIOS",
                          S.sys.secureBoot ? L"on" : L"off", S.sys.gpt ? L"GPT" : L"MBR"));
            if (S.part == State::Part::Ready) AppendLog(L"reLoad partition found and verified.");
            else if (S.part == State::Part::Locked) AppendLog(L"Locked: " + S.partSub);
            return 0;
        }
        case WM_DPICHANGED: {
            S.dpi = HIWORD(w);
            CreateFonts();
            Layout();
            FitWindow((RECT*)l);
            InvalidateRect(h, nullptr, TRUE);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            Paint(dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
            if ((HWND)l == S.edLog) {
                SetTextColor((HDC)w, cDim);
                SetBkColor((HDC)w, cCard);
                return (LRESULT)S.brCard;
            }
            break;
        case WM_DRAWITEM: DrawButton((const DRAWITEMSTRUCT*)l); return TRUE;
        case WM_TIMER:
            if (w == kTimerMarquee) { S.marqueePos += Sc(6); InvalidateProgress(); }
            return 0;
        case WM_SETCURSOR: {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            RECT pr = R(rcPath);
            if ((HWND)w == h && !Busy() && PtInRect(&pr, pt)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
            break;
        }
        case WM_LBUTTONUP: {
            POINT pt{(short)LOWORD(l), (short)HIWORD(l)};
            RECT pr = R(rcPath);
            if (!Busy() && PtInRect(&pr, pt)) BrowseIso();
            return 0;
        }
        case WM_DROPFILES: {
            HDROP d = (HDROP)w;
            wchar_t p[MAX_PATH * 4];
            if (DragQueryFileW(d, 0, p, MAX_PATH * 4)) SelectIso(p);
            DragFinish(d);
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(w), code = HIWORD(w);
            if (code != BN_CLICKED && code != BN_DOUBLECLICKED) break;
            switch (id) {
                case IDC_PART: OnPartButton(); break;
                case IDC_SELECT: BrowseIso(); break;
                case IDC_VERIFY: S.optVerify = !S.optVerify; InvalidateRect(S.chkVerify, nullptr, FALSE); break;
                case IDC_BOOT: S.optBoot = !S.optBoot; InvalidateRect(S.chkBoot, nullptr, FALSE); break;
                case IDC_START: OnStart(); break;
                case IDC_ABOUT: About(); break;
                case IDC_DRIVE: OnDriveMenu(); break;
                case IDC_REBOOT: OnReboot(); break;
                case IDC_CLOSE:
                    if (Busy()) {
                        if (S.op == Op::Write || S.op == Op::Scan) {
                            S.cancel = true;
                            SetStatus(-1, L"Cancelling...");
                            AppendLog(L"Cancel requested...");
                        }
                    } else {
                        PostMessageW(h, WM_CLOSE, 0, 0);
                    }
                    break;
            }
            return 0;
        }
        case WM_APP_LOG: {
            auto* s = (std::wstring*)l;
            AppendLog(*s);
            delete s;
            return 0;
        }
        case WM_APP_STATUS: {
            auto* s = (std::wstring*)l;
            LONG_PTR v = (LONG_PTR)w;
            if (!(S.cancel && S.op == Op::Write)) SetStatus(v < 0 ? -1 : v / 10000.0, *s);
            delete s;
            return 0;
        }
        case WM_APP_ISO: OnIsoScanned(w != 0, (void*)l); return 0;
#ifdef RL_UI_PREVIEW
        case WM_APP + 50: { int f; std::string u; WueDialog(f, u); return 0; }
#endif
        case WM_APP_DONE: OnDone((DoneMsg*)l); return 0;
        case WM_CLOSE:
            if (Busy()) {
                if (S.op == Op::Create || S.op == Op::Remove) {
                    Info(L"Please wait", L"A partition change is in progress. Closing now could leave your disk in an unfinished state.", TD_WARNING_ICON);
                    return 0;
                }
                if (Ask(kAppName, L"Cancel and close?", L"The current write will be stopped. The reLoad partition will be left incomplete until you write again.",
                        L"Cancel and close") != IDOK)
                    return 0;
                S.closeAfter = true;
                S.cancel = true;
                return 0;
            }
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            if (S.taskbar) { S.taskbar->Release(); S.taskbar = nullptr; }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

bool IsElevated() {
    HANDLE t;
    TOKEN_ELEVATION e{};
    DWORD sz;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    bool r = GetTokenInformation(t, TokenElevation, &e, sizeof(e), &sz) && e.TokenIsElevated;
    CloseHandle(t);
    return r;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    // Never load DLLs from the app folder / CWD (DLL planting protection).
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT);
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);

#ifndef RL_UI_PREVIEW
    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Global\\reLoadISO.SingleInstance");
#else
    HANDLE mtx = nullptr;
    SetLastError(0);
#endif
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"reLoadISO.Main", nullptr);
        if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }
#ifndef RL_UI_PREVIEW  // compile-time switch used only for screenshot builds
    if (!IsElevated()) {
#else
    if (false) {
#endif
        MessageBoxW(nullptr, L"reLoad ISO needs administrator rights to manage partitions.", kAppName, MB_ICONERROR);
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    G::GdiplusStartupInput gsi;
    G::GdiplusStartup(&S.gdiplus, &gsi, nullptr);

    // Dark popup menus (uxtheme SetPreferredAppMode/FlushMenuThemes; silently skipped if unavailable).
    if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        typedef int(WINAPI * PSetMode)(int);
        typedef void(WINAPI * PFlush)();
        auto setMode = (PSetMode)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(135));
        auto flush = (PFlush)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(136));
        if (setMode) setMode(2 /*ForceDark*/);
        if (flush) flush();
    }

    S.inst = inst;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"reLoadISO.Main";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    RegisterClassExW(&wc);

    // Fixed-size window: no thick frame, no maximize box.
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    HWND h = CreateWindowExW(WS_EX_ACCEPTFILES, wc.lpszClassName, kAppName, style, CW_USEDEFAULT, CW_USEDEFAULT, 600, 700, nullptr,
                             nullptr, inst, nullptr);
    if (!h) return 1;
    FitWindow(nullptr);
    ShowWindow(h, show);
    UpdateWindow(h);
#ifdef RL_UI_PREVIEW  // screenshot builds only: open the Windows options dialog
    if (wcsstr(GetCommandLineW(), L"--wue")) {
        S.img.win_major = 11;
        PostMessageW(h, WM_APP + 50, 0, 0);
    }
#endif

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(h, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    G::GdiplusShutdown(S.gdiplus);
    CoUninitialize();
    if (mtx) CloseHandle(mtx);
    return (int)msg.wParam;
}
