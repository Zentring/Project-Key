#!/usr/bin/env python3
"""Builds core/data/english-words.txt, the words the engine takes letters typed among Zhuyin for English.

Full rebuild from SCOWL Hunspell files (merging tools/english-words/extra/*.txt):
  tools/english-words/build-english-words.py --aff en_US.aff --dic en_US.dic --output core/data/english-words.txt

Merge extra word lists into an existing english-words.txt without needing the SCOWL zip:
  tools/english-words/build-english-words.py --merge core/data/english-words.txt --output core/data/english-words.txt

The inputs are en_US.aff and en_US.dic from SCOWL's Hunspell dictionary, which is SCOWL's size 60 list:
  https://downloads.sourceforge.net/project/wordlist/speller/2020.12.07/hunspell-en_US-2020.12.07.zip
  sha256 616348ad645a716d91c8a6645065e710f15e9dda3ffef60cdf7ec8a4e27975af
Each word's affixes are expanded as Hunspell does. The output keeps the words keys can type, letters only, in
lowercase, sorted, one a line. Words flagged NOSUGGEST (taboo words) are left out, as typing offers the words
and Hunspell offers none of those. The words are under SCOWL's license (core/data/SCOWL-LICENSE.txt).
"""
import argparse
import re
from pathlib import Path

HEADER = """\
# English words typed among Zhuyin: SCOWL's en_US Hunspell dictionary (size 60, 2020.12.07), affixes expanded,
# plus tools/english-words/extra/*.txt, in lowercase. Made by tools/english-words/build-english-words.py;
# base list under SCOWL's license (SCOWL-LICENSE.txt).
"""
LETTERS = re.compile("[A-Za-z]+")
DEFAULT_EXTRA = Path(__file__).resolve().with_name("extra")


def read_affixes(path):
    """Each affix flag's (is a prefix, combines with the other kind, [(strip, add, condition)]), and the flags
    of the words to leave out."""
    affixes, skip = {}, set()
    lines = open(path, encoding="utf-8").read().splitlines()
    i = 0
    while i < len(lines):
        fields = lines[i].split()
        i += 1
        if len(fields) == 2 and fields[0] in ("NOSUGGEST", "ONLYINCOMPOUND"):
            skip.add(fields[1])
        elif len(fields) == 4 and fields[0] in ("PFX", "SFX"):
            prefix = fields[0] == "PFX"
            rules = []
            for line in lines[i : i + int(fields[3])]:
                _, _, strip, add, *condition = line.split()
                condition = condition[0] if condition else "."
                rules.append((
                    "" if strip == "0" else strip,
                    "" if add == "0" else add,
                    re.compile("^" + condition if prefix else condition + "$"),
                ))
            affixes[fields[1]] = (prefix, fields[2] == "Y", rules)
            i += int(fields[3])
    return affixes, skip


def affixed(word, affix):
    prefix, _, rules = affix
    for strip, add, condition in rules:
        if not condition.search(word):
            continue
        if prefix and word.startswith(strip):
            yield add + word[len(strip):]
        elif not prefix and word.endswith(strip):
            yield word[: len(word) - len(strip)] + add


def read_word_list(path):
    words = set()
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if not LETTERS.fullmatch(line):
                raise SystemExit(f"{path}: invalid word '{line}' (expected ASCII letters only)")
            words.add(line.lower())
    return words


def read_word_lists(path):
    p = Path(path)
    if p.is_dir():
        words = set()
        for child in sorted(p.glob("*.txt")):
            if child.is_file():
                words.update(read_word_list(child))
        return words
    return read_word_list(p) if p.is_file() else set()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--aff")
    parser.add_argument("--dic")
    parser.add_argument("--merge", help="Existing english-words.txt to merge --extra into")
    parser.add_argument("--extra", default=str(DEFAULT_EXTRA), help="Supplementary word list file or directory (default: extra/)")
    parser.add_argument("--output", required=True)
    args = parser.parse_args()

    words = set()
    if args.merge:
        words.update(read_word_list(args.merge))
    elif args.aff and args.dic:
        affixes, skip = read_affixes(args.aff)
        with open(args.dic, encoding="utf-8") as dic:
            next(dic)  # the count
            for line in dic:
                stem, _, flags = line.strip().partition("/")
                if not stem or skip & set(flags):
                    continue
                prefixes = [affixes[f] for f in flags if f in affixes and affixes[f][0]]
                suffixes = [affixes[f] for f in flags if f in affixes and not affixes[f][0]]
                forms = {stem}
                for suffix in suffixes:
                    forms.update(affixed(stem, suffix))
                for prefix in prefixes:
                    for form in affixed(stem, prefix):
                        forms.add(form)
                        # A prefix and a suffix together when both say so (cross product).
                        for suffix in suffixes:
                            if prefix[1] and suffix[1]:
                                forms.update(affixed(form, suffix))
                words.update(form.lower() for form in forms if LETTERS.fullmatch(form))
    else:
        parser.error("provide either --aff/--dic or --merge")

    if args.extra:
        words.update(read_word_lists(args.extra))

    with open(args.output, "w", encoding="utf-8", newline="\n") as out:
        out.write(HEADER)
        out.write("".join(word + "\n" for word in sorted(words)))
    print(f"{len(words)} words")


if __name__ == "__main__":
    main()
