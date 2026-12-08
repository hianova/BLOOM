# MUSIC — Algorithmic Information Theory (`INFO`) × Metal 3 Time-Frequency Field (`BLOOM`)

Dual-track, debiased, and formally certified study of musical structure across **Symbolic MIDI Scores** (zero mix/microphone leakage) and **Debiased Real Audio** (`16kHz` mono `16.384s`, `80Hz–6kHz` bandpass, `-18 LUFS`), comparing 1D **Algorithmic MDL / Context-Mixing (`INFO`)** against **Apple M1 Metal 3 Time-Frequency Geometry (`BLOOM`)**.

## Empirical Summary

| Track | `INFO` 5-Fold AUC (Acc) | `BLOOM` 5-Fold AUC (Acc) | `INFO ⊕ BLOOM` 5-Fold AUC (Acc) | Cross-Domain Zero-Shot Highlights |
| :--- | :---: | :---: | :---: | :--- |
| **Track A: Symbolic MIDI** (`30` Classical vs `30` Paired Controls) | `0.8889` (`83.3%`) | `0.9200` (`86.7%`) | **`0.9656` (`88.3%`)** | `BLOOM_top3` reaches **`81.2%` (13/16)** zero-shot on Chopin / Debussy / Schumann |
| **Track B: Debiased Audio** (`20` Classical vs `20` Field Recordings) | `0.9775` (`95.0%`) | `0.9775` (`90.0%`) | **`0.9875` (`95.0%`)** | `BLOOM_top3` **`100%`** (`0.979`) on synthetic MIDI audio vs `INFO_top3` **`30%`** (`0.397`) exposing synthetic flatness |

- **Symbolic rhythmic & hierarchical complexity**: `info_bpb_ioi` (`3.264` vs `1.456` bpb, $d=+1.748, p=0.0005$) and Huron's macro-over-micro `info_scale_gap` (`+0.560` vs `-0.589` bpb, $d=+0.752, p=0.0040$).
- **Harmonic spectral focus & directional causality**: `info_spectral_gap` (`-0.877` vs `+0.143` bpb, $d=-3.159, p=0.0005$), `bloom_spec_gini` (`0.248` vs `0.146`, $d=+2.726, p=0.0005$), and `info_causal_bands` (`0.0241` vs `0.0046`, $d=+1.079, p=0.0020$).

## Architecture & Formal Verification

- `FLOW v10.2.0` Specs: [`spec/music_arena.fspec`](spec/music_arena.fspec) (`64B` `music_track_cell_t`), [`spec/music_contract.fspec`](spec/music_contract.fspec), [`spec/music_pitch_fold_a.fasm`](spec/music_pitch_fold_a.fasm) / [`b.fasm`](spec/music_pitch_fold_b.fasm)
- Pure-GPR Ring-0 (includes fixed-point `256`-pt Radix-2 FFT & zero FPU/SIMD/div): [`include/music_ring0.h`](include/music_ring0.h), [`csrc/music_ring0.c`](csrc/music_ring0.c), [`csrc/music_cli.c`](csrc/music_cli.c)
- `BLOOM` Metal 3 GPU Vision: [`shaders/music_bloom.metal`](shaders/music_bloom.metal), [`csrc/music_bloom_gpu.mm`](csrc/music_bloom_gpu.mm)
- Lean 4.36.0 & Z3 Proofs: [`theory/lean/Music/MusicTheory.lean`](theory/lean/Music/MusicTheory.lean) (`8` Pure-`Init` theorems), [`proofs/music_invariants.smt2`](proofs/music_invariants.smt2)
- Full Report & Interactive Explorer: [`docs/MUSIC_STUDY.md`](docs/MUSIC_STUDY.md), [`web/index.html`](web/index.html)

```sh
make clean && make test        # FLOW, Pure-GPR, Z3, Lean + leanchecker, Metal GPU selftest, Auditor flow/scan
make study                     # Re-run Track A (MIDI) & Track B (Audio) studies using cached corpora
python3 -m http.server 8766    # Open http://localhost:8766/web/index.html
```

## License

MIT License — see [LICENSE](LICENSE).
