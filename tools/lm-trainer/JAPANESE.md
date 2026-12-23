# Japanese sentence model

`core/data/japanese-sentence.bin` reranks the Japanese composer's best paths
(`core/engine/engines/japanese/JapaneseRerank.h`). It is the same character-level GPT-2 as `sentence.bin`,
trained on Japanese text by `prepare_japanese.py`, `train.py` and `export.py`.

## Data

Run from this folder. Every source may be redistributed in derived form, and the training text, about 450
million characters before cutting, is:

- the first shard of `wikimedia/wikipedia` Japanese (`train-00000-of-00015.parquet`), up to 250 million characters,
  written article by article, a row group at a time, until the limit is passed;
- the public-domain works of Aozora Bunko in modern kana (`globis-university/aozorabunko-clean`, where
  `文字遣い種別` is `新字新仮名` and both copyright flags are `なし`), for dialogue and everyday words;
- the main namespace of the Japanese Wikinews dump, as plain text (mwparserfromhell);
- Tatoeba's `jpn_sentences.tsv.bz2`, each sentence five times, so conversational text is not lost among the rest.

Web crawls are left out, since their pages remain their authors'. Lines containing a clause of the blind test set
(tests/fair-ja) are dropped. `prepare_japanese.py` cuts the text into runs of kana and kanji and keeps characters
seen 20 times or more.

```sh
python3 japanese_corpus.py --wiki train-00000-of-00015.parquet --aozora aozorabunko-dedupe-clean.jsonl.gz \
  --wikinews jawikinews-latest-pages-articles.xml.bz2 --tatoeba jpn_sentences.tsv.bz2 \
  --exclude ../../tests/fair-ja/fresh-2026-12-ja.tsv > corpus.txt
python3 prepare_japanese.py data < corpus.txt
python3 train.py data model --size small --epochs 1
python3 export.py model ../../core/data/japanese-sentence.bin --quant int8
```

## Evaluation

The weights in `JapaneseRerank` were chosen on development sets only: the last row group of the second
Wikipedia shard and 150 messages written for development, both with Sudachi readings.
The blind test set, its protocol and its results are in [tests/fair-ja](../../tests/fair-ja/README.md).
