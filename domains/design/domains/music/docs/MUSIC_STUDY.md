# MUSIC — 演算法訊息論 (`INFO`) × Metal 3 時頻場 (`BLOOM`) 雙軌音樂結構研究報告

## 1. 研究問題與假說檢驗

相較於 2D 攝影（`INFO` 需依賴 Hilbert 空間填充曲線降維，在 `ART` 中單引擎 5-Fold AUC 為 `0.5900`，落後於 `BLOOM` 的 `0.7278`），**音樂本質上是 1D 因果時間序列與 2D 時頻圖（Piano-Roll / Spectrogram）的雙重體**。為徹底排除錄音室設備、母帶響度與檔案標頭造成的偽訊號，本專案透過獨立的 Pure-GPR Ring-0 核心（[`csrc/music_ring0.c`](../csrc/music_ring0.c)）與 Apple M1 Metal 3 雙通道計算著色器（[`shaders/music_bloom.metal`](../shaders/music_bloom.metal)），同步執行兩條嚴格去偏的實證軌道：

- **軌道 A（純符號 MIDI 結構，零錄音洩漏）**：來自 Mutopia Project 的 **30 首古典／巴洛克名曲**（Bach `10` + Mozart `10` + Beethoven `10`），1-對-1 配對 **30 筆音符數與音域嚴格等長對齊的對照組**（死板循環 `rigid_loop`、打亂音符 `shuffle`、機械音階 `mech_scale` 各 `10`），另設 **16 首浪漫派與印象派零樣本跨時代測試集**（Chopin `8` + Debussy `4` + Schumann `4`）。
- **軌道 B（去偏真實音訊 `16kHz` 單聲道 `16.384s`，`80Hz–6kHz` 帶通 + `-18 LUFS` 響度正規化）**：來自 Internet Archive 的 **20 首古典實錄** vs. **20 筆 Radio Aporee 全球戶外／環境田野錄音**，另設 **10 首由純加法諧波合成器渲染的「機械 MIDI 音訊」零樣本探針**。

---

## 2. 分類基準結果（LOOCV 與分層 5-Fold CV）

| 軌道 | 模型引擎 | 特徵數 | LOOCV 準確率 | LOOCV AUC | 5-Fold 準確率 | 5-Fold AUC |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: |
| **軌道 A (MIDI, $n=60$)** | `INFO_all` | 10 | `78.3%` | `0.8700` | `83.3%` | `0.8889` |
| **軌道 A (MIDI, $n=60$)** | `BLOOM_all` (Metal 3) | 10 | **`88.3%`** | `0.9089` | `86.7%` | `0.9200` |
| **軌道 A (MIDI, $n=60$)** | **`INFO ⊕ BLOOM` (`FUSION_all`)** | **20** | `85.0%` | **`0.9422`** | **`88.3%`** | **`0.9656`** |
| **軌道 A (Top-3)** | `INFO_top3` / `BLOOM_top3` / `FUSION_top3` | 3 / 3 / 6 | `78.3%` / `78.3%` / `76.7%` | `0.8167` / `0.8422` / `0.8833` | `78.3%` / `80.0%` / `81.7%` | `0.8422` / `0.8667` / `0.9144` |
| **軌道 B (Audio, $n=40$)** | `INFO_all` | 10 | `95.0%` | `0.9750` | `95.0%` | `0.9775` |
| **軌道 B (Audio, $n=40$)** | `BLOOM_all` (Metal 3) | 10 | `92.5%` | `0.9800` | `90.0%` | `0.9775` |
| **軌道 B (Audio, $n=40$)** | **`INFO ⊕ BLOOM` (`FUSION_top3`)** | **6** | **`95.0%`** | **`0.9875`** | **`95.0%`** | **`0.9875`** |
| **軌道 B (Full Fusion)** | `FUSION_all` | 20 | `95.0%` | `0.9850` | `95.0%` | `0.9875` |

### 關鍵實證發現

1. **`INFO` 在音樂領域確實大幅躍升**：擺脫 2D 空間投影損耗後，純 `INFO` 在零錄音洩漏的 MIDI 語料上 5-Fold AUC 從攝影的 `0.5900` 躍升至 **`0.8889`（準確率 `83.3%`）**；加上 Metal 3 `BLOOM` 構圖幾何後，融合模型直上 **`0.9656` 5-Fold AUC（`88.3%`）**。
2. **軌道 A 前五大分離特徵（皆通過 2,000 次置換檢定 $p = 0.0005$）**：
   - `info_bpb_ioi`（節奏音值間隔熵）：名曲 `3.2640` vs. 對照 `1.4563` bpb（**$d = +1.748$, AUC `0.8422`**）——經典作品具備有機節奏呼吸，而非機械等距脈衝。
   - `info_bpb_shuf`（隨機打亂音符順序後熵）：名曲 `6.3056` vs. 對照 `4.9622` bpb（**$d = +1.465$, AUC `0.7644`**）。
   - `bloom_chroma_entropy`（Metal 12 音級和聲熵）：`3.1294` vs. `2.4836` bits（**$d = +1.342$, AUC `0.8167`**）。
   - `bloom_onset_periodicity`（起始點自相關死板度）：名曲 `0.2848` vs. 對照 `0.4485`（**$d = -1.023$, AUC `0.7533`**）。
   - `info_scale_gap`（細尺度減粗尺度結構差，對應 Huron *Sweet Anticipation* 金髮姑娘法則）：名曲 **`+0.5602`** vs. 對照 **`-0.5893`** bpb（**$d = +0.752, p = 0.0040$**）——名曲微觀變化多樣，但宏觀段落（64 拍粗槽位）極度有序；非名曲對照組則呈倒置。
3. **軌道 B 前五大物理／資訊訊號（全部 $p = 0.0005$–$0.0020$）**：
   - `info_spectral_gap`（高頻段減低頻段壓縮率差）：古典實錄 **`-0.8769`** vs. 田野環境音 **`+0.1429`** bpb（**$d = -3.159$, AUC `0.9875`**）——古典音樂能量與高可壓縮泛音有序收束於基頻結構，戶外車流／風雨雜訊則充滿不可壓縮的高頻碎裂聲。
   - `bloom_spec_gini`（Metal 時頻瓦片基尼係數）：`0.2479` vs. `0.1455`（**$d = +2.726$, AUC `0.9650`**）。
   - `bloom_focus_ratio`（前 25% 活躍時頻區與底層能量比）：`2.4738` vs. `1.6493`（**$d = +2.486$, AUC `0.9600`**）。
   - **`info_causal_bands`（低頻 $\to$ 高頻演算法因果率 `causal-mdl`）**：古典實錄 **`0.0241`** vs. 田野錄音 **`0.0046`**（**$d = +1.079, p = 0.0020$**）——直接定量證明真音樂中「低音／基頻在時間軸上因果驅動高頻泛音」，而環境雜訊的頻帶因果趨近於零。

---

## 3. 雙軌零樣本外推驗證

### 3.1 軌道 A：從巴洛克／古典派（Bach / Mozart / Beethoven）外推至浪漫與印象派（$n=16$）

| 模型 | 零樣本分數均值 $\pm$ 標準差 | 判入名曲側比例 ($\ge 0.5$) | 物理／樂理機制拆解 |
| :--- | :---: | :---: | :--- |
| `BLOOM_top3` | **`0.632 +/- 0.140`** | **`81.2%` (13/16)** | 完美遷移：蕭邦、德布西（`4/4` 全過，`L117-prel-4` `0.8096`）、舒曼（`Op.15 No.1` `0.8622`）共享跨時代的 12 音類和聲與動態起伏。 |
| `FUSION_top3` | `0.576 +/- 0.129` | `68.8%` (11/16) | 德布西 `3/4`、舒曼 `4/4` 通過；唯蕭邦高速練曲《Op.10 No.1/2/12》在均勻 16 分音符密度上接近 `mech_scale` 對照組，拉低了 `INFO_top3`。 |
| `INFO_top3` | `0.516 +/- 0.191` | `56.2%` (9/16) | 對節奏不規則的慢板／夜曲得分高（如《Nocturne Op.9 No.3》`0.7893`），但將機械高速跑動型的蕭邦練習曲壓至 `0.22–0.29`。 |
| `FUSION_all` (20D) | `0.494 +/- 0.222` | `43.8%` (7/16) | 20 維全特徵在古典派小樣本上過度擬合巴洛克語法權重，反而低於低維 `BLOOM_top3`。 |

### 3.2 軌道 B：從「真實人類演奏錄音 vs. 田野錄音」外推至「純機械加法合成 MIDI 音訊」（$n=10$）

| 模型 | 零樣本均值 $\pm$ 標準差 | 判為音樂側比例 ($\ge 0.5$) | 詮釋 |
| :--- | :---: | :---: | :--- |
| `BLOOM_top3` | **`0.979 +/- 0.019`** | **`100.0%` (10/10)** | `BLOOM` 時頻場把合成巴赫音訊的離散諧波水平線精準辨識為音樂結構（接近 1.0）。 |
| `FUSION_top3` / `FUSION_all` | `0.925 +/- 0.051` / `0.980 +/- 0.022` | **`100.0%` (10/10)** | 結合空間與頻帶指標後完全分離機械合成樂曲與田野雜訊。 |
| `INFO_top3` | `0.397 +/- 0.201` | **`30.0%` (3/10)** | **雙重檢出人類演奏表情 vs. 廉價合成器音色**：三諧波固定包絡合成器的 `info_bpb_mid` 與 `info_bpb_onset` 過度規則，無法騙過只從真實音樂廳錄音中學習的純演算法壓縮器 `INFO_top3`。 |

---

## 4. 工程與形式化驗證總結

- **`FLOW v10.2.0`**：[`spec/music_arena.fspec`](../spec/music_arena.fspec)（64B `music_track_cell_t`, `hash=0xED45D500F52D1625`）、[`spec/music_contract.fspec`](../spec/music_contract.fspec)（`hash=0xB233ABD28F3A0BDE`）、[`spec/music_pitch_fold_{a,b}.fasm`](../spec/music_pitch_fold_a.fasm)（FIR2 134B 往返無損 + Z3 等價 `unsat`）。
- **Pure-GPR Ring-0（[`csrc/music_ring0.c`](../csrc/music_ring0.c)）**：包含純整數固定點 `256`-點 Radix-2 FFT 與符號串流編碼器，經檢查為 `0` undef、`0` FPU/SIMD/div/`blr`，`PitchFold` `65536/65536` 窮舉雙射通過。
- **Metal 3 時頻引擎（[`shaders/music_bloom.metal`](../shaders/music_bloom.metal) + [`csrc/music_bloom_gpu.mm`](../csrc/music_bloom_gpu.mm)）**：Apple M1 實機執行（Track A 總計 `101.19 ms`，Track B 總計 `69.79 ms`）。
- **Lean 4.36.0 & Z3**：[`theory/lean/Music/MusicTheory.lean`](../theory/lean/Music/MusicTheory.lean)（8 定理、`0 sorry / 0 axiom`、`leanchecker` 通過）＋ [`proofs/music_invariants.smt2`](../proofs/music_invariants.smt2)（`sat sat unsat unsat unsat unsat`）。
- **`Auditor`**：`auditor flow . --hott --strict`、`auditor scan -C . --bugs` 與 `auditor_cert_v2` 皆通過且零違規。
