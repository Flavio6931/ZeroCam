#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zerocam {

/// Nivel de corrección de errores ISO/IEC 18004 soportado por el codificador QR.
enum class QrEccLevel : uint8_t {
    Low = 0,    // ~7 % de recuperación
    Medium = 1  // ~15 % de recuperación
};

/// Codificador QR Code ISO/IEC 18004 puro en C++20 (modo Byte, Versiones 1..14, sin dependencias externas).
class QrCode {
public:
    static constexpr int kMinVersion = 1;
    static constexpr int kMaxVersion = 14;
    static constexpr int kQuietZoneModules = 4;

    QrCode() = default;
    ~QrCode();

    QrCode(const QrCode&) = default;
    QrCode& operator=(const QrCode&) = default;
    QrCode(QrCode&&) noexcept = default;
    QrCode& operator=(QrCode&&) noexcept = default;

    /// Codifica texto ASCII/UTF-8 en modo Byte seleccionando automáticamente la versión mínima (1..14).
    static bool EncodeText(const std::string& text, QrEccLevel ecc, QrCode& outQr);

    /// Codifica un búfer de bytes arbitrario en modo Byte (ISO/IEC 18004, Versiones 1..14).
    static bool EncodeBytes(const uint8_t* data, size_t len, QrEccLevel ecc, QrCode& outQr);

    /// Indica si la matriz contiene un código QR válido.
    bool IsValid() const noexcept {
        return size_ > 0 && modules_.size() == static_cast<size_t>(size_) * static_cast<size_t>(size_);
    }

    int Version() const noexcept { return version_; }
    int Size() const noexcept { return size_; }
    int SizeWithQuietZone(int border = kQuietZoneModules) const noexcept {
        return size_ > 0 ? (size_ + 2 * border) : 0;
    }
    int Mask() const noexcept { return mask_; }
    QrEccLevel EccLevel() const noexcept { return ecc_; }

    /// Devuelve true si el módulo (x=columna, y=fila) es negro; fuera de rango devuelve false (quiet zone).
    bool GetModule(int x, int y) const noexcept;

    /// Limpia en memoria la matriz de módulos (recomendado al cerrar diálogos con credenciales/PIN).
    void Wipe() noexcept;

private:
    int version_ = 0;
    int size_ = 0;
    int mask_ = 0;
    QrEccLevel ecc_ = QrEccLevel::Medium;
    std::vector<uint8_t> modules_;
};

} // namespace zerocam
