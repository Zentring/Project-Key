#!/bin/bash
set -euo pipefail
root=$(git rev-parse --show-toplevel)
cd "$root"
out=${1:?請提供暫存目錄絕對路徑}
mkdir -p "$out"
git archive 625d6fe core/engine | tar -x -C "$out"
git show 806304a:core/engine/model/LatticeDecoder.cpp > "$out/old.cpp"
mcb="$root/platforms/linux/build/mcbopomofo"
flags=(-O3 -std=c++20 -pthread -I"$out/core/engine" -I"$mcb/Source/Engine")
cp tests/rerank-900/replay.cpp "$out/"
cd "$out"
src=core/engine
export CXX=${CXX:-c++}
printf '%s\n' replay.cpp old.cpp "$src"/model/{LatticeDecoder,Lexicon,Bigram,CharModel,SentenceModel,PersonalModel,UserChoices,MixedWords,InputMacro}.cpp "$src"/engines/{Composer,GridComposer,zhuyin/ZhuyinComposer,pinyin/Reading,pinyin/PinyinIndex,pinyin/PinyinComposer,japanese/JapaneseComposer}.cpp | xargs -P4 -n1 "$CXX" "${flags[@]}" -c
for version in 806304a 625d6fe; do
  decoder=old.o
  if [[ $version == 625d6fe ]]; then decoder=LatticeDecoder.o; fi
  "$CXX" -pthread -o "$version" "$decoder" replay.o {Lexicon,Bigram,CharModel,SentenceModel,PersonalModel,UserChoices,MixedWords,InputMacro,Composer,GridComposer,ZhuyinComposer,Reading,PinyinIndex,PinyinComposer,JapaneseComposer}.o "$mcb"/{libMcBopomofoLMLib.a,Mandarin/libMandarinLib.a,gramambular2/libgramambular2_lib.a}
done
