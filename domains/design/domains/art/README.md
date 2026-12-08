# ART — Algorithmic vs. Optical-Spatial Analysis of Documentary Photography (`INFO` × `BLOOM`)

Empirical & formally certified study comparing **Algorithmic Information Theory (`INFO` Multi-Scale Hutter MDL / Hilbert Curves / NCD / Causal MDL)** against **Apple M1 Metal 3 GPU Optical-Spatial Composition Parsing (`BLOOM` Vision Shaders)** across `60` metadata-stripped (`256×256`, `≤ 1` photo per artist) public-license photographs (`30` award documentary finalists vs. `30` casual mobile snapshots).

## Key Finding

| Pipeline | #Feat | LOOCV Acc | LOOCV AUC | 5-Fold Acc | 5-Fold AUC |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`INFO`-Only** | 11 / 3 | `55.0%` / `60.0%` | `0.5489` / `0.5900` | `55.0%` / `61.7%` | `0.5900` / `0.6367` |
| **`BLOOM`-Only (Metal 3 GPU)** | 10 / 3 | `60.0%` / `63.3%` | `0.7167` / `0.7067` | `61.7%` / `65.0%` | `0.7278` / `0.7222` |
| **`INFO ⊕ BLOOM` Fusion** | **21 / 6** | **`71.7%` / `71.7%`** | **`0.7756` / `0.7844`** | **`73.3%` / `73.3%`** | **`0.8000` / `0.8089`** |

- **`BLOOM` beats `INFO` solo** (`0.7278` vs `0.5900` 5-Fold AUC) because global 1D compression misses 2D spatial/optical geometry (`bloom_ortho_align`, $p=0.0010$; `bloom_tonal_span`, $p=0.0100$; `bloom_zone_entropy`, $p=0.0145$).
- **`INFO` adds a genuinely orthogonal signal (`info_fg_bg_gap`, $+0.953$ vs $+0.438$ bpb, $d=+0.558, p=0.0375$)** capturing Figure-Ground algorithmic isolation, lifting `INFO ⊕ BLOOM` Fusion to **`0.8089` 5-Fold AUC (`73.3%` accuracy)**.

## Architecture & Verification

- `FLOW v10.2.0` Specs: [`spec/art_arena.fspec`](spec/art_arena.fspec), [`spec/art_contract.fspec`](spec/art_contract.fspec), [`spec/art_hilbert_step_a.fasm`](spec/art_hilbert_step_a.fasm) / [`b.fasm`](spec/art_hilbert_step_b.fasm)
- Pure-GPR Ring-0 & CLI: [`include/art_ring0.h`](include/art_ring0.h), [`csrc/art_ring0.c`](csrc/art_ring0.c), [`csrc/art_cli.c`](csrc/art_cli.c)
- `BLOOM` Metal 3 GPU Vision Pipeline: [`shaders/art_vision.metal`](shaders/art_vision.metal), [`csrc/art_bloom_gpu.mm`](csrc/art_bloom_gpu.mm)
- Lean 4.36.0 & Z3 Proofs: [`theory/lean/Art/ArtTheory.lean`](theory/lean/Art/ArtTheory.lean) (`8` Pure-`Init` theorems), [`proofs/art_invariants.smt2`](proofs/art_invariants.smt2)
- Full Study Report & Explorer: [`docs/ART_DOCUMENTARY_STUDY.md`](docs/ART_DOCUMENTARY_STUDY.md), [`web/index.html`](web/index.html)

```sh
make clean && make test        # Build, Pure-GPR, Z3, Lean + leanchecker, Metal GPU selftest, Auditor flow/scan
make study                     # Re-run 60-photo INFO vs BLOOM benchmark (uses cached corpus or fetches cleanly)
make masterpieces              # Run zero-shot verification across 16 world paintings
python3 -m http.server 8765    # Open http://localhost:8765/web/index.html for interactive scatter plot
```

## License

MIT License — see [LICENSE](LICENSE).
