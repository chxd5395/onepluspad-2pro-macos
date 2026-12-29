// SPDX-License-Identifier: BSD-2-Clause-Patent
// The composed location-9 white-point matrix (True Tone and Night Shift) and independent brightness correction on 27.3.
// The matrix is for linear light: the pipes' UCSC applies it (DpuUcsc.h). The correction scales the captured base PCC.
#pragma once
#include "DpuUcsc.h"

namespace sm8750dpu::pcc {

// SM8750 DPU 12.0 wires LM0..3 to DSPP0..3 and leaves LM4..7 without a DSPP
// (linux-sm8750 erhai-v1.0.2 dpu_12_0_sm8750.h:142-224). Unlike Linux dpu_crtc.c:894-912,
// which skips mixers without a DSPP, require every active LM on the panel path to have one
// so Night Shift never tints only part of the panel.
inline bool validPanelDspps(const LivePath &p) { return p.ok && p.dspps != 0 && p.dspps == p.lms; }

class NightShift {
 public:
  enum class Input { invalid, blank, accepted };

  Input setMatrix(const uint64_t raw[9])
  {
    const Decoded d = decodeS3132(raw, false);
    if (!d.ok) return Input::invalid;
    bool blank = true, identityInput = true;
    for (unsigned k = 0; k < 9; ++k) {
      blank &= raw[k] == 0;
      identityInput &= raw[k] == (k % 4 == 0 ? 1ull << 32 : 0);
    }
    // M1 observed zero matrices around display blanking. A zero matrix would black out the panel.
    if (blank) return Input::blank;
    // Live OPD2413 logs (#592) showed corebrightnessd sends exact identity when True Tone (Harmony)
    // and Night Shift (BLR) are both OFF, and ramps location 9 during LoginWindow boot. Apply the
    // composed matrix directly so neither a mid-ramp frame nor True Tone locks a wrong baseline.
    matrix_ = identityInput ? identity() : d.m;
    if (identityInput) correction_ = kOne;
    return Input::accepted;
  }

  void setCorrection(uint32_t gain) { correction_ = gain; }
  bool neutral() const { return isIdentity(matrix_) && correction_ == kOne; }

  ucsc::Words ucsc() const { return isIdentity(matrix_) ? ucsc::Words{} : ucsc::words(matrix_); }
  bool corrects() const { return correction_ != kOne; }

  Matrix corrected(const Matrix &base) const
  {
    Matrix m = base;
    for (auto &row : m.m)
      for (int32_t &q : row) {
        const int64_t scaled = int64_t(q) * correction_;
        const int64_t rounded = (scaled + (scaled >= 0 ? kOne / 2 : -kOne / 2)) / kOne;
        q = int32_t(rounded > 4 * kOne ? 4 * kOne : rounded < -4 * kOne ? -4 * kOne : rounded);
      }
    return m;
  }

 private:
  Matrix matrix_ = identity();
  uint32_t correction_ = kOne;
};

struct PanelPcc {
  unsigned dspps = 0;
  Program dspp[kDsppCount]{};
  ucsc::Words ucsc{};
};

inline bool same(const PanelPcc &a, const PanelPcc &b)
{
  if (a.dspps != b.dspps || a.ucsc != b.ucsc) return false;
  for (unsigned d = 0; d < kDsppCount; ++d) {
    if (!((a.dspps >> d) & 1u)) continue;
    if (a.dspp[d].enabled != b.dspp[d].enabled) return false;
    for (unsigned o = 0; o < 3; ++o)
      for (unsigned i = 0; i < 3; ++i)
        if (a.dspp[d].words.w[o][i] != b.dspp[d].words.w[o][i]) return false;
  }
  return true;
}

template <class Io>
bool capturePanelPcc(Io &io, const LivePath &p, PanelPcc &base)
{
  if (!validPanelDspps(p)) return false;
  PanelPcc captured{};
  captured.dspps = p.dspps;
  for (unsigned d = 0; d < kDsppCount; ++d) {
    if (!((p.dspps >> d) & 1u)) continue;
    Program &program = captured.dspp[d];
    program.enabled = io.rd(pccReg(d, 0)) & 1u;
    // Enabling PCC could activate offsets left in a bypassed block.
    if (!program.enabled && (io.rd(pccReg(d, 4)) || io.rd(pccReg(d, 8)) || io.rd(pccReg(d, 12)))) return false;
    for (unsigned o = 0; o < 3; ++o)
      for (unsigned i = 0; i < 3; ++i)
        program.words.w[o][i] = io.rd(pccReg(d, kPccCoef[o][i])) & kPccWordMask;
  }
  base = captured;
  return true;
}

inline PanelPcc nightShiftPrograms(const PanelPcc &base, const NightShift &state)
{
  PanelPcc result = base;
  result.ucsc = state.ucsc();
  if (!state.corrects()) return result;
  for (unsigned d = 0; d < kDsppCount; ++d) {
    if (!((base.dspps >> d) & 1u)) continue;
    Matrix baseMatrix = identity();
    if (base.dspp[d].enabled) {
      for (unsigned o = 0; o < 3; ++o)
        for (unsigned i = 0; i < 3; ++i)
          baseMatrix.m[o][i] = pccSignedQ15(base.dspp[d].words.w[o][i]) * 2;
    }
    result.dspp[d] = {pccWords(state.corrected(baseMatrix), true), true};
  }
  return result;
}

struct NightShiftApply {
  Apply result;
  ucsc::Staged pipes;
  bool attempted = false, restored = false;
};

template <class Io>
NightShiftApply updateNightShift(Io &io, const LivePath &path, const PanelPcc &wanted, PanelPcc &last, bool replay)
{
  NightShiftApply update;
  if (!validPanelDspps(path) || path.dspps != wanted.dspps || (!replay && same(wanted, last))) return update;
  const auto put = [&](const PanelPcc &c) {
    update.pipes = ucsc::stage(io, unsigned(path.ctl), c.ucsc);
    Apply a;
    if (update.pipes.refused) {
      a.why = "a UCSC store was refused";
      return a;
    }
    a = applyPrograms(io, path, c.dspp, update.pipes.flush);
    if (a.ok && !ucsc::holds(io, update.pipes, c.ucsc)) {
      a.ok = false;
      a.why = "a UCSC control word did not read back";
    }
    return a;
  };
  update.attempted = true;
  update.result = put(wanted);
  if (update.result.ok) last = wanted;
  else update.restored = put(last).ok;
  return update;
}

}  // namespace sm8750dpu::pcc
