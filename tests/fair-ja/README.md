# 日文盲測集

本資料夾是日文假名漢字轉換的盲測集，依 [tools/japanese-eval/PROTOCOL.md](../../tools/japanese-eval/PROTOCOL.md) 建置與執行。**不得用於任何輸入法或語言模型的訓練、調校或模型選擇**；若有系統以其調校，該系統新版本在此的結果即不再具代表性。

| 檔案 | 內容 |
|---|---|
| `fresh-2026-12-ja.tsv` | 600 句：`wiki` 300 句（日文維基百科 2026 年 12 月 8 日至 14 日建立的條目）、`written` 300 句（三家廠商的語言模型各 100 句） |
| `MANIFEST` | 測試集的 SHA-256；`run.py` 執行前核對 |
| `RESULTS.md` | 每次執行的結果；各次的每句輸出在 `runs/` |
| `annotation/` | 建置紀錄：條目清單、撰寫原文（`written/`）、篩選統計、自動提議、兩位校對者的讀音、分歧、判定 |

欄位：`id`、`register`（分類）、`source`（條目網址，或 `written:<撰寫者>:<行號>`）、`sentence`、`kana`（以羅馬字輸入時打出的平假名）。

執行（先建置 `platforms/linux` 的 `JapaneseEval`）：

```sh
python3 tools/japanese-eval/run.py platforms/linux/build/JapaneseEval platforms/linux/build/mcbopomofo/Source/Data \
  tests/fair-ja/fresh-2026-12-ja.tsv --sentence-model core/data/japanese-sentence.bin
```

## 來源與授權

- `wiki` 的文字取自日文維基百科條目的導言，依 [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/deed.ja) 釋出；每列的 `source` 為條目網址，作者見各條目的編輯歷史。文字經切分為子句，未作其他更動。
- `written` 由 Claude Opus 5.5、GPT-6.2 Sol、Gemini 4 Neon 依 [gen-brief.md](../../tools/japanese-eval/gen-brief.md) 撰寫。
- 讀音由 Sudachi 自動提議，經 Claude Opus 5.5 與 GPT-6.2 Sol 獨立校對，分歧由 Gemini 4 Neon 判定，指示見 [proofread-brief.md](../../tools/japanese-eval/proofread-brief.md)。
