#!/usr/bin/env python3
"""Writes the training text of japanese-sentence.bin (JAPANESE.md) to stdout.

Usage: japanese_corpus.py --wiki train-00000-of-00015.parquet --aozora aozorabunko-dedupe-clean.jsonl.gz
                          --wikinews jawikinews-latest-pages-articles.xml.bz2 --tatoeba jpn_sentences.tsv.bz2
                          --exclude ../../tests/fair-ja/fresh-2026-12-ja.tsv > corpus.txt

Needs pyarrow and mwparserfromhell. Lines containing a clause of 10 or more characters from an --exclude
test set are dropped. Characters written per source go to stderr.
"""
import argparse
import bz2
import csv
import gzip
import html
import json
import re
import sys

import mwparserfromhell
import pyarrow.parquet as pq

WIKI_CHARACTERS = 250_000_000
TATOEBA_REPEATS = 5


def main():
    parser = argparse.ArgumentParser()
    for source in ("wiki", "aozora", "wikinews", "tatoeba"):
        parser.add_argument(f"--{source}", required=True)
    parser.add_argument("--exclude", nargs="*", default=[])
    args = parser.parse_args()

    clauses = [row["sentence"] for path in args.exclude
               for row in csv.DictReader(open(path, encoding="utf-8"), delimiter="\t", quoting=csv.QUOTE_NONE)
               if len(row["sentence"]) >= 10]
    held_out = re.compile("|".join(map(re.escape, clauses))) if clauses else None
    counts = {"dropped_lines": 0}

    def write(source, text):
        for line in text.split("\n"):
            if held_out and held_out.search(line):
                counts["dropped_lines"] += 1
                continue
            sys.stdout.write(line + "\n")
            counts[source] = counts.get(source, 0) + len(line)

    wiki = pq.ParquetFile(args.wiki)
    for group in range(wiki.num_row_groups):
        for text in wiki.read_row_group(group, columns=["text"]).column("text").to_pylist():
            write("wiki", text)
        if counts["wiki"] > WIKI_CHARACTERS:
            break
    for line in gzip.open(args.aozora, "rt", encoding="utf-8"):
        work = json.loads(line)
        meta = work["meta"]
        if meta["文字遣い種別"] == "新字新仮名" and meta["作品著作権フラグ"] == "なし" and meta["人物著作権フラグ"] == "なし":
            write("aozora", work["text"])
    page, namespace = None, None
    for line in bz2.open(args.wikinews, "rt", encoding="utf-8"):
        if "<ns>" in line:
            namespace = line.strip()
        if "<text" in line:
            page = [line.split(">", 1)[1]]
        elif page is not None:
            page.append(line)
        if page is not None and "</text>" in line:
            body = "".join(page).rsplit("</text>", 1)[0]
            page = None
            if namespace == "<ns>0</ns>" and not body.startswith("#"):  # an article, not a redirect
                write("wikinews", mwparserfromhell.parse(html.unescape(body)).strip_code())
    for line in bz2.open(args.tatoeba, "rt", encoding="utf-8"):
        fields = line.rstrip("\n").split("\t")
        if len(fields) >= 3:
            for _ in range(TATOEBA_REPEATS):
                write("tatoeba", fields[2])
    print(json.dumps(counts), file=sys.stderr)


if __name__ == "__main__":
    main()
