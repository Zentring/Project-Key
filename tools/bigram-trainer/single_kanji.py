"""Generate core/engine/model/SingleKanji.inc from Mozc src/data/single_kanji/single_kanji.tsv.

Run with the TSV as the only argument and redirect stdout to the include file.
Keep THIRD_PARTY_NOTICES.md in sync with upstream licensing.
"""
import json
import sys
from pathlib import Path

rows = {}
for line in Path(sys.argv[1]).read_text(encoding="utf-8").splitlines():
    kana, characters = line.split("\t")
    if not kana or not characters or kana in rows:
        raise ValueError(f"Missing data or duplicate reading {kana!r}")
    rows[kana] = characters

sys.stdout.reconfigure(encoding="utf-8", newline="\n")
print("// Mozc src/data/single_kanji/single_kanji.tsv, sorted by reading. See THIRD_PARTY_NOTICES.md.")
for kana, characters in sorted(rows.items()):
    print("    {" + ", ".join(json.dumps(s, ensure_ascii=False) for s in (kana, characters)) + "},")
