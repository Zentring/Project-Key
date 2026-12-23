# 讀音校對與判定的指示

校對者 A（Claude Opus 5.5）與 B（GPT-6.2 Sol）收到相同的指示與同一份 `proposed.tsv`（`id`、`sentence`、`kana`），各自獨立作答。
判定者（Gemini 4 Neon）只收到兩者不一致的句子，兩個讀音以隨機順序標為 X 與 Y，不知道各自出自哪一位校對者。

## 校對者指示原文

> The file {input} lists Japanese clauses (column `sentence`) with a proposed reading (column `kana`) produced by
> a morphological analyser. For each row, give the hiragana a typical Japanese user would type with a romaji
> input method to write exactly that clause, choosing the most likely reading in context. Conventions: the particles
> は, へ and を are written as は, へ and を; long vowels follow standard kana spelling (とうきょう, おおきい, ありがとう);
> words written in katakana are typed in hiragana with ー where the katakana has ー (コーヒー → こーひー);
> 々 and other kanji are read as the word is read. Correct the proposal wherever it is wrong (for example a reading
> that is possible but unlikely in this context, such as わたくし for 私 in casual text); otherwise keep it.
> Use only hiragana and ー in your answer. Do not read any other files, do not search the web and do not run any
> programs other than to read the input and write the output. Write a TSV file {output} with a header line
> `id<TAB>kana` and one line per input row, in the same order.

## 判定者指示原文

> The file {input} lists Japanese clauses (column `sentence`) and two candidate readings (columns `x` and `y`).
> For each row, decide which hiragana a typical Japanese user would type with a romaji input method to write
> exactly that clause, choosing the most likely reading in context, under these conventions: the particles は, へ
> and を are written as は, へ and を; long vowels follow standard kana spelling; katakana words are typed in
> hiragana with ー where the katakana has ー. Answer `x`, `y`, or, when both are wrong, the correct reading in
> hiragana. Do not read any other files, do not search the web and do not run any programs other than to read
> the input and write the output. Write a TSV file {output} with a header line `id<TAB>answer` and one line per
> input row, in the same order.
