/* fpu.h - the FPU mode of native code called from game threads.
 *
 * Game threads run in the EE's FPU mode (scheduler.cpp set_game_fpu_mode:
 * round toward zero, denormals flushed), which keeps the game's float
 * results closest to the PS2's.  Driver code (Direct3D 11, DXGI, the shader
 * compiler) expects the default mode: round to nearest, denormals kept.
 * Every block of such calls made on a game thread is wrapped in a
 * DefaultFpuMode guard, which switches to the default mode and restores the
 * caller's mode when it goes out of scope.  The guards nest.
 *
 * PC (Vita, docs/vita.md): on ARM the mode is the VFP's FPSCR - its
 * rounding (RMode, bits 22-23: 3 toward zero) and flush-to-zero (FZ, bit
 * 24); a mode value here is those bits as they sit in FPSCR.  (NEON
 * arithmetic always rounds to nearest and flushes; the compiler emits it
 * for floats only with -ffast-math, which the port does not use.) */
#pragma once

#if defined(_MSC_VER) || defined(_WIN32)
#include <float.h>
#define PC_FPU_CONTROLFP 1
#elif defined(__arm__)
#define PC_FPU_ARM 1
#endif

namespace fpu {

namespace detail {
#if defined(PC_FPU_CONTROLFP)
constexpr unsigned int kMask = _MCW_RC | _MCW_DN;
constexpr unsigned int kDefault = _RC_NEAR | _DN_SAVE;
constexpr unsigned int kGame = _RC_CHOP | _DN_FLUSH;
inline unsigned int get()
{
    unsigned int cw = 0;
    _controlfp_s(&cw, 0, 0);
    return cw & kMask;
}
inline void set(unsigned int mode)
{
    unsigned int cw = 0;
    _controlfp_s(&cw, mode & kMask, kMask);
}
#elif defined(PC_FPU_ARM)
constexpr unsigned int kMask = 0x01C00000u;         /* FZ | RMode */
constexpr unsigned int kDefault = 0;                /* round to nearest, denormals kept */
constexpr unsigned int kGame = 0x01C00000u;         /* flush to zero, round toward zero */
inline unsigned int get()
{
    unsigned int v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v & kMask;
}
inline void set(unsigned int mode)
{
    unsigned int v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    v = (v & ~kMask) | (mode & kMask);
    __asm__ volatile("vmsr fpscr, %0" : : "r"(v));
}
#else
/* (another host - a development build: the default mode throughout) */
constexpr unsigned int kMask = 0, kDefault = 0, kGame = 0;
inline unsigned int get() { return 0; }
inline void set(unsigned int) {}
#endif
} // namespace detail

/* The calling thread in the game's mode (the EE's): scheduler.cpp, for
 * every game thread at its start. */
inline void enter_game_mode() { detail::set(detail::kGame); }

class DefaultFpuMode {
public:
    DefaultFpuMode()
    {
        saved_ = detail::get();
        detail::set(detail::kDefault);
    }
    ~DefaultFpuMode() { detail::set(saved_); }
    DefaultFpuMode(const DefaultFpuMode &) = delete;
    DefaultFpuMode &operator=(const DefaultFpuMode &) = delete;

    /* The caller's mode (rounding and denormal bits). */
    unsigned int saved() const { return saved_; }

private:
    unsigned int saved_ = 0;
};

/* Inside a DefaultFpuMode block: a call back into game code (a readback
 * callback) runs in the game's mode again, given as DefaultFpuMode::saved()
 * returned it. */
class ScopedFpuMode {
public:
    explicit ScopedFpuMode(unsigned int mode)
    {
        saved_ = detail::get();
        detail::set(mode);
    }
    ~ScopedFpuMode() { detail::set(saved_); }
    ScopedFpuMode(const ScopedFpuMode &) = delete;
    ScopedFpuMode &operator=(const ScopedFpuMode &) = delete;

private:
    unsigned int saved_ = 0;
};

} // namespace fpu
