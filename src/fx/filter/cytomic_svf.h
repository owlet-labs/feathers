/*
 * sst-filters - A header-only collection of SIMD filter
 * implementations by the Surge Synth Team
 *
 * Copyright 2019-2025, various authors, as described in the GitHub
 * transaction log.
 *
 * sst-filters is released under the Gnu General Public Licens
 * version 3 or later. Some of the filters in this package
 * originated in the version of Surge open sourced in 2018.
 *
 * All source in sst-filters available at
 * https://github.com/surge-synthesizer/sst-filters
 */

/*
 * An important note on licensing. sst-filters is, by and large,
 * GPL3 code, but Andy kindly made his entire work on this filter
 * available to everyone, so this header file is available
 * for you to copy in an MIT licensed context. You will have to
 * implement your own FastTan SSE or use tanh below, but basically
 * go ahead and use it however you want, in the same spirit as Andy's
 * sharing the work.
 */

/*
 * FEATHERS' COPY (2026-09-24), taken under the MIT carve-out above from sst-filters'
 * include/sst/filters/CytomicSVF.h at the commit libs/sst-filters was pinned to
 * (98d2cb5ab6ac04463ead4cb207a1942a52b44764). The two notices above are the original's, kept
 * verbatim. What was changed, all of it mechanical, and nothing else:
 *   - the GPL "sst/basic-blocks/dsp/FastMath.h" include is replaced by Feathers' own
 *     "dsp/fast_math_approx.h", and `sst::basic_blocks::dsp::fasttan` / `fasttanSSE` by
 *     `feathers::dsp::fasttan` / `fasttanSSE` — the "implement your own FastTan SSE" the note asks for;
 *   - the SIMD_MM(x) / SIMD_M128 macros, which came from that GPL header's SIMD setup, are spelled
 *     out as the SSE2 intrinsics `_mm_x` / `__m128` they stood for (simde supplies them off x86);
 *   - the namespace is `feathers::fx::filter` rather than `sst::filters`, and the include guard
 *     is renamed to match;
 *   - CytomicSVFGainProfile's loop counter is size_t rather than int, because this header is now
 *     compiled as ours under -Wall -Werror (it was a SYSTEM include) and -Wsign-compare stops it.
 */

/*
 * WHICH TEXT APPLIES TO THIS FILE (added by Feathers; the two notices above are the original's and are unchanged).
 * This one file is used under the MIT carve-out in the second notice above, not under the GPL-3 text of the first:
 * that GPL-3 text describes the sst-filters library the file was taken from, whose other files are not in this
 * repository. Copyright in the filter belongs to its author and to the sst-filters contributors named in the first
 * notice; Feathers' own changes, listed in the paragraph above, are Owlet Records'. THIRD-PARTY-NOTICES.md
 * (section "Cytomic SVF") says the same and gives the MIT terms.
 */

#ifndef FEATHERS_FX_FILTER_CYTOMIC_SVF_H
#define FEATHERS_FX_FILTER_CYTOMIC_SVF_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cassert>
#include <complex>

#include <iostream>

// FEATHERS_FORCE_SIMDE takes the arm64 road on x86-64 too, so scripts/clang-preflight.sh compiles what macOS does.
#if !defined(FEATHERS_FORCE_SIMDE)                                                                 \
    && (defined(__SSE2__) || defined(_M_AMD64) || defined(_M_X64) ||                               \
        (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#include <emmintrin.h>
#else
#define SIMDE_ENABLE_NATIVE_ALIASES
#include "simde/x86/sse2.h"
#endif

#include "dsp/fast_math_approx.h"

#include <complex>

/*
 * An implementation of "Solving the continuous SVF equations using
 * trapezoidal integration and equivalent currents" by Andy Simper
 * @ cytomic
 *
 * https://cytomic.com/files/dsp/SvfLinearTrapOptimised2.pdf
 *
 * structured so you can do SSE-based parallel stereo and
 * with functions for each mode allowing minimal overhead
 *
 * Higher level functions like when to call the setCoeff
 * and how to run as a block are left as an exercise to the client of this
 * class. This is just the raw functions coded up.
 *
 * To use this in the filters++ or filters api, see the
 * re-implementation in CytomicSVFQuadForm
 */

namespace feathers::fx::filter
{

#define ADD(a, b) _mm_add_ps(a, b)
#define SUB(a, b) _mm_sub_ps(a, b)
#define DIV(a, b) _mm_div_ps(a, b)
#define MUL(a, b) _mm_mul_ps(a, b)
#define SETALL(a) _mm_set1_ps(a)

struct CytomicSVF
{
    __m128 ic1eq{_mm_setzero_ps()}, ic2eq{_mm_setzero_ps()};
    __m128 g, k, gk, a1, a2, a3, m0, m1, m2;

    __m128 oneSSE{SETALL(1.0)};
    __m128 negoneSSE{SETALL(-1.0)};
    __m128 twoSSE{SETALL(2.0)};
    __m128 negtwoSSE{SETALL(-2.0)};

    enum struct Mode : uint32_t
    {
        Lowpass,
        Highpass,
        Bandpass,
        Notch,
        Peak,
        Allpass,
        Bell,
        LowShelf,
        HighShelf
    };

    /*
     * Mode per above
     * freq is frequency in Hz
     * Resonance is 0...1 resonance
     * srInv is the inverse sample rate
     * bellShelfAmp is only used in Bell/LowShelf/HighShelf for the amplitude.
     * The Cytomic documents use 10^db/40 scale, but here we assume the pow() happens
     * outside throught some other means
     */
    void setCoeff(Mode mode, float freq, float res, float srInv, float bellShelfAmp = 1.f)
    {
        auto conorm = std::clamp(freq * srInv, 0.f, 0.499f); // stable until nyquist
        res = std::clamp(res, 0.f, 0.98f);
        bellShelfAmp = std::max(bellShelfAmp, 0.001f);

        g = SETALL(feathers::dsp::fasttan(M_PI * conorm));
        k = SETALL(2.0 - 2 * res);

        if (mode == Mode::Bell)
        {
            k = DIV(k, SETALL(bellShelfAmp));
        }
        setCoeffPostGK(mode, SETALL(bellShelfAmp));
    }

    void setCoeff(Mode mode, float freqL, float freqR, float resL, float resR, float srInv,
                  float bellShelfAmpL, float bellShelfAmpR)
    {
        auto coL = M_PI * std::clamp(freqL * srInv, 0.f, 0.499f); // stable until Nyquist
        auto coR = M_PI * std::clamp(freqR * srInv, 0.f, 0.499f); // stable until Nyquist
        g = feathers::dsp::fasttanSSE(_mm_set_ps(0, 0, coR, coL));
        auto res =
            _mm_set_ps(0, 0, std::clamp(resR, 0.f, 0.98f), std::clamp(resL, 0.f, 0.98f));

        auto bellShelfAmp =
            _mm_set_ps(0, 0, std::max(bellShelfAmpR, 0.001f), std::max(bellShelfAmpL, 0.001f));

        k = SUB(twoSSE, MUL(twoSSE, res));
        if (mode == Mode::Bell)
        {
            k = DIV(k, bellShelfAmp);
        }
        setCoeffPostGK(mode, bellShelfAmp);
    }

    /*
     * As above but with a distinct mode per SIMD lane. freq / res / bellShelfAmp
     * are shared across the four lanes; only the output mixing (and the Bell k
     * remap) varies per lane. Handy when you want, say, lowpass and highpass
     * running in parallel off the same cutoff (see LinkwitzRiley.h).
     */
    void setCoeff(std::array<Mode, 4> mode, float freq, float res, float srInv,
                  float bellShelfAmp = 1.f)
    {
        auto conorm = std::clamp(freq * srInv, 0.f, 0.499f); // stable until nyquist
        res = std::clamp(res, 0.f, 0.98f);
        bellShelfAmp = std::max(bellShelfAmp, 0.001f);

        g = SETALL(feathers::dsp::fasttan(M_PI * conorm));

        auto kbase = 2.0f - 2.f * res;
        float kl alignas(16)[4];
        for (int i = 0; i < 4; ++i)
            kl[i] = (mode[i] == Mode::Bell) ? kbase / bellShelfAmp : kbase;
        k = _mm_set_ps(kl[3], kl[2], kl[1], kl[0]);

        setCoeffPostGK(mode, SETALL(bellShelfAmp));
    }

    /*
     * PER-LANE corner, resonance, gain AND mode (stereo modulation, Feathers 2026-10-04). The lanes are whatever
     * the caller says they are — MultimodeFilter's are {type L, type R, partner L, partner R}. g is the SSE
     * approximant over the four corners; k is 2 - 2·res per lane, divided by that lane's gain for a Bell lane.
     */
    void setCoeff(std::array<Mode, 4> mode, std::array<float, 4> freq, std::array<float, 4> res, float srInv,
                  std::array<float, 4> bellShelfAmp)
    {
        float co alignas(16)[4];
        float kl alignas(16)[4];
        float al alignas(16)[4];
        for (int i = 0; i < 4; ++i)
        {
            co[i] = static_cast<float>(M_PI * std::clamp(freq[i] * srInv, 0.f, 0.499f));
            al[i] = std::max(bellShelfAmp[i], 0.001f);
            const float kbase = 2.0f - 2.f * std::clamp(res[i], 0.f, 0.98f);
            kl[i] = (mode[i] == Mode::Bell) ? kbase / al[i] : kbase;
        }
        g = feathers::dsp::fasttanSSE(_mm_load_ps(co));
        k = _mm_load_ps(kl);
        setCoeffPostGK(mode, _mm_load_ps(al));
    }

    // quad version for use in the shepard phaser. Somewhat simplified to save a couple cycles
    // but easy to expand to match the mono/stereo versions if we ever want to.
    void setCoeffQuadBandpass(float *freq, float res, float srInv)
    {
        float co[4];
        for (int i = 0; i < 4; i++)
        {
            co[i] = std::clamp(freq[i] * srInv, 0.f, 0.499f);
        }
        g = feathers::dsp::fasttanSSE(
            MUL(SETALL(M_PI), _mm_set_ps(co[3], co[2], co[1], co[0])));
        k = SUB(twoSSE, MUL(twoSSE, _mm_set1_ps(std::clamp(res, 0.f, 0.98f))));
        gk = ADD(g, k);
        a1 = DIV(oneSSE, ADD(oneSSE, MUL(g, gk)));
        a2 = MUL(g, a1);
        a3 = MUL(g, a2);
        m0 = _mm_setzero_ps();
        m1 = oneSSE;
        m2 = _mm_setzero_ps();
    }

    void setCoeffPostGK(Mode mode, __m128 bellShelfSSE)
    {
        gk = ADD(g, k);
        a1 = DIV(oneSSE, ADD(oneSSE, MUL(g, gk)));
        a2 = MUL(g, a1);
        a3 = MUL(g, a2);

        switch (mode)
        {
        case Mode::Lowpass:
            m0 = _mm_setzero_ps();
            m1 = _mm_setzero_ps();
            m2 = oneSSE;
            break;
        case Mode::Bandpass:
            m0 = _mm_setzero_ps();
            m1 = oneSSE;
            m2 = _mm_setzero_ps();
            break;
        case Mode::Highpass:
            m0 = oneSSE;
            m1 = SUB(_mm_setzero_ps(), k);
            m2 = negoneSSE;
            break;
        case Mode::Notch:
            m0 = oneSSE;
            m1 = SUB(_mm_setzero_ps(), k);
            m2 = _mm_setzero_ps();
            break;
        case Mode::Peak:
            m0 = oneSSE;
            m1 = SUB(_mm_setzero_ps(), k);
            m2 = negtwoSSE;
            break;
        case Mode::Allpass:
            m0 = oneSSE;
            m1 = MUL(negtwoSSE, k);
            m2 = _mm_setzero_ps();
            break;
        case Mode::Bell:
        {
            // auto A = bellShelfSSE;
            m0 = oneSSE;
            m1 = MUL(k, SUB(MUL(bellShelfSSE, bellShelfSSE), oneSSE));
            m2 = _mm_setzero_ps();
        }
        break;
        case Mode::LowShelf:
        {
            m0 = oneSSE;
            m1 = MUL(k, SUB(bellShelfSSE, oneSSE));
            m2 = SUB(MUL(bellShelfSSE, bellShelfSSE), oneSSE);
        }
        break;
        case Mode::HighShelf:
        {
            m0 = MUL(bellShelfSSE, bellShelfSSE);
            m1 = MUL(MUL(k, SUB(oneSSE, bellShelfSSE)), bellShelfSSE);
            m2 = SUB(oneSSE, MUL(bellShelfSSE, bellShelfSSE));
        }
        break;
        default:
            m0 = _mm_setzero_ps();
            m1 = _mm_setzero_ps();
            m2 = _mm_setzero_ps();
            break;
        }
    }

    // Per-lane mode companion to the single-mode setCoeffPostGK above. g/k must
    // already be set (k may differ per lane, e.g. the Bell remap). Only the
    // m0/m1/m2 output mix varies between lanes; a1/a2/a3 follow from g/k as usual.
    void setCoeffPostGK(std::array<Mode, 4> mode, __m128 bellShelfSSE)
    {
        gk = ADD(g, k);
        a1 = DIV(oneSSE, ADD(oneSSE, MUL(g, gk)));
        a2 = MUL(g, a1);
        a3 = MUL(g, a2);

        float kl alignas(16)[4], al alignas(16)[4];
        _mm_store_ps(kl, k);
        _mm_store_ps(al, bellShelfSSE);

        float l0[4], l1[4], l2[4];
        for (int i = 0; i < 4; ++i)
        {
            auto kv = kl[i];
            auto A = al[i];
            switch (mode[i])
            {
            case Mode::Lowpass:
                l0[i] = 0;
                l1[i] = 0;
                l2[i] = 1;
                break;
            case Mode::Bandpass:
                l0[i] = 0;
                l1[i] = 1;
                l2[i] = 0;
                break;
            case Mode::Highpass:
                l0[i] = 1;
                l1[i] = -kv;
                l2[i] = -1;
                break;
            case Mode::Notch:
                l0[i] = 1;
                l1[i] = -kv;
                l2[i] = 0;
                break;
            case Mode::Peak:
                l0[i] = 1;
                l1[i] = -kv;
                l2[i] = -2;
                break;
            case Mode::Allpass:
                l0[i] = 1;
                l1[i] = -2 * kv;
                l2[i] = 0;
                break;
            case Mode::Bell:
                l0[i] = 1;
                l1[i] = kv * (A * A - 1);
                l2[i] = 0;
                break;
            case Mode::LowShelf:
                l0[i] = 1;
                l1[i] = kv * (A - 1);
                l2[i] = A * A - 1;
                break;
            case Mode::HighShelf:
                l0[i] = A * A;
                l1[i] = A * kv * (1 - A);
                l2[i] = 1 - A * A;
                break;
            default:
                l0[i] = 0;
                l1[i] = 0;
                l2[i] = 0;
                break;
            }
        }
        m0 = _mm_set_ps(l0[3], l0[2], l0[1], l0[0]);
        m1 = _mm_set_ps(l1[3], l1[2], l1[1], l1[0]);
        m2 = _mm_set_ps(l2[3], l2[2], l2[1], l2[0]);
    }

    void fetchCoeffs(const CytomicSVF &that)
    {
        g = that.g;
        k = that.k;
        gk = that.gk;
        a1 = that.a1;
        a2 = that.a2;
        a3 = that.a3;
        da1 = that.da1;
        da2 = that.da2;
        da3 = that.da3;
        m0 = that.m0;
        m1 = that.m1;
        m2 = that.m2;
    }

    static void step(CytomicSVF &that, float &V)
    {
        auto vin = _mm_set_ps(0, 0, 0, V);
        auto res = stepSSE(that, vin);
        float r4 alignas(16)[4];
        _mm_store_ps(r4, res);
        V = r4[0];
    }

    static void step(CytomicSVF &that, float &L, float &R)
    {
        auto vin = _mm_set_ps(0, 0, R, L);
        auto res = stepSSE(that, vin);
        float r4 alignas(16)[4];
        _mm_store_ps(r4, res);
        L = r4[0];
        R = r4[1];
    }

    static void step(CytomicSVF &that, float &A, float &B, float &C, float &D)
    {
        auto vin = _mm_set_ps(D, C, B, A);
        auto res = stepSSE(that, vin);
        float r4 alignas(16)[4];
        _mm_store_ps(r4, res);
        A = r4[0];
        B = r4[1];
        C = r4[2];
        D = r4[3];
    }

    static __m128 stepSSE(CytomicSVF &that, __m128 vin)
    {
        // v3 = v0 - ic2eq
        auto v3 = SUB(vin, that.ic2eq);

        // v1 = a1 * ic1eq + a2 * v3
        auto v1 = ADD(MUL(that.a1, that.ic1eq), MUL(that.a2, v3));

        // v2 = ic2eq + a2 * ic1eq + a3 * v3
        auto v2 = ADD(that.ic2eq, ADD(MUL(that.a2, that.ic1eq), MUL(that.a3, v3)));

        // ic1eq = 2 * v1 - ic1eq
        that.ic1eq = SUB(MUL(that.twoSSE, v1), that.ic1eq);

        // ic2eq = 2 * v2 - ic2eq
        that.ic2eq = SUB(MUL(that.twoSSE, v2), that.ic2eq);

        // (m0 * input) + ((m1 * v1) + (m2 * v2))
        return ADD(MUL(that.m0, vin), ADD(MUL(that.m1, v1), MUL(that.m2, v2)));
    }

    /*
     * Process across a block with smoothing
     */
    __m128 da1, da2, da3;
    __m128 dm0, dm1, dm2;
    bool firstBlock{true};

    template <int blockSize>
    void setCoeffForBlock(Mode mode, float freq, float res, float srInv, float bellShelfAmp = 1.f)
    {
        // Preserve the prior values
        __m128 a1_prior = a1;
        __m128 a2_prior = a2;
        __m128 a3_prior = a3;

        __m128 m0_prior = m0;
        __m128 m1_prior = m1;
        __m128 m2_prior = m2;

        // calculate the new values
        setCoeff(mode, freq, res, srInv, bellShelfAmp);

        // If its the first time around snap them
        if (firstBlock)
        {
            a1_prior = a1;
            a2_prior = a2;
            a3_prior = a3;
            m0_prior = m0;
            m1_prior = m1;
            m2_prior = m2;
            firstBlock = false;
        }

        // then for each one calculate the change across the block
        static constexpr float obsf = 1.f / blockSize;
        auto obs = SETALL(obsf);

        // and set the changeup, and reset as to the prior value so we move in the block
        da1 = MUL(SUB(a1, a1_prior), obs);
        a1 = a1_prior;

        da2 = MUL(SUB(a2, a2_prior), obs);
        a2 = a2_prior;

        da3 = MUL(SUB(a3, a3_prior), obs);
        a3 = a3_prior;

        dm0 = MUL(SUB(m0, m0_prior), obs);
        m0 = m0_prior;

        dm1 = MUL(SUB(m1, m1_prior), obs);
        m1 = m1_prior;

        dm2 = MUL(SUB(m2, m2_prior), obs);
        m2 = m2_prior;
    }

    // it's a bit annoying this is a copy but I am sure a clever future me will do better
    template <int blockSize>
    void setCoeffForBlock(Mode mode, float freqL, float freqR, float resL, float resR, float srInv,
                          float bellShelfAmpL, float bellShelfAmpR)
    {
        __m128 a1_prior = a1;
        __m128 a2_prior = a2;
        __m128 a3_prior = a3;

        __m128 m0_prior = m0;
        __m128 m1_prior = m1;
        __m128 m2_prior = m2;

        setCoeff(mode, freqL, freqR, resL, resR, srInv, bellShelfAmpL, bellShelfAmpR);

        if (firstBlock)
        {
            a1_prior = a1;
            a2_prior = a2;
            a3_prior = a3;
            m0_prior = m0;
            m1_prior = m1;
            m2_prior = m2;
            firstBlock = false;
        }

        static constexpr float obsf = 1.f / blockSize;
        auto obs = SETALL(obsf);

        da1 = MUL(SUB(a1, a1_prior), obs);
        a1 = a1_prior;

        da2 = MUL(SUB(a2, a2_prior), obs);
        a2 = a2_prior;

        da3 = MUL(SUB(a3, a3_prior), obs);
        a3 = a3_prior;

        dm0 = MUL(SUB(m0, m0_prior), obs);
        m0 = m0_prior;

        dm1 = MUL(SUB(m1, m1_prior), obs);
        m1 = m1_prior;

        dm2 = MUL(SUB(m2, m2_prior), obs);
        m2 = m2_prior;
    }

    // it's a bit annoying this is another copy but hey whatcha gonna do
    template <int blockSize> void setCoeffForBlockQuadBandpass(float *freq, float res, float srInv)
    {
        __m128 a1_prior = a1;
        __m128 a2_prior = a2;
        __m128 a3_prior = a3;

        __m128 m0_prior = m0;
        __m128 m1_prior = m1;
        __m128 m2_prior = m2;

        setCoeffQuadBandpass(freq, res, srInv);

        if (firstBlock)
        {
            a1_prior = a1;
            a2_prior = a2;
            a3_prior = a3;
            m0_prior = m0;
            m1_prior = m1;
            m2_prior = m2;
            firstBlock = false;
        }

        static constexpr float obsf = 1.f / blockSize;
        auto obs = SETALL(obsf);

        da1 = MUL(SUB(a1, a1_prior), obs);
        a1 = a1_prior;

        da2 = MUL(SUB(a2, a2_prior), obs);
        a2 = a2_prior;

        da3 = MUL(SUB(a3, a3_prior), obs);
        a3 = a3_prior;

        dm0 = MUL(SUB(m0, m0_prior), obs);
        m0 = m0_prior;

        dm1 = MUL(SUB(m1, m1_prior), obs);
        m1 = m1_prior;

        dm2 = MUL(SUB(m2, m2_prior), obs);
        m2 = m2_prior;
    }

    template <int blockSize> void retainCoeffForBlock()
    {
        da1 = _mm_setzero_ps();
        da2 = _mm_setzero_ps();
        da3 = _mm_setzero_ps();
        dm0 = _mm_setzero_ps();
        dm1 = _mm_setzero_ps();
        dm2 = _mm_setzero_ps();
    }

    void processBlockStep(float &A, float &B, float &C, float &D)
    {
        step(*this, A, B, C, D);
        a1 = ADD(a1, da1);
        a2 = ADD(a2, da2);
        a3 = ADD(a3, da3);
        m1 = ADD(m1, dm1);
        m2 = ADD(m2, dm2);
        m0 = ADD(m0, dm0);
    }

    void processBlockStep(float &L, float &R)
    {
        step(*this, L, R);
        a1 = ADD(a1, da1);
        a2 = ADD(a2, da2);
        a3 = ADD(a3, da3);
        m1 = ADD(m1, dm1);
        m2 = ADD(m2, dm2);
        m0 = ADD(m0, dm0);
    }

    void processBlockStep(float &L)
    {
        step(*this, L);
        a1 = ADD(a1, da1);
        a2 = ADD(a2, da2);
        a3 = ADD(a3, da3);
        m1 = ADD(m1, dm1);
        m2 = ADD(m2, dm2);
        m0 = ADD(m0, dm0);
    }

    template <int blockSize>
    void processBlockQuad(const float *const in, float *outA, float *outB, float *outC, float *outD)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            outA[i] = in[i];
            outB[i] = in[i];
            outC[i] = in[i];
            outD[i] = in[i];
            processBlockStep(outA[i], outB[i], outC[i], outD[i]);
        }
    }

    template <int blockSize>
    void processBlock(const float *const inL, const float *const inR, float *outL, float *outR)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            outL[i] = inL[i];
            outR[i] = inR[i];
            processBlockStep(outL[i], outR[i]);
        }
    }

    template <int blockSize> void processBlock(const float *const inL, float *outL)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            outL[i] = inL[i];
            processBlockStep(outL[i]);
        }
    }

    void init()
    {
        ic1eq = _mm_setzero_ps();
        ic2eq = _mm_setzero_ps();
    }

#undef ADD
#undef SUB
#undef DIV
#undef MUL
#undef SETALL
};

/**
 * CytomicSVFGainAt returns the linear amplitude gain for a given mode cutoff res amp at a given
 * frequency. It is based on the complex analytic formulas in the above referenced PDF at page 12
 * (for the non-shelf-bell ones) and beyond (for bell shelf)
 *
 * @param mode
 * @param cutoff
 * @param res
 * @param bellShelfAmp
 * @param atFrequency
 * @return
 */
inline float CytomicSVFGainAt(CytomicSVF::Mode mode, float cutoff, float res, float bellShelfAmp,
                              float atFrequency)
{
    double srInv = 1.0 / 48000;

    auto c = cutoff * srInv;

    double g = tan(M_PI * c);
    std::complex<double> ic(0, 1);
    auto z = exp(2.0 * M_PI * ic * (double)atFrequency * srInv);
    auto k = 2 - 2 * res;

    // read as "z plus 1 squared", "z minus one quared" and "minus one plus z squared"
    auto zp1_sqrd = (1. + z) * (1. + z);
    auto zm1_sqrd = (-1. + z) * (-1. + z);
    auto m1p_zsqrd = (-1. + z * z);
    std::complex<double> resC;

    switch (mode)
    {
    case CytomicSVF::Mode::Lowpass:
    {
        auto num = g * g * zp1_sqrd;
        auto den = zm1_sqrd + g * g * zp1_sqrd + g * k * m1p_zsqrd;
        resC = num / den;
    }
    break;
    case CytomicSVF::Mode::Bandpass:
    {
        auto num = g * m1p_zsqrd;
        auto den = zm1_sqrd + g * g * zp1_sqrd + g * k * m1p_zsqrd;
        resC = num / den;
    }
    break;
    case CytomicSVF::Mode::Highpass:
    {
        auto num = zm1_sqrd;
        auto den = zm1_sqrd + g * g * zp1_sqrd + g * k * m1p_zsqrd;
        resC = num / den;
    }
    break;
    case CytomicSVF::Mode::Notch:
    {
        auto num = zm1_sqrd + g * g * zp1_sqrd;
        auto den = zm1_sqrd + g * g * zp1_sqrd + g * k * m1p_zsqrd;
        resC = num / den;
    }
    break;
    case CytomicSVF::Mode::Peak:
    {
        auto n1 = (1.0 + g + (g - 1.0) * z);
        auto n2 = (-1.0 + g + z + g * z);
        auto num = n1 * n2;
        auto den = zm1_sqrd + g * g * zp1_sqrd + g * k * m1p_zsqrd;
        resC = num / den;
    }
    break;
    case CytomicSVF::Mode::Allpass:
    {
        resC = {1.0, 0.0};
    }
    break;
    case CytomicSVF::Mode::Bell:
    {
        double A = bellShelfAmp;
        auto m0 = 1.0;
        auto m1 = (-1 + A * A) * k / A;
        auto num = g * k * m0 * (-1. + z * z) +
                   A * (g * (1. + z) * (m1 * (-1. + z)) + m0 * (zm1_sqrd + g * g * zp1_sqrd));
        auto den = g * k * m1p_zsqrd + A * (zm1_sqrd + g * g * zp1_sqrd);
        resC = num / den;
    }
    break;
    case CytomicSVF::Mode::LowShelf:
    {
        double A = bellShelfAmp;

        auto m0 = 1.0;
        auto m1 = (-1 + A) * k;
        auto m2 = -1 + A * A;
        auto num = A * m0 * zm1_sqrd + g * g * (m0 + m2) * zp1_sqrd +
                   std::sqrt(A) * g * (k * m0 + m1) * m1p_zsqrd;
        auto den = A * zm1_sqrd + g * g * zp1_sqrd + std::sqrt(A) * g * k * m1p_zsqrd;
        resC = num / den;
    }
    break;
    case CytomicSVF::Mode::HighShelf:
    {
        double A = bellShelfAmp;
        auto sqrtA = std::sqrt(A);

        auto m0 = A * A;
        auto m1 = -(-1 + A) * A * k;
        auto m2 = 1 - A * A;

        auto np1 = sqrtA * g * (1. + z);
        auto np2 = m1 * (-1. + z) + sqrtA * g * m2 * (1. + z);
        auto np3 = zm1_sqrd + A * g * g * zp1_sqrd + sqrtA * g * k * m1p_zsqrd;
        auto num = np1 * np2 + m0 * np3;
        auto den = zm1_sqrd + A * g * g * zp1_sqrd + sqrtA * g * k * m1p_zsqrd;

        resC = num / den;
    }
    break;
    }

    return std::abs(resC);
}

/**
 * This is a convenience function to give you an entire curve worth over a reasonable frequency
 * bound with the frequencies log spaced. You know, just feed this to a juce::Path and paint type
 * thing, probably with a log on the gain result.
 *
 * @param mode
 * @param cutoff
 * @param res
 * @param bellShelfAmp
 * @param freqOut
 * @param gainOut
 * @param N
 */
inline void CytomicSVFGainProfile(CytomicSVF::Mode mode, float cutoff, float res,
                                  float bellShelfAmp, float *freqOut, float *gainOut, size_t N)
{
    auto loFreq = 10.f;
    auto hiFreq = 15000;
    auto dFreq = (hiFreq - loFreq);

    for (size_t i = 0; i < N; ++i)
    {
        auto n2 = std::pow(2.0, i * 1.0 / (N - 1));
        auto freq = loFreq + (n2 - 1) * dFreq;

        freqOut[i] = freq;
        gainOut[i] = CytomicSVFGainAt(mode, cutoff, res, bellShelfAmp, freq);
    }
}
} // namespace feathers::fx::filter

#endif // FEATHERS_FX_FILTER_CYTOMIC_SVF_H
