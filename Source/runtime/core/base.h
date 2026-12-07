#pragma once
// NSMB2-X360 runtime: definicoes comuns. O mesmo codigo compila no PC x64 (verificacao, MSVC moderno) e no
// Xbox 360 (cl 16 do XDK). Dialeto: C++ do VS2010, conferido no cl 16 (aceita auto, lambdas, nullptr,
// shared_ptr, std::function, override; recusa enum class, for por intervalo, inicializador dentro da classe,
// templates variadicos, constexpr e lambda generica).
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>
#include <float.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#if defined(_XBOX)
#ifndef NOMINMAX
#define NOMINMAX  // o xtl.h define min/max como macros, que quebram std::min e membros chamados max
#endif
#include <xtl.h>
#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)  // ausente no XDK
#endif
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#define NORETURN __declspec(noreturn)

template <class T> inline T clampv(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }
template <class T> inline T min3(T a, T b, T c) { return std::min(a, std::min(b, c)); }
template <class T> inline T max3(T a, T b, T c) { return std::max(a, std::max(b, c)); }

// ---- little-endian em ponteiros do host (memoria do convidado, arquivos do jogo) ----
// No Xbox: load volatile + inversao (o cl 16 dobra lwbrx depois de stwbrx sem inverter: NSMB2-02).
#if defined(_XBOX)
inline uint16_t le16(const uint8_t *p) { return _byteswap_ushort(*(const volatile uint16_t *)p); }
inline uint32_t le32(const uint8_t *p) { return _byteswap_ulong(*(const volatile uint32_t *)p); }
inline void put16(uint8_t *p, uint32_t v) { __storeshortbytereverse((unsigned short)v, 0, p); }
inline void put32(uint8_t *p, uint32_t v) { __storewordbytereverse(v, 0, p); }
#else
inline uint16_t le16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
inline uint32_t le32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
inline void put16(uint8_t *p, uint32_t v) { uint16_t h = (uint16_t)v; memcpy(p, &h, 2); }
inline void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
#endif
inline uint64_t le64(const uint8_t *p) { return uint64_t(le32(p)) | (uint64_t(le32(p + 4)) << 32); }
inline void put64(uint8_t *p, uint64_t v) {
    put32(p, uint32_t(v));
    put32(p + 4, uint32_t(v >> 32));
}
inline float bits_float(uint32_t b) {
    float f;
    memcpy(&f, &b, 4);
    return f;
}
inline uint32_t float_bits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}

// funcoes do C99 que o math.h do VS2010 nao tem
inline double c99_trunc(double x) { return x < 0 ? ceil(x) : floor(x); }
inline float fminf_(float a, float b) { return a < b ? a : b; }
inline float fmaxf_(float a, float b) { return a > b ? a : b; }
inline bool is_nan(float f) { return f != f; }
inline bool is_finite(float f) { return _finite(f) != 0; }
inline long round_half_away(float v) { return v >= 0 ? long(v + 0.5f) : long(v - 0.5f); }
inline float exp2_(float x) { return (float)pow(2.0, (double)x); }
inline float log2_(float x) { return (float)(log((double)x) / 0.69314718055994530942); }

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))
