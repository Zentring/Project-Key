#!/usr/bin/env python3
"""Readings for the test set (PROTOCOL.md section 4).

propose(clause): the kana Sudachi (SudachiDict core) gives, morpheme by morpheme, in hiragana. Reading
forms already spell particles as typed (は, へ, を). None when some morpheme has no kana reading.

Usage, after the two proofreaders (proofread-brief.md) have written a.tsv and b.tsv:
  readings.py disputes <rows.tsv> <a.tsv> <b.tsv> <seed> <disputes.tsv> <key.tsv>
      the rows where they differ, their readings as x and y in random order, and which is whose;
  readings.py final <rows.tsv> <a.tsv> <b.tsv> <key.tsv> <verdicts.tsv> > test.tsv
      rows.tsv with each kana replaced by the agreed or adjudicated reading; agreement on stderr.
"""
import csv
import json
import random
import re
import sys

KANA = re.compile(r"[ぁ-ゖー]+")
_tokenizer = None


def hiragana(text):
    return "".join(chr(ord(c) - 0x60) if "ァ" <= c <= "ヶ" else c for c in text)


def propose(clause):
    global _tokenizer
    if _tokenizer is None:
        from sudachipy import Dictionary
        _tokenizer = Dictionary(dict="core").create()
    kana = hiragana("".join(m.reading_form() for m in _tokenizer.tokenize(clause)))
    return kana if KANA.fullmatch(kana) else None


def read(path):
    with open(path, encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))


def answers(path, column, rows):
    found = {r["id"]: r[column].strip() for r in read(path)}
    missing = [r["id"] for r in rows if r["id"] not in found]
    if missing:
        sys.exit(f"{path} lacks {len(missing)} rows, the first {missing[0]}")
    return found


def readings(path, rows):
    found = answers(path, "kana", rows)
    bad = [i for i, k in found.items() if not KANA.fullmatch(k)]
    if bad:
        sys.exit(f"{path}: not hiragana in {bad[:5]}")
    return found


def main():
    command, rows_path, a_path, b_path = sys.argv[1:5]
    rows = read(rows_path)
    a, b = readings(a_path, rows), readings(b_path, rows)
    if command == "disputes":
        seed, disputes_path, key_path = int(sys.argv[5]), sys.argv[6], sys.argv[7]
        rng = random.Random(seed)
        with open(disputes_path, "w", encoding="utf-8") as disputes, open(key_path, "w", encoding="utf-8") as key:
            disputes.write("id\tsentence\tx\ty\n")
            key.write("id\tx\n")
            for r in rows:
                if a[r["id"]] != b[r["id"]]:
                    x, y, first = (a, b, "a") if rng.random() < 0.5 else (b, a, "b")
                    disputes.write(f"{r['id']}\t{r['sentence']}\t{x[r['id']]}\t{y[r['id']]}\n")
                    key.write(f"{r['id']}\t{first}\n")
        return
    key_path, verdicts_path = sys.argv[5], sys.argv[6]
    key = {r["id"]: r["x"] for r in read(key_path)}
    disputed = [r for r in rows if r["id"] in key]
    verdicts = answers(verdicts_path, "answer", disputed)
    sides = {"a": a, "b": b}
    counts = {"rows": len(rows), "agreed": len(rows) - len(key), "x_or_y": 0, "neither": 0, "unchanged_from_proposal": 0}
    writer = csv.writer(sys.stdout, delimiter="\t", lineterminator="\n", quoting=csv.QUOTE_NONE)
    writer.writerow(rows[0].keys())
    for r in rows:
        i = r["id"]
        if i not in key:
            kana = a[i]
        else:
            verdict = verdicts[i]
            x = sides[key[i]]
            y = sides["b" if key[i] == "a" else "a"]
            if verdict in ("x", "y"):
                kana = (x if verdict == "x" else y)[i]
                counts["x_or_y"] += 1
            elif KANA.fullmatch(verdict):
                kana = verdict
                counts["neither"] += 1
            else:
                sys.exit(f"{verdicts_path}: {i} answers {verdict!r}")
        counts["unchanged_from_proposal"] += kana == r["kana"]
        r["kana"] = kana
        writer.writerow(r.values())
    print(json.dumps(counts), file=sys.stderr)


if __name__ == "__main__":
    main()
