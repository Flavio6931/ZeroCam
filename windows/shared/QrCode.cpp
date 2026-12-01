#include "QrCode.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdlib>

namespace zerocam {

namespace {

// Tabla ISO/IEC 18004 (Tabla 9) para Versiones 1..14: codewords totales, ECC por bloque y número de bloques.
struct VersionSpec {
    int totalCodewords;
    int eccPerBlockL;
    int numBlocksL;
    int eccPerBlockM;
    int numBlocksM;
};

constexpr VersionSpec kVersionSpecs[QrCode::kMaxVersion + 1] = {
    {   0,  0, 0,  0, 0 }, // Índice 0 no usado
    {  26,  7, 1, 10, 1 }, // V1  (21x21)
    {  44, 10, 1, 16, 1 }, // V2  (25x25)
    {  70, 15, 1, 26, 1 }, // V3  (29x29)
    { 100, 20, 1, 18, 2 }, // V4  (33x33)
    { 134, 26, 1, 24, 2 }, // V5  (37x37)
    { 172, 18, 2, 16, 4 }, // V6  (41x41)
    { 196, 20, 2, 18, 4 }, // V7  (45x45)
    { 242, 24, 2, 22, 4 }, // V8  (49x49)
    { 292, 30, 2, 22, 5 }, // V9  (53x53)
    { 346, 18, 4, 26, 5 }, // V10 (57x57)
    { 404, 20, 4, 30, 5 }, // V11 (61x61)
    { 466, 24, 4, 22, 8 }, // V12 (65x65)
    { 532, 26, 4, 22, 9 }, // V13 (69x69)
    { 581, 30, 4, 24, 9 }, // V14 (73x73)
};

// Coordenadas de patrones de alineación (Anexo E ISO/IEC 18004) para Versiones 1..14.
struct AlignmentSpec {
    int count;
    int coords[4];
};

constexpr AlignmentSpec kAlignmentSpecs[QrCode::kMaxVersion + 1] = {
    { 0, { 0,  0,  0,  0 } }, // 0
    { 0, { 0,  0,  0,  0 } }, // V1
    { 2, { 6, 18,  0,  0 } }, // V2
    { 2, { 6, 22,  0,  0 } }, // V3
    { 2, { 6, 26,  0,  0 } }, // V4
    { 2, { 6, 30,  0,  0 } }, // V5
    { 2, { 6, 34,  0,  0 } }, // V6
    { 3, { 6, 22, 38,  0 } }, // V7
    { 3, { 6, 24, 42,  0 } }, // V8
    { 3, { 6, 26, 46,  0 } }, // V9
    { 3, { 6, 28, 50,  0 } }, // V10
    { 3, { 6, 30, 54,  0 } }, // V11
    { 3, { 6, 32, 58,  0 } }, // V12
    { 3, { 6, 34, 62,  0 } }, // V13
    { 4, { 6, 26, 46, 66 } }, // V14
};

inline int EccPerBlock(int version, QrEccLevel ecc) noexcept {
    const auto& spec = kVersionSpecs[version];
    return (ecc == QrEccLevel::Low) ? spec.eccPerBlockL : spec.eccPerBlockM;
}

inline int NumBlocks(int version, QrEccLevel ecc) noexcept {
    const auto& spec = kVersionSpecs[version];
    return (ecc == QrEccLevel::Low) ? spec.numBlocksL : spec.numBlocksM;
}

inline int DataCodewords(int version, QrEccLevel ecc) noexcept {
    const auto& spec = kVersionSpecs[version];
    return spec.totalCodewords - EccPerBlock(version, ecc) * NumBlocks(version, ecc);
}

inline int ByteCharCountBits(int version) noexcept {
    return (version <= 9) ? 8 : 16;
}

// Multiplicación en GF(256) con polinomio irreducible x^8 + x^4 + x^3 + x^2 + 1 (0x11D).
uint8_t GfMul(uint8_t x, uint8_t y) noexcept {
    uint8_t z = 0;
    for (int i = 7; i >= 0; --i) {
        const uint8_t hi = static_cast<uint8_t>((z >> 7) & 1u);
        z = static_cast<uint8_t>((z << 1) ^ (hi ? 0x1Du : 0x00u));
        if (((y >> i) & 1u) != 0u) {
            z ^= x;
        }
    }
    return z;
}

// Construye los coeficientes (sin el término líder x^degree) del polinomio generador Reed-Solomon.
std::vector<uint8_t> BuildRsGenerator(int degree) {
    std::vector<uint8_t> gen(static_cast<size_t>(degree), 0u);
    gen.back() = 1u;
    uint8_t root = 1u;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            gen[static_cast<size_t>(j)] = GfMul(gen[static_cast<size_t>(j)], root);
            if (j + 1 < degree) {
                gen[static_cast<size_t>(j)] ^= gen[static_cast<size_t>(j + 1)];
            }
        }
        root = GfMul(root, 2u);
    }
    return gen;
}

// Calcula los codewords de paridad Reed-Solomon para un bloque de datos.
std::vector<uint8_t> ComputeRsRemainder(const uint8_t* data, size_t dataLen, const std::vector<uint8_t>& gen) {
    const size_t deg = gen.size();
    std::vector<uint8_t> rem(deg, 0u);
    for (size_t i = 0; i < dataLen; ++i) {
        const uint8_t factor = static_cast<uint8_t>(data[i] ^ rem[0]);
        for (size_t j = 0; j + 1 < deg; ++j) {
            rem[j] = rem[j + 1];
        }
        rem[deg - 1] = 0u;
        for (size_t j = 0; j < deg; ++j) {
            rem[j] ^= GfMul(gen[j], factor);
        }
    }
    return rem;
}

// Calcula los 15 bits de información de formato BCH(15,5) con máscara XOR 0x5412.
uint32_t ComputeFormatBits(QrEccLevel ecc, int mask) noexcept {
    const uint32_t eccBits = (ecc == QrEccLevel::Low) ? 1u : 0u; // L=01, M=00
    const uint32_t data = (eccBits << 3) | static_cast<uint32_t>(mask & 7);
    uint32_t rem = data;
    for (int i = 0; i < 10; ++i) {
        rem = (rem << 1) ^ (((rem >> 9) & 1u) * 0x537u);
    }
    return ((data << 10) | rem) ^ 0x5412u;
}

// Calcula los 18 bits de información de versión BCH(18,6) para versiones >= 7.
uint32_t ComputeVersionBits(int version) noexcept {
    uint32_t rem = static_cast<uint32_t>(version);
    for (int i = 0; i < 12; ++i) {
        rem = (rem << 1) ^ (((rem >> 11) & 1u) * 0x1F25u);
    }
    return (static_cast<uint32_t>(version) << 12) | rem;
}

// Acumulador de bits MSB-first para generar los codewords de datos en modo Byte.
class BitBuffer {
public:
    void AppendBits(uint32_t val, int bitCount) {
        for (int i = bitCount - 1; i >= 0; --i) {
            const uint8_t bit = static_cast<uint8_t>((val >> i) & 1u);
            if ((bitLength_ & 7u) == 0u) {
                bytes_.push_back(0u);
            }
            if (bit != 0u) {
                bytes_.back() |= static_cast<uint8_t>(1u << (7u - (bitLength_ & 7u)));
            }
            ++bitLength_;
        }
    }

    size_t BitLength() const noexcept { return bitLength_; }
    std::vector<uint8_t>& Bytes() noexcept { return bytes_; }

    ~BitBuffer() {
        if (!bytes_.empty()) {
            SecureZeroMemory(bytes_.data(), bytes_.size());
        }
    }

private:
    std::vector<uint8_t> bytes_;
    size_t bitLength_ = 0;
};

// Construye los codewords finales intercalados (datos + ECC) para la versión y nivel ECC elegidos.
std::vector<uint8_t> BuildInterleavedCodewords(
    const uint8_t* payload,
    size_t payloadLen,
    int version,
    QrEccLevel ecc) {
    const int totalCw = kVersionSpecs[version].totalCodewords;
    const int ecPerBlock = EccPerBlock(version, ecc);
    const int numBlocks = NumBlocks(version, ecc);
    const int dataCw = totalCw - ecPerBlock * numBlocks;
    const size_t capacityBits = static_cast<size_t>(dataCw) * 8u;

    BitBuffer bb;
    bb.AppendBits(0x4u, 4); // Modo Byte (0100)
    bb.AppendBits(static_cast<uint32_t>(payloadLen), ByteCharCountBits(version));
    for (size_t i = 0; i < payloadLen; ++i) {
        bb.AppendBits(payload[i], 8);
    }

    // Terminador (hasta 4 bits cero) y alineación a byte.
    const size_t termBits = std::min<size_t>(4u, capacityBits - bb.BitLength());
    bb.AppendBits(0u, static_cast<int>(termBits));
    const size_t padZeroBits = (8u - (bb.BitLength() & 7u)) & 7u;
    bb.AppendBits(0u, static_cast<int>(padZeroBits));

    // Relleno alterno 0xEC / 0x11 hasta completar dataCw.
    static constexpr uint8_t kPadBytes[2] = { 0xECu, 0x11u };
    int padIdx = 0;
    while (bb.Bytes().size() < static_cast<size_t>(dataCw)) {
        bb.Bytes().push_back(kPadBytes[padIdx]);
        padIdx ^= 1;
    }

    const int numShortBlocks = numBlocks - (totalCw % numBlocks);
    const int shortBlockLen = totalCw / numBlocks;
    const int shortDataLen = shortBlockLen - ecPerBlock;
    const std::vector<uint8_t> rsGen = BuildRsGenerator(ecPerBlock);

    std::vector<std::vector<uint8_t>> dataBlocks;
    std::vector<std::vector<uint8_t>> eccBlocks;
    dataBlocks.reserve(static_cast<size_t>(numBlocks));
    eccBlocks.reserve(static_cast<size_t>(numBlocks));

    size_t offset = 0;
    for (int b = 0; b < numBlocks; ++b) {
        const size_t bDataLen = static_cast<size_t>(shortDataLen + ((b < numShortBlocks) ? 0 : 1));
        std::vector<uint8_t> blk(bb.Bytes().begin() + static_cast<ptrdiff_t>(offset),
                                 bb.Bytes().begin() + static_cast<ptrdiff_t>(offset + bDataLen));
        offset += bDataLen;
        std::vector<uint8_t> eccBlk = ComputeRsRemainder(blk.data(), blk.size(), rsGen);
        dataBlocks.push_back(std::move(blk));
        eccBlocks.push_back(std::move(eccBlk));
    }

    std::vector<uint8_t> result;
    result.reserve(static_cast<size_t>(totalCw));

    const size_t maxDataLen = static_cast<size_t>(shortDataLen + ((numShortBlocks < numBlocks) ? 1 : 0));
    for (size_t i = 0; i < maxDataLen; ++i) {
        for (int b = 0; b < numBlocks; ++b) {
            if (i < dataBlocks[static_cast<size_t>(b)].size()) {
                result.push_back(dataBlocks[static_cast<size_t>(b)][i]);
            }
        }
    }
    for (int i = 0; i < ecPerBlock; ++i) {
        for (int b = 0; b < numBlocks; ++b) {
            result.push_back(eccBlocks[static_cast<size_t>(b)][static_cast<size_t>(i)]);
        }
    }

    for (auto& blk : dataBlocks) {
        if (!blk.empty()) SecureZeroMemory(blk.data(), blk.size());
    }
    for (auto& eccBlk : eccBlocks) {
        if (!eccBlk.empty()) SecureZeroMemory(eccBlk.data(), eccBlk.size());
    }
    return result;
}

class MatrixBuilder {
public:
    MatrixBuilder(int version, QrEccLevel ecc)
        : version_(version),
          size_(17 + 4 * version),
          ecc_(ecc),
          modules_(static_cast<size_t>(size_) * static_cast<size_t>(size_), 0u),
          isFunc_(static_cast<size_t>(size_) * static_cast<size_t>(size_), 0u) {}

    ~MatrixBuilder() {
        if (!modules_.empty()) {
            SecureZeroMemory(modules_.data(), modules_.size());
        }
    }

    int Size() const noexcept { return size_; }

    void DrawFunctionPatterns() {
        // 1. Patrones de temporización (fila 6 y columna 6).
        for (int i = 0; i < size_; ++i) {
            SetFunction(6, i, (i % 2) == 0);
            SetFunction(i, 6, (i % 2) == 0);
        }

        // 2. Tres patrones de búsqueda (7x7) + separadores blancos de 1 módulo.
        DrawFinder(3, 3);
        DrawFinder(size_ - 4, 3);
        DrawFinder(3, size_ - 4);

        // 3. Patrones de alineación (5x5) según tabla Anexo E.
        const auto& align = kAlignmentSpecs[version_];
        for (int iy = 0; iy < align.count; ++iy) {
            for (int ix = 0; ix < align.count; ++ix) {
                if ((ix == 0 && iy == 0) ||
                    (ix == align.count - 1 && iy == 0) ||
                    (ix == 0 && iy == align.count - 1)) {
                    continue;
                }
                DrawAlignment(align.coords[ix], align.coords[iy]);
            }
        }

        // 4. Reservado de información de formato (con máscara temporal 0) + módulo oscuro fijo.
        DrawFormat(0);

        // 5. Información de versión (versiones >= 7).
        if (version_ >= 7) {
            DrawVersion();
        }
    }

    void DrawCodewords(const std::vector<uint8_t>& codewords) {
        size_t bitIdx = 0;
        const size_t totalBits = codewords.size() * 8u;
        bool upward = true;

        for (int right = size_ - 1; right >= 1; right -= 2) {
            if (right == 6) {
                right = 5;
            }
            for (int vert = 0; vert < size_; ++vert) {
                const int y = upward ? (size_ - 1 - vert) : vert;
                for (int j = 0; j < 2; ++j) {
                    const int x = right - j;
                    const size_t idx = Index(x, y);
                    if (isFunc_[idx] != 0u) {
                        continue;
                    }
                    bool dark = false;
                    if (bitIdx < totalBits) {
                        const uint8_t cw = codewords[bitIdx >> 3];
                        dark = (((cw >> (7u - (bitIdx & 7u))) & 1u) != 0u);
                        ++bitIdx;
                    }
                    modules_[idx] = dark ? 1u : 0u;
                }
            }
            upward = !upward;
        }
    }

    void ApplyMask(int mask) {
        for (int y = 0; y < size_; ++y) {
            for (int x = 0; x < size_; ++x) {
                const size_t idx = Index(x, y);
                if (isFunc_[idx] != 0u) {
                    continue;
                }
                if (MaskCondition(mask, x, y)) {
                    modules_[idx] ^= 1u;
                }
            }
        }
    }

    void DrawFormat(int mask) {
        const uint32_t bits = ComputeFormatBits(ecc_, mask);

        // Copia 1: alrededor del finder superior izquierdo.
        for (int i = 0; i <= 5; ++i) {
            SetFunction(8, i, ((bits >> i) & 1u) != 0u);
        }
        SetFunction(8, 7, ((bits >> 6) & 1u) != 0u);
        SetFunction(8, 8, ((bits >> 7) & 1u) != 0u);
        SetFunction(7, 8, ((bits >> 8) & 1u) != 0u);
        for (int i = 9; i < 15; ++i) {
            SetFunction(14 - i, 8, ((bits >> i) & 1u) != 0u);
        }

        // Copia 2: esquina superior derecha e inferior izquierda + módulo oscuro fijo.
        for (int i = 0; i < 8; ++i) {
            SetFunction(size_ - 1 - i, 8, ((bits >> i) & 1u) != 0u);
        }
        for (int i = 8; i < 15; ++i) {
            SetFunction(8, size_ - 15 + i, ((bits >> i) & 1u) != 0u);
        }
        SetFunction(8, size_ - 8, true); // Módulo oscuro siempre negro (4*version + 9).
    }

    int EvaluatePenalty() const noexcept {
        int penalty = 0;

        // Regla 1: rachas >= 5 del mismo color por fila y por columna.
        for (int y = 0; y < size_; ++y) {
            uint8_t prev = modules_[Index(0, y)];
            int run = 1;
            for (int x = 1; x < size_; ++x) {
                const uint8_t cur = modules_[Index(x, y)];
                if (cur == prev) {
                    ++run;
                    if (run == 5) penalty += 3;
                    else if (run > 5) penalty += 1;
                } else {
                    prev = cur;
                    run = 1;
                }
            }
        }
        for (int x = 0; x < size_; ++x) {
            uint8_t prev = modules_[Index(x, 0)];
            int run = 1;
            for (int y = 1; y < size_; ++y) {
                const uint8_t cur = modules_[Index(x, y)];
                if (cur == prev) {
                    ++run;
                    if (run == 5) penalty += 3;
                    else if (run > 5) penalty += 1;
                } else {
                    prev = cur;
                    run = 1;
                }
            }
        }

        // Regla 2: bloques 2x2 del mismo color (+3 cada uno).
        for (int y = 0; y < size_ - 1; ++y) {
            for (int x = 0; x < size_ - 1; ++x) {
                const uint8_t c = modules_[Index(x, y)];
                if (c == modules_[Index(x + 1, y)] &&
                    c == modules_[Index(x, y + 1)] &&
                    c == modules_[Index(x + 1, y + 1)]) {
                    penalty += 3;
                }
            }
        }

        // Regla 3: patrones tipo finder 10111010000 o 00001011101 (+40 cada uno).
        auto matchesFinderLike = [](const uint8_t seq[11]) noexcept -> bool {
            static constexpr uint8_t kPatA[11] = { 1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0 };
            static constexpr uint8_t kPatB[11] = { 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1 };
            bool eqA = true;
            bool eqB = true;
            for (int i = 0; i < 11; ++i) {
                if (seq[i] != kPatA[i]) eqA = false;
                if (seq[i] != kPatB[i]) eqB = false;
            }
            return eqA || eqB;
        };

        for (int y = 0; y < size_; ++y) {
            for (int x = 0; x <= size_ - 11; ++x) {
                uint8_t seq[11];
                for (int k = 0; k < 11; ++k) seq[k] = modules_[Index(x + k, y)];
                if (matchesFinderLike(seq)) penalty += 40;
            }
        }
        for (int x = 0; x < size_; ++x) {
            for (int y = 0; y <= size_ - 11; ++y) {
                uint8_t seq[11];
                for (int k = 0; k < 11; ++k) seq[k] = modules_[Index(x, y + k)];
                if (matchesFinderLike(seq)) penalty += 40;
            }
        }

        // Regla 4: balance de módulos oscuros respecto al 50 %.
        int dark = 0;
        for (uint8_t m : modules_) {
            dark += (m != 0u) ? 1 : 0;
        }
        const int total = size_ * size_;
        const int k = std::abs(dark * 20 - total * 10) / total;
        penalty += k * 10;

        return penalty;
    }

    int ChooseBestMask() {
        int bestMask = 0;
        int bestPenalty = INT_MAX;
        for (int mask = 0; mask < 8; ++mask) {
            ApplyMask(mask);
            DrawFormat(mask);
            const int pen = EvaluatePenalty();
            if (pen < bestPenalty) {
                bestPenalty = pen;
                bestMask = mask;
            }
            ApplyMask(mask); // XOR es su propio inverso.
        }
        ApplyMask(bestMask);
        DrawFormat(bestMask);
        return bestMask;
    }

    std::vector<uint8_t> TakeModules() noexcept {
        return std::move(modules_);
    }

private:
    size_t Index(int x, int y) const noexcept {
        return static_cast<size_t>(y) * static_cast<size_t>(size_) + static_cast<size_t>(x);
    }

    void SetFunction(int x, int y, bool dark) noexcept {
        if (x < 0 || y < 0 || x >= size_ || y >= size_) return;
        const size_t idx = Index(x, y);
        modules_[idx] = dark ? 1u : 0u;
        isFunc_[idx] = 1u;
    }

    void DrawFinder(int cx, int cy) noexcept {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int dist = std::max(std::abs(dx), std::abs(dy));
                const int x = cx + dx;
                const int y = cy + dy;
                if (x >= 0 && x < size_ && y >= 0 && y < size_) {
                    SetFunction(x, y, dist != 2 && dist != 4);
                }
            }
        }
    }

    void DrawAlignment(int cx, int cy) noexcept {
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                const int dist = std::max(std::abs(dx), std::abs(dy));
                SetFunction(cx + dx, cy + dy, dist != 1);
            }
        }
    }

    void DrawVersion() noexcept {
        const uint32_t bits = ComputeVersionBits(version_);
        for (int i = 0; i < 18; ++i) {
            const bool dark = (((bits >> i) & 1u) != 0u);
            const int a = size_ - 11 + (i % 3);
            const int b = i / 3;
            SetFunction(b, a, dark); // Bloque inferior izquierdo
            SetFunction(a, b, dark); // Bloque superior derecho
        }
    }

    static bool MaskCondition(int mask, int x, int y) noexcept {
        switch (mask) {
        case 0: return ((y + x) % 2) == 0;
        case 1: return (y % 2) == 0;
        case 2: return (x % 3) == 0;
        case 3: return ((y + x) % 3) == 0;
        case 4: return (((y / 2) + (x / 3)) % 2) == 0;
        case 5: return (((y * x) % 2) + ((y * x) % 3)) == 0;
        case 6: return ((((y * x) % 2) + ((y * x) % 3)) % 2) == 0;
        case 7: return ((((y + x) % 2) + ((y * x) % 3)) % 2) == 0;
        default: return false;
        }
    }

    int version_;
    int size_;
    QrEccLevel ecc_;
    std::vector<uint8_t> modules_;
    std::vector<uint8_t> isFunc_;
};

} // namespace

QrCode::~QrCode() {
    Wipe();
}

void QrCode::Wipe() noexcept {
    if (!modules_.empty()) {
        SecureZeroMemory(modules_.data(), modules_.size());
        modules_.clear();
    }
    version_ = 0;
    size_ = 0;
    mask_ = 0;
}

bool QrCode::GetModule(int x, int y) const noexcept {
    if (x < 0 || y < 0 || x >= size_ || y >= size_) {
        return false;
    }
    return modules_[static_cast<size_t>(y) * static_cast<size_t>(size_) + static_cast<size_t>(x)] != 0u;
}

bool QrCode::EncodeText(const std::string& text, QrEccLevel ecc, QrCode& outQr) {
    if (text.empty()) {
        outQr.Wipe();
        return false;
    }
    return EncodeBytes(reinterpret_cast<const uint8_t*>(text.data()), text.size(), ecc, outQr);
}

bool QrCode::EncodeBytes(const uint8_t* data, size_t len, QrEccLevel ecc, QrCode& outQr) {
    outQr.Wipe();
    if (!data || len == 0u) {
        return false;
    }

    // Selecciona la versión mínima (1..14) cuya capacidad en modo Byte aloje el payload completo.
    int chosenVersion = 0;
    for (int v = kMinVersion; v <= kMaxVersion; ++v) {
        const size_t dataBits = static_cast<size_t>(DataCodewords(v, ecc)) * 8u;
        const size_t neededBits = 4u + static_cast<size_t>(ByteCharCountBits(v)) + len * 8u;
        if (neededBits <= dataBits) {
            chosenVersion = v;
            break;
        }
    }
    if (chosenVersion == 0) {
        return false;
    }

    std::vector<uint8_t> codewords = BuildInterleavedCodewords(data, len, chosenVersion, ecc);

    MatrixBuilder builder(chosenVersion, ecc);
    builder.DrawFunctionPatterns();
    builder.DrawCodewords(codewords);
    if (!codewords.empty()) {
        SecureZeroMemory(codewords.data(), codewords.size());
    }

    const int bestMask = builder.ChooseBestMask();
    outQr.version_ = chosenVersion;
    outQr.size_ = builder.Size();
    outQr.mask_ = bestMask;
    outQr.ecc_ = ecc;
    outQr.modules_ = builder.TakeModules();
    return outQr.IsValid();
}

} // namespace zerocam
