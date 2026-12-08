# ART — 得獎紀實攝影 vs. 一般網路隨手拍：`INFO` 與 `BLOOM` 雙引擎實證研究報告

> **核心問題**：攝影有別於繪畫，屬於「紀實（Documentary）」、極難定義好壞。如果要研究「一般網路／手機隨手拍」與「國際得獎／精選紀實攝影」的本質差異，到底該用 **`INFO`（演算法資訊論 / MDL）** 分析，還是用 **`BLOOM`（Metal 3 GPU 空間光學解析）**？

**實證直接結論（在 `n=60` 位**完全不同攝影師**、去除 EXIF 並統一 `256×256` 原生像素之嚴格去偏語料上）**：
- **單打比較：`BLOOM` 明顯強於 `INFO`**（`BLOOM_all` `5-Fold AUC = 0.7278`，`LOOCV AUC = 0.7167`；`INFO_all` `5-Fold AUC = 0.5900`，`LOOCV AUC = 0.5489`）。
- **關鍵突破：`INFO ⊕ BLOOM` 融合大幅超越任一單引擎**——精簡 6 特徵融合模型（`FUSION_top3`：`3` 個 `INFO` + `3` 個 `BLOOM`）達到 **`5-Fold Acc = 73.3% / AUC = 0.8089`** 與 **`LOOCV Acc = 71.7% / AUC = 0.7844`**（相較單用 `BLOOM` 準確率提升 `+8.4`～`+11.7` 個百分點、AUC 提升 `+0.0867`），證實兩套工具抓到了**統計上互補的正交訊號**（對應 [`ArtTheory.lean`](../theory/lean/Art/ArtTheory.lean) 定理 `joint_info_bloom_strictly_separates`）。

---

## 1. 實驗設計與防作弊規範（Zero Metadata Leakage）

1. **獨立雙組語料（`docs/CORPUS_MANIFEST.json`, `artist_dedup = True`）**：
   - **得獎／精選紀實組（`award`, $n=30$）**：取自 Wikimedia Commons `Pictures of the Year (2021/2022/2023 finalist)` 與 `Featured pictures of people/buildings/landscapes`（剔除畫作翻拍、顯微切片、太空望遠鏡與圖表）。
   - **一般手機／網路隨手拍（`web`, $n=30$）**：取自 `Taken with iPhone 12/13/14` 與 `Uploaded with Mobile Android/iOS`。
   - **嚴格作者去重**：研究初期抓到單一街拍作者佔用 20/30 張，會人為拉高分類線；修正為 **每位攝影師（`Artist` + 檔名前綴）至多取 1 張**、橫跨 12 個分類。
2. **零中繼資料洩漏前處理**：每張影像均透過 `ffmpeg` 重新縮放裁切為一致的 **`256×256` 無 EXIF 原生 `rgb24` / `rgba8`**，消除解析度、鏡頭型號、JPEG 量化表與色彩設定檔差異。
3. **兩套引擎實測**：
   - **`INFO` 引擎**（[`csrc/art_cli.c`](../csrc/art_cli.c) Hilbert 空間填充曲線序列化 ＋ `../INFO/build/info` Hutter 上下文壓縮）：量測多尺度位元率（`32×32` ~ `256×256`）、中心前景 `128×128` vs 外框背景 `128×128` 熵差（`info_fg_bg_gap`）、條件 NCD 與 `causal-mdl`。
   - **`BLOOM` 引擎**（[`shaders/art_vision.metal`](../shaders/art_vision.metal) ＋ Apple M1 Metal 3 GPU，`maxTotalThreadsPerThreadgroup = 1024`，**64 張圖 GPU 總耗時僅 `170.41 ms`**）：量測 `8×8` 分塊邊緣吉尼不均度（`edge_gini`）、淺景深對焦分離比（`focus_ratio`）、正交線條支配度（`ortho_align`）、結構張量梯度一致性（`grad_coherence`）、10 區階調熵（`zone_entropy`）與動態跨距（`tonal_span`）。

---

## 2. 消融對照記分板（Strict LOOCV & Stratified 5-Fold CV, $n=60$）

| 模型 | 特徵數 | LOOCV 準確率 | LOOCV ROC-AUC | 5-Fold 準確率 | 5-Fold ROC-AUC |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `INFO_all` | 11 | `55.0%` | `0.5489` | `55.0%` | `0.5900` |
| `INFO_top3` | 3 | `60.0%` | `0.5900` | `61.7%` | `0.6367` |
| `BLOOM_all` (Apple M1 GPU) | 10 | `60.0%` | `0.7167` | `61.7%` | `0.7278` |
| `BLOOM_top3` (Apple M1 GPU) | 3 | `63.3%` | `0.7067` | `65.0%` | `0.7222` |
| **`FUSION_all` (`INFO ⊕ BLOOM`)** | 21 | **`71.7%`** | **`0.7756`** | **`73.3%`** | **`0.8000`** |
| **`FUSION_top3` (`Top-3 INFO + Top-3 BLOOM`)** | **6** | **`71.7%`** | **`0.7844`** | **`73.3%`** | **`0.8089`** |

---

## 3. 各指標統計顯著性與「紀實攝影的反直覺發現」（2,000 次置換檢定）

| 排名 | 引擎 | 特徵 | Award (n=30) | Web (n=30) | Cohen's $d$ | ROC-AUC | $p$ 值 | 方向 |
| :---: | :---: | :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| 1 | `BLOOM` | `bloom_ortho_align` | `0.276±0.110` | `0.392±0.146` | `-0.881` | `0.7311` | `0.0010` | **Web > Award** |
| 2 | `BLOOM` | `bloom_tonal_span` | `0.563±0.135` | `0.653±0.128` | `-0.677` | `0.7011` | `0.0100` | **Web > Award** |
| 3 | `BLOOM` | `bloom_grad_coherence` | `0.204±0.142` | `0.329±0.206` | `-0.699` | `0.6800` | `0.0130` | **Web > Award** |
| 4 | `BLOOM` | `bloom_zone_entropy` | `2.574±0.382` | `2.781±0.248` | `-0.633` | `0.6689` | `0.0145` | **Web > Award** |
| 5 | `INFO` | `info_fg_bg_gap` | `0.953±1.034` | `0.438±0.760` | `+0.558` | `0.6533` | `0.0375` | **Award > Web** |
| 6 | `INFO` | `info_bg_bpb` | `4.544±1.316` | `5.184±1.089` | `-0.521` | `0.6422` | `0.0530` | Web > Award |
| 7 | `BLOOM` | `bloom_focus_ratio` | `5.315±5.065` | `3.463±1.727` | `+0.481` | `0.5733` | `0.0645` | Award > Web |
| 8 | `INFO` | `info_bpb_32` | `6.432±0.656` | `6.702±0.400` | `-0.489` | `0.6089` | `0.0740` | Web > Award |
| 9 | `BLOOM` | `bloom_mean_sat` | `0.343±0.150` | `0.284±0.138` | `+0.404` | `0.6422` | `0.1154` | Award > Web |
| 10 | `INFO` | `info_causal_gap` | `-0.005±0.004` | `-0.006±0.005` | `+0.227` | `0.5600` | `0.3833` | Award > Web |

### 為什麼會出現這三個物理與資訊現象？
1. **為什麼「主體－背景演算法熵差（`info_fg_bg_gap`）」是 `INFO` 唯一過關（$p=0.0375$）的利器？**
   - 整張圖壓縮（`info_bpb_256`）分辨力低（$p=0.189$），但是一旦把「中央主體（`128×128`）」和「外圍背景（`128×128`）」拆開來用 Hutter 上下文壓縮比對，得獎作品的主體比背景平均多了 **`+0.953 bpb`** 的演算法資訊量，**是手機隨手拍（`+0.438 bpb`）的 `2.18 倍`**——也就是紀實攝影的本質：**用光學散景或構圖留白把非敘事背景簡化成高可壓縮空間，把全部資訊預算留給主體**。
2. **為什麼網路手機拍的 `ortho_align`、`zone_entropy`、`tonal_span` 反而顯著高於得獎紀實（$p \le 0.0145$）？**
   - 手機計算攝影（Computational HDR）會把陰影與高光硬拉平，讓 10 個明暗區（Zone 0..9）幾乎同時塞滿雜訊與街景直線方盒（招牌、牆角、車體），因此出現高 `ortho_align`（`0.392` vs `0.276`）與均勻攤平的 `zone_entropy`（`2.781` vs `2.574`）。
   - 反之，真正打動評審的紀實或自然／人物攝影大量出現**有機曲線、非正交視角、以及克制的階調留白**，保留了明暗重點而不是計算攝影的「全畫面一樣清楚、全方格都有垂直水平線」。
3. **各自盲區與合成極端控制組驗證**：
   - `ctrl_periodic_stripes`（週期方格）：`BLOOM` 會給出極高的邊緣不均指標 `edge_gini = 0.938`；但 `INFO` 一壓縮就抓出 `bpb_256 = 0.004`、`bpb_32 = 0.016`，證明其毫無真實物理紋理。
   - 誠實跨界反例：如極簡沙漠景觀 `award_03`（`Lençóis Maranhenses 2018.jpg`, `LOOCV p=0.117`）與散步公園遠景 `award_17`（`p=0.271`）因為沒有明顯高銳利前景孤立物而被低估；而單純特寫紋理或單棟建物手機照 `web_20` / `web_10` 因偶然高前景集中度而拿到高分——說明人類審美仍包含語意、決定性瞬間與事件稀缺性，無法由 2D 像素單一線性指標 100% 替代。

---

## 4. 工程與形式化驗證總結

- **`FLOW v10.2.0`**：[`spec/art_arena.fspec`](../spec/art_arena.fspec)（64B `art_photo_cell_t`, `hash=0x0F5AEEF87C2F69A3`）、[`spec/art_contract.fspec`](../spec/art_contract.fspec)（`hash=0x34E874970C07F1E0`）、[`spec/art_hilbert_step_{a,b}.fasm`](../spec/art_hilbert_step_a.fasm)（FIR2 + Z3 `unsat`）。
- **Pure-GPR Ring-0（[`csrc/art_ring0.c`](../csrc/art_ring0.c)）**：`0` undef、`0` FPU/SIMD/div/`blr`、Hilbert `65536/65536` 窮舉雙射通過。
- **Lean 4.36.0 & Z3**：[`theory/lean/Art/ArtTheory.lean`](../theory/lean/Art/ArtTheory.lean)（8 定理、`0 sorry / 0 axiom / 0 native_decide`、`leanchecker` PASS）＋ [`proofs/art_invariants.smt2`](../proofs/art_invariants.smt2)（`sat sat unsat unsat unsat unsat`）。
- **`Auditor`**：`auditor flow . --hott --strict` 與 `auditor scan -C . --bugs` 皆為 `0 violations`。

---

## 5. 世界名畫零樣本驗證（繪畫藝術 vs. 紀實攝影 vs. 網路隨手拍）

為檢驗「去中繼資料之可壓縮性（`INFO`）＋光學構圖場（`BLOOM`）」模型是否捕捉到超越相機與攝影史時代的跨媒介美學結構，我們透過 [`experiments/masterpiece_verify.py`](../experiments/masterpiece_verify.py) 取用 **16 幅公有領域世界名畫**（清單見 [`docs/MASTERPIECES_MANIFEST.json`](../docs/MASTERPIECES_MANIFEST.json)），以與攝影語料完全一致的 `256x256` Lanczos 無中繼資料管線正規化，在 Apple M1 Metal 3（批次總 GPU 耗時 `45.69 ms`）完成萃取後，將原本僅在「得獎紀實攝影 ($n=30$) vs. 網路隨手拍 ($n=30$)」訓練的邏輯迴歸模型**零樣本（Zero-Shot）**直接應用於世界名畫。

### 5.1 零樣本分類表現（從紀實攝影訓練集外推至世界名畫）

| 模型特徵集 | 名畫均值 $\pm$ 標準差 | 判為「紀實/精心構圖側」比例 ($\ge 0.5$) | 得獎紀實攝影均值 | 網路隨手拍均值 | 名畫 vs. 得獎紀實 ($d$, $p$) | 名畫 vs. 網路隨手拍 ($d$, $p$) |
| --- | :---: | :---: | :---: | :---: | :---: | :---: |
| `INFO_top3` | `0.516 +/- 0.112` | `68.8%` | `0.555` | `0.444` | `-0.258` (`0.3938`) | `+0.575` (`0.0730`) |
| `BLOOM_top3` | `0.665 +/- 0.151` | `75.0%` | `0.601` | `0.399` | `+0.374` (`0.2234`) | **`+1.380` (`0.0015`)** |
| `FUSION_top3` | `0.676 +/- 0.143` | `81.2%` | `0.663` | `0.336` | `+0.064` (`0.8436`) | **`+1.749` (`0.0005`)** |
| `FUSION_all` | `0.716 +/- 0.148` | **`87.5%`** | `0.709` | `0.291` | `+0.039` (`0.8951`) | **`+2.029` (`0.0005`)** |

1. **跨媒介零樣本遷移成立**：模型從未看過任何一幅油畫或版畫，僅憑攝影資料集學得之規則，便將 **87.5%（14/16 幅，全特徵 `FUSION_all`）** 與 **81.2%（13/16 幅，`FUSION_top3`）** 的世界名畫歸為非隨手拍側；其輸出分數分佈與「得獎紀實攝影」幾乎無統計差異（`FUSION_all`: $d = +0.039, p = 0.8951$），卻與「網路隨手拍」拉出極顯著差距（$d = +2.029, p = 0.0005$）。
2. **`BLOOM` 捕捉通用視覺文法，`INFO` 區分繪畫筆觸與攝影景深**：
   - 在 **光學／構圖結構（`BLOOM`）** 與粗尺度骨幹壓縮率（`info_bpb_32`）上，世界名畫表現與得獎攝影高度一致，甚至更極端地遠離隨手拍：梯度主軸一致性 `bloom_grad_coherence`（名畫 `0.157` vs. 紀實 `0.204` vs. 網路 `0.329`，名畫 vs. 網路 $d = -0.973, p = 0.0025$）、亮度分區熵 `bloom_zone_entropy`（`2.412` vs. `2.574` vs. `2.781`，$d = -0.968, p = 0.0020$）、色調主跨度 `bloom_tonal_span`（`0.506` vs. `0.563` vs. `0.653`，$d = -0.961, p = 0.0035$）、水平／垂直直角結構占比 `bloom_ortho_align`（`0.274` vs. `0.276` vs. `0.392`，$d = -0.884, p = 0.0055$）、`32x32` 骨幹熵 `info_bpb_32`（`6.355` vs. `6.432` vs. `6.702` bpb，$d = -0.776, p = 0.0145$）、平均飽和度 `bloom_mean_sat`（`0.372` vs. `0.343` vs. `0.284`，$d = +0.648, p = 0.0370$）。
   - 反之，在 **前後景可壓縮落差 `info_fg_bg_gap`** 上，得獎紀實攝影（`0.953` bpb）明顯高於世界名畫（`0.446` bpb，$d = -0.562, p = 0.0735$）與網路隨手拍（`0.438` bpb）。原因正是物理差異：**紀實攝影透過光學淺景深與瞬間受光將主體從雜亂現實背景中抽離，而多數經典繪畫（如《維納斯的誕生》、《日出·印象》、《吶喊》、《吻》、《星夜》）對全畫布施以高密度的主體筆觸或裝飾紋理**；唯獨林布蘭與維梅爾式的明暗對照法（Chiaroscuro，如《倒牛奶的女僕》`+1.20`、《向日葵》`+1.15`、《霧海上的旅人》`+1.08`、《蒙娜麗莎》`+0.85`、《戴珍珠耳環的少女》`+0.80`）在純演算法訊息指標上也重現了類似攝影景深的前後景分離度。

### 5.2 各幅名畫零樣本評分（依 `FUSION_top3` 降序）

| ID | 作品 | 作者 | `FUSION_top3` | `INFO_top3` | `BLOOM_top3` | `info_bpb_32` | `info_fg_bg_gap` | `bloom_ortho_align` | `bloom_tonal_span` |
| --- | --- | --- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `mp_12` | Impression, Sunrise | Claude Monet | `0.912` | `0.606` | `0.902` | `5.35` | `-0.44` | `0.194` | `0.159` |
| `mp_06` | Sunflowers | Vincent van Gogh | `0.905` | `0.594` | `0.807` | `6.43` | `+1.15` | `0.161` | `0.450` |
| `mp_04` | The Night Watch | Rembrandt van Rijn | `0.846` | `0.675` | `0.758` | `5.66` | `+0.61` | `0.427` | `0.258` |
| `mp_07` | The Great Wave off Kanagawa | Katsushika Hokusai | `0.790` | `0.473` | `0.775` | `6.56` | `+0.43` | `0.083` | `0.598` |
| `mp_11` | Las Meninas | Diego Velazquez | `0.765` | `0.577` | `0.732` | `5.87` | `+0.16` | `0.374` | `0.356` |
| `mp_10` | The Scream | Edvard Munch | `0.743` | `0.531` | `0.770` | `6.02` | `+0.03` | `0.333` | `0.248` |
| `mp_14` | The Kiss | Gustav Klimt | `0.705` | `0.537` | `0.782` | `6.02` | `+0.03` | `0.263` | `0.304` |
| `mp_01` | Mona Lisa | Leonardo da Vinci | `0.698` | `0.508` | `0.591` | `6.62` | `+0.85` | `0.247` | `0.557` |
| `mp_13` | Liberty Leading the People | Eugene Delacroix | `0.670` | `0.352` | `0.730` | `7.17` | `+0.46` | `0.150` | `0.609` |
| `mp_05` | The Starry Night | Vincent van Gogh | `0.642` | `0.397` | `0.772` | `6.74` | `+0.10` | `0.222` | `0.514` |
| `mp_09` | Wanderer above the Sea of Fog | Caspar David Friedrich | `0.616` | `0.652` | `0.400` | `6.07` | `+1.08` | `0.304` | `0.772` |
| `mp_02` | Girl with a Pearl Earring | Johannes Vermeer | `0.575` | `0.611` | `0.479` | `6.12` | `+0.80` | `0.369` | `0.614` |
| `mp_03` | The Milkmaid | Johannes Vermeer | `0.530` | `0.601` | `0.422` | `6.44` | `+1.20` | `0.371` | `0.744` |
| `mp_16` | A Sunday on La Grande Jatte | Georges Seurat | `0.496` | `0.369` | `0.638` | `6.89` | `+0.16` | `0.307` | `0.523` |
| `mp_15` | American Gothic | Grant Wood | `0.495` | `0.506` | `0.441` | `6.59` | `+0.77` | `0.371` | `0.702` |
| `mp_08` | The Birth of Venus | Sandro Botticelli | `0.431` | `0.275` | `0.648` | `7.13` | `-0.25` | `0.203` | `0.686` |
