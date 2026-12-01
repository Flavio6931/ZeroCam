#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>
#include <string>
#include "UiTheme.h"
#include "../shared/QrCode.h"
#include "../shared/ZeroCamProtocol.h"

namespace zerocam {

/// Datos necesarios para mostrar el diálogo modal de vinculación Wi-Fi mediante Código QR.
struct QrPairingInfo {
    std::string ipv4;
    uint16_t port = kDefaultStreamPort;
    std::string pin;
    std::string pubKeyHex;
    std::wstring fpDisplay;
    std::string hostName;

    ~QrPairingInfo() { Wipe(); }

    /// Borra en memoria los campos sensibles (PIN y clave pública).
    void Wipe() noexcept;
};

/// Construye la cadena del contrato compartido ZCAM2|IP=...|P=...|PIN=...|PUB=...|N=... tras validar todos los campos.
bool BuildQrPairingPayload(const QrPairingInfo& info, std::string& outPayload);

/// Diálogo modal nativo Win32 + GDI+ en modo oscuro que muestra el Código QR Wi-Fi de ZeroCam.
class QrPairingDialog {
public:
    QrPairingDialog() = default;
    ~QrPairingDialog();

    QrPairingDialog(const QrPairingDialog&) = delete;
    QrPairingDialog& operator=(const QrPairingDialog&) = delete;

    /// Muestra el diálogo modal centrado sobre ownerHwnd y bloquea hasta que el usuario lo cierra.
    static bool ShowModal(HWND ownerHwnd, HINSTANCE hInstance, float dpiScale, const QrPairingInfo& info);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void ComputeRects(int width, int height);
    void Paint(HDC targetDc);
    void WipeSensitiveState() noexcept;

    HWND hwnd_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    HINSTANCE hInstance_ = nullptr;
    float dpiScale_ = 1.0f;
    bool closed_ = false;

    QrCode qr_;
    std::wstring hostNameW_;
    std::wstring endpointW_;
    std::wstring fpDisplayW_;

    Gdiplus::RectF rcQrCard_{};
    Gdiplus::RectF rcInfoCard_{};
    Gdiplus::RectF rcBtnClose_{};

    bool hoverClose_ = false;
    bool trackingLeave_ = false;
};

} // namespace zerocam
