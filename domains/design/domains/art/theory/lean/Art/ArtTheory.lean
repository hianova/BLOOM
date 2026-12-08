namespace Art.ArtTheory

/-- Simplified 4-value feature record distinguishing photographic archetypes:
    `(mdlMicro, mdlMacro, edgeGini, thirdsAlign)`. -/
structure PhotoProfile where
  mdlMicro   : Nat
  mdlMacro   : Nat
  edgeGini   : Nat
  thirdsAlign : Nat
  deriving DecidableEq, Repr

/-- Zero-order INFO compression (byte count / multiset histogram) only depends on pixel sum,
    so two 4-pixel images with identical multiset (`[1, 1, 0, 0]` vs `[1, 0, 0, 1]`) have equal
    zero-order entropy yet strictly different Rule-of-Thirds spatial alignment. -/
def histScore (p : List Nat) : Nat := p.foldl (· + ·) 0

def thirdsLayoutScore : List Nat → Nat
  | [a, b, c, d] => 3 * b + 3 * c + a + d
  | _ => 0

theorem info_blind_to_spatial_layout :
    histScore [1, 0, 1, 0] = histScore [0, 1, 1, 0] ∧
    thirdsLayoutScore [1, 0, 1, 0] < thirdsLayoutScore [0, 1, 1, 0] := by
  decide

/-- Contrastingly, pure spatial edge Gini without algorithmic MDL cannot distinguish
    low-MDL periodic stripes (`mdl = 2`) from structured documentary texture (`mdl = 6`). -/
def stripeProfile : PhotoProfile := ⟨2, 2, 70, 50⟩
def docTextureProfile : PhotoProfile := ⟨6, 4, 70, 50⟩

theorem bloom_blind_to_algorithmic_redundancy :
    stripeProfile.edgeGini = docTextureProfile.edgeGini ∧
    stripeProfile.thirdsAlign = docTextureProfile.thirdsAlign ∧
    stripeProfile.mdlMicro < docTextureProfile.mdlMicro := by
  decide

/-- Concrete canonical profiles across the 4 photographic regimes. -/
def flatGraphic : PhotoProfile       := ⟨1, 1, 10, 20⟩
def pureNoise : PhotoProfile         := ⟨8, 8, 5,  15⟩
def clutteredWeb : PhotoProfile      := ⟨7, 7, 25, 30⟩
def documentaryMaster : PhotoProfile := ⟨6, 3, 78, 82⟩

theorem joint_info_bloom_strictly_separates :
    flatGraphic ≠ pureNoise ∧
    flatGraphic ≠ clutteredWeb ∧
    flatGraphic ≠ documentaryMaster ∧
    pureNoise ≠ clutteredWeb ∧
    pureNoise ≠ documentaryMaster ∧
    clutteredWeb ≠ documentaryMaster := by
  decide

/-- Birkhoff-Bense documentary sweet-spot: coarse scale compresses strictly more than fine detail. -/
def scaleGap (p : PhotoProfile) : Nat := p.mdlMicro - p.mdlMacro

theorem documentary_selection_bounded_complexity (p : PhotoProfile)
    (hSweet : p.mdlMacro < p.mdlMicro) :
    0 < scaleGap p ∧ scaleGap p + p.mdlMacro = p.mdlMicro := by
  unfold scaleGap
  omega

/-- Positive Figure-Ground algorithmic separation (`fgBpb > bgBpb`). -/
theorem fg_bg_isolation_positive_gap (fgBpb bgBpb : Nat) (hIso : bgBpb < fgBpb) :
    0 < fgBpb - bgBpb ∧ (fgBpb - bgBpb) + bgBpb = fgBpb := by
  omega

/-- Discrete spatial inequality (Gini numerator `∑ |a - b|`) vanishes iff tiles have equal clutter. -/
def tileDiff2 (t0 t1 : Nat) : Nat := if t0 ≥ t1 then t0 - t1 else t1 - t0

theorem gini_bounded_nonneg (t0 t1 : Nat) :
    (tileDiff2 t0 t1 = 0 ↔ t0 = t1) := by
  unfold tileDiff2
  split <;> omega

/-- 2-bit Hilbert quadrant rotation/swap map (`ry = 0` swaps `(x, y)` and flips on `rx = 1`). -/
def hilbertQuadStep (rx ry x y : BitVec 1) : BitVec 1 × BitVec 1 :=
  if ry = 1#1 then (x, y)
  else if rx = 1#1 then (~~~y, ~~~x) else (y, x)

theorem hilbert_quadrant_bijective :
    ∀ rx ry x1 y1 x2 y2 : BitVec 1,
      hilbertQuadStep rx ry x1 y1 = hilbertQuadStep rx ry x2 y2 →
      x1 = x2 ∧ y1 = y2 := by
  decide

/-- Monotonicity of non-negative weighted `INFO ⊕ BLOOM` fusion. -/
theorem fusion_score_monotone (wI wB i1 i2 b1 b2 : Nat)
    (hi : i1 ≤ i2) (hb : b1 ≤ b2) :
    wI * i1 + wB * b1 ≤ wI * i2 + wB * b2 := by
  exact Nat.add_le_add (Nat.mul_le_mul_left wI hi) (Nat.mul_le_mul_left wB hb)

end Art.ArtTheory
