#include "QrPairingDialog.h"
#include "AppConfig.h"
#include "resource.h"
#include <dwmapi.h>
#include <algorithm>
#include <cmath>

namespace zerocam {

namespace {

bool IsSixAsciiDigits(const std::string& pin) noexcept {
    if (pin.size() != 6u) return false;
    for (char c : pin) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool IsValidPublicKeyHex130(const std::string& hex) noexcept {
    if (hex.size() != static_cast<size_t>(kWirePubKeySec1Bytes) * 2u) return false;
    if (hex[0] != '0' || hex[1] != '4') return false;
    for (char c : hex) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

bool IsValidIpv4Literal(const std::string& ip) noexcept {
    if (ip.size() < 7u || ip.size() > 15u) return false;
    int octets[4]{};
    int idx = 0;
    int val = 0;
    int digits = 0;
    for (size_t i = 0; i <= ip.size(); ++i) {
        const char c = (i < ip.size()) ? ip[i] : '.';
        if (c == '.') {
            if (digits == 0 || digits > 3 || val > 255 || idx >= 4) return false;
            octets[idx++] = val;
            val = 0;
            digits = 0;
        } else if (c >= '0' && c <= '9') {
            if (digits == 1 && val == 0) return false; // Evita ceros a la izquierda ambiguos
            val = val * 10 + (c - '0');
            ++digits;
        } else {
            return false;
        }
    }
    if (idx != 4) return false;
    if (octets[0] == 0 || octets[0] == 127 || octets[0] >= 224) return false;
    if (octets[0] == 169 && octets[1] == 254) return false;
    return true;
}

std::string SanitizeHostNameAscii(const std::string& raw) {
    std::string out;
    out.reserve(32u);
    for (char c : raw) {
        const bool allowed =
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == ' ' || c == '-';
        if (allowed) {
            out.push_back(c);
        }
        if (out.size() >= 32u) break;
    }
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty()) return "ZeroCam-PC";
    return out;
}

void ApplyDialogDwmTheme(HWND hwnd) {
    const BOOL darkMode = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkMode, sizeof(darkMode));
    const DWORD cornerRound = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerRound, sizeof(cornerRound));
    const COLORREF borderCol = ui::kRefBorderSub;
    DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &borderCol, sizeof(borderCol));
    const COLORREF captionCol = ui::kRefBgSurface;
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &captionCol, sizeof(captionCol));
}

} // namespace

void QrPairingInfo::Wipe() noexcept {
    if (!pin.empty()) {
        SecureZeroMemory(pin.data(), pin.size());
        pin.clear();
    }
    if (!pubKeyHex.empty()) {
        SecureZeroMemory(pubKeyHex.data(), pubKeyHex.size());
        pubKeyHex.clear();
    }
}

bool BuildQrPairingPayload(const QrPairingInfo& info, std::string& outPayload) {
    if (!outPayload.empty()) {
        SecureZeroMemory(outPayload.data(), outPayload.size());
        outPayload.clear();
    }
    if (!IsValidIpv4Literal(info.ipv4)) return false;
    if (info.port == 0u) return false;
    if (!IsSixAsciiDigits(info.pin)) return false;
    if (!IsValidPublicKeyHex130(info.pubKeyHex)) return false;

    const std::string safeName = SanitizeHostNameAscii(info.hostName);
    outPayload = "ZCAM2|IP=" + info.ipv4 +
                 "|P=" + std::to_string(info.port) +
                 "|PIN=" + info.pin +
                 "|PUB=" + info.pubKeyHex +
                 "|N=" + safeName;
    return true;
}

QrPairingDialog::~QrPairingDialog() {
    WipeSensitiveState();
}

void QrPairingDialog::WipeSensitiveState() noexcept {
    qr_.Wipe();
}

bool QrPairingDialog::ShowModal(HWND ownerHwnd, HINSTANCE hInstance, float dpiScale, const QrPairingInfo& info) {
    std::string payload;
    if (!BuildQrPairingPayload(info, payload)) {
        return false;
    }

    QrPairingDialog dlg;
    dlg.ownerHwnd_ = ownerHwnd;
    dlg.hInstance_ = hInstance;
    dlg.dpiScale_ = (dpiScale > 0.25f) ? dpiScale : 1.0f;

    const bool encoded = QrCode::EncodeText(payload, QrEccLevel::Medium, dlg.qr_) ||
                         QrCode::EncodeText(payload, QrEccLevel::Low, dlg.qr_);
    if (!payload.empty()) {
        SecureZeroMemory(payload.data(), payload.size());
        payload.clear();
    }
    if (!encoded || !dlg.qr_.IsValid()) {
        return false;
    }

    const std::string safeName = SanitizeHostNameAscii(info.hostName);
    dlg.hostNameW_ = Utf8ToWide(safeName);
    dlg.endpointW_ = Utf8ToWide(info.ipv4 + ":" + std::to_string(info.port));
    dlg.fpDisplayW_ = info.fpDisplay.empty() ? L"----" : info.fpDisplay;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &QrPairingDialog::WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_ZEROCAM), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR | LR_SHARED));
    wc.hIconSm = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_ZEROCAM), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED));
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"ZeroCamQrPairingDialogClass";
    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT desiredRc{ 0, 0, ui::ScaleDpi(420, dlg.dpiScale_), ui::ScaleDpi(566, dlg.dpiScale_) };
    AdjustWindowRectExForDpi(&desiredRc, style, FALSE, exStyle, static_cast<UINT>(std::lround(96.0f * dlg.dpiScale_)));
    const int winW = desiredRc.right - desiredRc.left;
    const int winH = desiredRc.bottom - desiredRc.top;

    int posX = CW_USEDEFAULT;
    int posY = CW_USEDEFAULT;
    if (ownerHwnd && IsWindow(ownerHwnd)) {
        RECT ownerRc{};
        GetWindowRect(ownerHwnd, &ownerRc);
        posX = ownerRc.left + ((ownerRc.right - ownerRc.left) - winW) / 2;
        posY = ownerRc.top + ((ownerRc.bottom - ownerRc.top) - winH) / 2;

        HMONITOR mon = MonitorFromWindow(ownerHwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{ sizeof(mi) };
        if (GetMonitorInfoW(mon, &mi)) {
            posX = std::clamp<int>(posX, mi.rcWork.left, std::max<int>(mi.rcWork.left, mi.rcWork.right - winW));
            posY = std::clamp<int>(posY, mi.rcWork.top, std::max<int>(mi.rcWork.top, mi.rcWork.bottom - winH));
        }
    }

    dlg.hwnd_ = CreateWindowExW(
        exStyle,
        wc.lpszClassName,
        L"ZeroCam — Vincular Wi-Fi con QR",
        style,
        posX, posY, winW, winH,
        ownerHwnd, nullptr, hInstance, &dlg);
    if (!dlg.hwnd_) {
        dlg.WipeSensitiveState();
        return false;
    }

    ApplyDialogDwmTheme(dlg.hwnd_);
    if (ownerHwnd && IsWindow(ownerHwnd)) {
        EnableWindow(ownerHwnd, FALSE);
    }

    ShowWindow(dlg.hwnd_, SW_SHOW);
    UpdateWindow(dlg.hwnd_);
    SetForegroundWindow(dlg.hwnd_);

    MSG msg{};
    bool gotQuit = false;
    WPARAM quitCode = 0;
    while (!dlg.closed_) {
        const BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm <= 0) {
            if (gm == 0) {
                gotQuit = true;
                quitCode = msg.wParam;
            }
            if (dlg.hwnd_ && IsWindow(dlg.hwnd_)) {
                DestroyWindow(dlg.hwnd_);
            }
            break;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            PostMessageW(dlg.hwnd_, WM_CLOSE, 0, 0);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (ownerHwnd && IsWindow(ownerHwnd)) {
        EnableWindow(ownerHwnd, TRUE);
        if (!gotQuit) {
            SetForegroundWindow(ownerHwnd);
        }
    }
    if (gotQuit) {
        PostQuitMessage(static_cast<int>(quitCode));
    }
    dlg.WipeSensitiveState();
    return true;
}

void QrPairingDialog::ComputeRects(int width, int height) {
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    const float pad = ui::ScaleDpif(20.0f, dpiScale_);
    const float innerW = std::max(180.0f, w - pad * 2.0f);

    const float titleBottom = pad + ui::ScaleDpif(48.0f, dpiScale_);
    const float qrCardSize = std::min(innerW, ui::ScaleDpif(296.0f, dpiScale_));
    rcQrCard_ = Gdiplus::RectF((w - qrCardSize) * 0.5f, titleBottom + ui::ScaleDpif(8.0f, dpiScale_), qrCardSize, qrCardSize);

    const float infoY = rcQrCard_.GetBottom() + ui::ScaleDpif(14.0f, dpiScale_);
    const float infoH = ui::ScaleDpif(88.0f, dpiScale_);
    rcInfoCard_ = Gdiplus::RectF(pad, infoY, innerW, infoH);

    const float btnH = ui::ScaleDpif(36.0f, dpiScale_);
    const float btnW = ui::ScaleDpif(132.0f, dpiScale_);
    const float btnY = std::min(h - pad - btnH, rcInfoCard_.GetBottom() + ui::ScaleDpif(40.0f, dpiScale_));
    rcBtnClose_ = Gdiplus::RectF((w - btnW) * 0.5f, btnY, btnW, btnH);
}

void QrPairingDialog::Paint(HDC targetDc) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int width = rc.right - rc.left;
    const int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) return;

    ComputeRects(width, height);

    ui::DoubleBufferPaint db(targetDc, width, height);
    Gdiplus::Graphics g(db.MemoryDc());
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    Gdiplus::SolidBrush bgBrush(ui::kBgCanvas);
    g.FillRectangle(&bgBrush, 0, 0, width, height);

    const float pad = ui::ScaleDpif(20.0f, dpiScale_);
    const float innerW = static_cast<float>(width) - pad * 2.0f;

    // Título y subtítulo superior
    ui::DrawTextUi(
        g,
        L"Emparejar por Código QR",
        Gdiplus::RectF(pad, pad, innerW, ui::ScaleDpif(24.0f, dpiScale_)),
        L"Segoe UI", ui::ScaleDpif(16.0f, dpiScale_), true, ui::kTextPrimary,
        Gdiplus::StringAlignmentCenter);

    ui::DrawTextUi(
        g,
        L"Escanea desde ZeroCam Mobile → Vincular con QR",
        Gdiplus::RectF(pad, pad + ui::ScaleDpif(26.0f, dpiScale_), innerW, ui::ScaleDpif(20.0f, dpiScale_)),
        L"Segoe UI", ui::ScaleDpif(12.0f, dpiScale_), false, ui::kTextSecondary,
        Gdiplus::StringAlignmentCenter);

    // Tarjeta blanca con borde sutil y quiet zone >= 4 módulos
    const float cardRad = ui::ScaleDpif(12.0f, dpiScale_);
    ui::FillRoundRect(g, rcQrCard_, cardRad, Gdiplus::Color(255, 255, 255, 255));
    ui::DrawRoundRect(g, rcQrCard_, cardRad, ui::kBorderAccent, std::max(1.25f, 1.5f * dpiScale_));

    // Renderizado pixel-exacto (nearest-neighbor) de los módulos negros del QR
    if (qr_.IsValid()) {
        const int qrSize = qr_.Size();
        const int totalModules = qr_.SizeWithQuietZone(QrCode::kQuietZoneModules);
        const int cardW = static_cast<int>(std::floor(rcQrCard_.Width));
        const int cardH = static_cast<int>(std::floor(rcQrCard_.Height));
        const int availPx = std::min(cardW, cardH) - ui::ScaleDpi(8, dpiScale_);
        const int cellPx = std::max(1, availPx / std::max(1, totalModules));
        const int qrDrawPx = qrSize * cellPx;
        const int originX = static_cast<int>(std::lround(rcQrCard_.X)) + (cardW - qrDrawPx) / 2;
        const int originY = static_cast<int>(std::lround(rcQrCard_.Y)) + (cardH - qrDrawPx) / 2;

        const Gdiplus::SmoothingMode prevSmooth = g.GetSmoothingMode();
        g.SetSmoothingMode(Gdiplus::SmoothingModeNone);
        Gdiplus::SolidBrush blackBrush(Gdiplus::Color(255, 0, 0, 0));
        for (int y = 0; y < qrSize; ++y) {
            for (int x = 0; x < qrSize; ++x) {
                if (qr_.GetModule(x, y)) {
                    g.FillRectangle(
                        &blackBrush,
                        originX + x * cellPx,
                        originY + y * cellPx,
                        cellPx,
                        cellPx);
                }
            }
        }
        g.SetSmoothingMode(prevSmooth);
    }

    // Tarjeta de datos técnicos (PC, IP:Puerto, Huella FP)
    const float infoRad = ui::ScaleDpif(10.0f, dpiScale_);
    ui::FillRoundRect(g, rcInfoCard_, infoRad, ui::kBgSurface);
    ui::DrawRoundRect(g, rcInfoCard_, infoRad, ui::kBorderSubtle, std::max(1.0f, dpiScale_));

    const float rowPadX = ui::ScaleDpif(12.0f, dpiScale_);
    const float rowPadY = ui::ScaleDpif(8.0f, dpiScale_);
    const float rowH = (rcInfoCard_.Height - rowPadY * 2.0f) / 3.0f;
    const float lblW = ui::ScaleDpif(92.0f, dpiScale_);
    const float valX = rcInfoCard_.X + rowPadX + lblW;
    const float valW = std::max(40.0f, rcInfoCard_.Width - rowPadX * 2.0f - lblW);

    auto drawInfoRow = [&](int rowIndex, const wchar_t* label, const std::wstring& value, Gdiplus::Color valColor) {
        const float y = rcInfoCard_.Y + rowPadY + rowH * static_cast<float>(rowIndex);
        ui::DrawTextUi(
            g, label, Gdiplus::RectF(rcInfoCard_.X + rowPadX, y, lblW, rowH),
            L"Segoe UI", ui::ScaleDpif(11.5f, dpiScale_), false, ui::kTextMuted);
        ui::DrawTextUi(
            g, value, Gdiplus::RectF(valX, y, valW, rowH),
            L"Consolas", ui::ScaleDpif(11.5f, dpiScale_), true, valColor, Gdiplus::StringAlignmentFar);
    };

    drawInfoRow(0, L"Equipo PC:", hostNameW_, ui::kTextPrimary);
    drawInfoRow(1, L"IP / Puerto:", endpointW_, ui::kAccentPrimary);
    drawInfoRow(2, L"Huella FP:", fpDisplayW_, ui::kStatusSuccess);

    // Nota concisa de red Wi-Fi compartida
    ui::DrawTextUi(
        g,
        L"Conecta el PC y el móvil a la misma red Wi-Fi privada. El PIN se transfiere cifrado.",
        Gdiplus::RectF(pad, rcInfoCard_.GetBottom() + ui::ScaleDpif(6.0f, dpiScale_), innerW, ui::ScaleDpif(28.0f, dpiScale_)),
        L"Segoe UI", ui::ScaleDpif(10.5f, dpiScale_), false, ui::kTextMuted,
        Gdiplus::StringAlignmentCenter, Gdiplus::StringAlignmentCenter, true);

    ui::DrawButton(
        g,
        rcBtnClose_,
        L"Cerrar",
        ui::ButtonKind::Secondary,
        ui::IconKind::None,
        hoverClose_,
        false,
        dpiScale_);
}

LRESULT CALLBACK QrPairingDialog::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    QrPairingDialog* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<QrPairingDialog*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<QrPairingDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT QrPairingDialog::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_DPICHANGED: {
        const UINT newDpi = HIWORD(wParam);
        dpiScale_ = (newDpi > 0) ? (static_cast<float>(newDpi) / 96.0f) : 1.0f;
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(
                hwnd_, nullptr, suggested->left, suggested->top,
                suggested->right - suggested->left, suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd_, &ps);
        Paint(dc);
        EndPaint(hwnd_, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!trackingLeave_) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            trackingLeave_ = true;
        }
        const int x = static_cast<short>(LOWORD(lParam));
        const int y = static_cast<short>(HIWORD(lParam));
        const bool nextHover = ui::HitTest(rcBtnClose_, x, y);
        if (nextHover != hoverClose_) {
            hoverClose_ = nextHover;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        if (hoverClose_) {
            hoverClose_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT && hoverClose_) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;

    case WM_LBUTTONDOWN: {
        const int x = static_cast<short>(LOWORD(lParam));
        const int y = static_cast<short>(HIWORD(lParam));
        if (ui::HitTest(rcBtnClose_, x, y)) {
            DestroyWindow(hwnd_);
            return 0;
        }
        return 0;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd_);
        return 0;

    case WM_DESTROY:
        WipeSensitiveState();
        closed_ = true;
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace zerocam
