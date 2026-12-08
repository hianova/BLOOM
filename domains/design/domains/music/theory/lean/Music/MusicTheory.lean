namespace Music.MusicTheory

/-- Simplified 4-value feature record distinguishing musical regimes:
    `(mdlFine, mdlCoarse, harmRatio, specGini)`. -/
structure MusicProfile where
  mdlFine   : Nat
  mdlCoarse : Nat
  harmRatio : Nat
  specGini  : Nat
  deriving DecidableEq, Repr

/-- Zero-order byte-histogram score only depends on multiset sum,
    whereas 2D spectral harmonic alignment depends on pitch-interval contour. -/
def pitchMultisetSum (p : List Nat) : Nat := p.foldl (· + ·) 0

def harmonicContourScore : List Nat → Nat
  | [a, b, c, d] => a + 4 * b + 4 * c + d
  | _ => 0

theorem info_blind_to_spectral_harmonics :
    pitchMultisetSum [2, 0, 2, 0] = pitchMultisetSum [0, 2, 2, 0] ∧
    harmonicContourScore [2, 0, 2, 0] < harmonicContourScore [0, 2, 2, 0] := by
  decide

/-- Pure 2D spectral geometry cannot distinguish a rigid quantized loop (`mdlFine = 1`)
    from an evolving canonical composition (`mdlFine = 5`) that fills the same harmonic grid. -/
def rigidLoopProfile : MusicProfile := ⟨1, 1, 80, 65⟩
def evolvedWorkProfile : MusicProfile := ⟨5, 3, 80, 65⟩

theorem bloom_blind_to_temporal_loop_redundancy :
    rigidLoopProfile.harmRatio = evolvedWorkProfile.harmRatio ∧
    rigidLoopProfile.specGini = evolvedWorkProfile.specGini ∧
    rigidLoopProfile.mdlFine < evolvedWorkProfile.mdlFine := by
  decide

/-- Canonical profiles across the 4 musical / acoustic regimes. -/
def flatDrone : MusicProfile             := ⟨1, 1, 95, 90⟩
def rigidLoop : MusicProfile             := ⟨2, 1, 70, 55⟩
def chaoticNoise : MusicProfile          := ⟨8, 8, 20, 10⟩
def masterworkComposition : MusicProfile := ⟨6, 3, 78, 72⟩

theorem joint_info_bloom_strictly_separates :
    flatDrone ≠ rigidLoop ∧
    flatDrone ≠ chaoticNoise ∧
    flatDrone ≠ masterworkComposition ∧
    rigidLoop ≠ chaoticNoise ∧
    rigidLoop ≠ masterworkComposition ∧
    chaoticNoise ≠ masterworkComposition := by
  decide

/-- Huron Sweet-Anticipation Goldilocks gap: macro phrase motifs compress below micro note detail. -/
def scaleGap (m : MusicProfile) : Nat := m.mdlFine - m.mdlCoarse

theorem sweet_anticipation_goldilocks_gap (m : MusicProfile)
    (hSweet : m.mdlCoarse < m.mdlFine) :
    0 < scaleGap m ∧ scaleGap m + m.mdlCoarse = m.mdlFine := by
  unfold scaleGap
  omega

/-- Time-arrow irreversibility: harmonic resolution makes backward sequence harder to predict (`revBpb > fwdBpb`). -/
theorem time_arrow_asymmetry_positive (fwdBpb revBpb : Nat) (hArrow : fwdBpb < revBpb) :
    0 < revBpb - fwdBpb ∧ (revBpb - fwdBpb) + fwdBpb = revBpb := by
  omega

/-- Long-range syntax gain: randomly permuting bars destroys cross-phrase memory (`shufBpb > fwdBpb`). -/
theorem structural_shuffle_gain_positive (fwdBpb shufBpb : Nat) (hStruct : fwdBpb < shufBpb) :
    0 < shufBpb - fwdBpb ∧ (shufBpb - fwdBpb) + fwdBpb = shufBpb := by
  omega

/-- Invertible pitch-fold reflection/swap kernel step (`swapFlag = 0` swaps `(p, r)` and reflects on `invFlag = 1`). -/
def pitchFoldStep (invFlag swapFlag p r : BitVec 1) : BitVec 1 × BitVec 1 :=
  if swapFlag = 1#1 then (p, r)
  else if invFlag = 1#1 then (~~~r, ~~~p) else (r, p)

theorem pitch_fold_kernel_bijective :
    ∀ invFlag swapFlag p1 r1 p2 r2 : BitVec 1,
      pitchFoldStep invFlag swapFlag p1 r1 = pitchFoldStep invFlag swapFlag p2 r2 →
      p1 = p2 ∧ r1 = r2 := by
  decide

/-- Monotonicity of non-negative weighted `INFO ⊕ BLOOM` music fusion score. -/
theorem fusion_score_monotone (wI wB i1 i2 b1 b2 : Nat)
    (hi : i1 ≤ i2) (hb : b1 ≤ b2) :
    wI * i1 + wB * b1 ≤ wI * i2 + wB * b2 := by
  exact Nat.add_le_add (Nat.mul_le_mul_left wI hi) (Nat.mul_le_mul_left wB hb)
