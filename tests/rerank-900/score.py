from pathlib import Path
import csv, sys
d=Path(__file__).resolve().parent
sources={'gemini':'Gemini 4 Neon','gpt63':'GPT‑6.3 Astra','opus':'Claude Opus 5.5'}
allrows=[]
for k in sys.argv[1:] or sources:
    with (d/f'{k}.tsv').open() as f:
        batch=list(csv.reader(f,delimiter='\t',quoting=csv.QUOTE_NONE))
    header=batch.pop(0)
    assert len(batch)==600
    allrows+=batch
assert len(set(r[3] for r in allrows))*2==len(allrows)
def status(a,b,y):
    if a==b:return '不變'
    if a==y:return '改錯'
    if b==y:return '改對'
    return '兩版皆錯'
def compare(rows,a,b):
    tags=[status(r[a],r[b],r[3]) for r in rows]
    return [tags.count(x) for x in ('改對','改錯','兩版皆錯')]
def exact(rows,i):
    return sum(r[3]==r[i] for r in rows)
def write(name,rows):
    with (d/name).open('w') as f:
        w=csv.writer(f,delimiter='\t',lineterminator='\n',quoting=csv.QUOTE_NONE)
        w.writerow(header+['舊版對新版','基礎對新版'])
        for r in rows:w.writerow(r+[status(r[8],r[9],r[3]),status(r[7],r[9],r[3])])
write('changes.tsv',[r for r in allrows if r[8]!=r[9]])
write('regressions.tsv',[r for r in allrows if r[7]==r[3]!=r[9]])
write('results.tsv',allrows)
print('句數',len(allrows)//2)
for mode in ['拼音','注音']:
    rows=[r for r in allrows if r[2]==mode]
    print(mode,'基礎/舊/新','舊至新','基礎至新','基礎至舊')
    for name in [*sources,'長詞','日常','全部']:
        group=[r for r in rows if name=='全部' or r[0].startswith(name) or r[1]==name]
        if group:print(name,len(group),[exact(group,j) for j in [7,8,9]],compare(group,8,9),compare(group,7,9),compare(group,7,8))
coverage={}
for name in sys.argv[1:] or sources:
    with (d/f'{name}-coverage.tsv').open() as f:
        for k,m,h in list(csv.reader(f,delimiter='\t'))[1:]:
            coverage[k,m]=int(h)
assert len(coverage)==len(allrows)
out=['# 整句模型重排驗證','',
     f'三組共 {len(allrows)//2} 句，每句分別以無聲調漢語拼音和帶聲調標準注音回放。以整句文字與原句完全相同為命中。每個輸入法各計一次，同一句的兩種輸入不視為兩個獨立樣本。','',
     '## 修正前後的首選結果','',
     '「重排前」是同一引擎完成音節解碼、尚未執行延後重排時的文字。舊版和新版都使用同一份正式模型，逐筆檢查按鍵及重排前文字一致。命中數以句為單位。「觸發」表示最後一次重排中，至少一條候選路徑因拆分詞尾而被扣分。','',
     '| 出題來源 | 輸入 | 句數 | 重排前 | 舊版 | 新版 | 新版完全命中率 | 觸發 | 首選變動 |',
     '|---|---|---:|---:|---:|---:|---:|---:|---:|']
for name in [*sources,'全部']:
    for m in ['拼音','注音']:
        g=[r for r in allrows if r[2]==m and (name=='全部' or r[0].startswith(name))]
        if not g:continue
        hits=sum(coverage[r[0],m]>0 for r in g)
        out.append(f'| {sources.get(name,name)} | {m} | {len(g)} | {exact(g,7)} | {exact(g,8)} | {exact(g,9)} | {exact(g,9)/len(g):.2%} | {hits} | {sum(r[8]!=r[9] for r in g)} |')
out+=['','## 重排本身帶來的得失','',
      '下表比較新版重排前後。改對指原本不符、重排後與原句相同。改錯指原本相同、重排後不符。代名詞與異體寫法也計入差異，不能直接將每次不符判為語意錯誤。','',
      '| 題組 | 輸入 | 改對 | 改錯 | 改了但仍不符 | 淨增加命中 |','|---|---|---:|---:|---:|---:|']
for group in ['長詞','日常','全部']:
    for mode in ['拼音','注音']:
        g=[r for r in allrows if r[2]==mode and (group=='全部' or r[1]==group)]
        a,b,c=compare(g,7,9)
        out.append(f'| {group} | {mode} | {a} | {b} | {c} | {a-b:+} |')
if len(allrows)==1800 and all(r[8]==r[9] for r in allrows):
    out[2:2]=['以下為第一階段詞尾修正（`806304a` 至 `625d6fe`）的結果。第二階段的局部評分及拆併詞修正請參閱[900 句複驗報告](verification.md)。**第一階段修正沒有改變這批 900 句的首選結果。** 新規則在 392 筆拼音、369 筆注音回放中對候選扣分，但最高分文字未變。另測的「候選字窗口」在新版拼音已修正。這批資料能證明該案例修復，以及在本批未觀察到首選退步，無法證明整體準確率提升。','']
out+=['','## 逐句核對' ,'',
      '以下列出新版重排前完全命中、重排後與原句不符的案例。最後一欄單獨標示舊版和新版之間是否有差異。','',
      '| 編號 | 輸入 | 原句 | 新版首選 | 舊版與新版不同 |','|---|---|---|---|---|']
for r in allrows:
    if r[3]==r[7]!=r[9]:
        out.append(f'| {r[0]} | {r[2]} | {r[3]} | {r[9]} | {"是" if r[8]!=r[9] else "否"} |')
out+=['','### 判讀差異時要注意的案例','',
    '- 代名詞未必能從單句確定。opus-193、opus-204 出現「他／她」互換，opus-103 將「他」改為「它」，應按指涉對象判讀。',
    '- 用字差異包括 gpt63-074「紀錄／記錄」、opus-097「計畫／計劃」、opus-211「週末／周末」、gemini-140「綑／捆」和 gemini-300「週／周」。以上保留在逐字比對中。',
    '- 優先追查會改變語意的案例，例如 gemini-098「年終獎金發多少／罰多少」、gpt63-121「整台在晃／再晃」、opus-272「在家種花／在家中花」。這三項在兩版都存在。']
out+=['','## 對照案例與限制' ,'',
    '- 另以「候選字窗口」作陽性對照，不列入三組統計。輸入 `houxuanzichuangkou`，兩版初始解碼皆為「候選字窗口」，舊版重排為「候選資窗口」，新版保留「候選字窗口」。帶聲調注音在兩版都正確。',
    '- 每位作者前 150 句以三字以上詞彙為主，後 150 句為一般生活用語。類型依出題指示區分，不保證每句都觸發調分。',
    '- 使用專案自動標音工具，未逐句人工校音。多音字、異體字與輸入法詞庫重疊均可能影響命中率。這組合成語料用於版本間比較，不代表使用者整體輸入準確率。',
    '- 測試 Linux 核心組字引擎，無個人學習、上下文或手動選字。測的是確認末音節後的整句重排，未模擬系統輸入視窗或按鍵送出。','',
    '## 重現方式','',
    '比較 [806304a](https://github.com/KoukeNeko/Project-Key/commit/806304a) 與 [625d6fe](https://github.com/KoukeNeko/Project-Key/commit/625d6fe)。兩版核心只有解碼器實作不同。使用 Linux 既有的 McBopomofo 建置目錄與 2026-12-11 模型，從專案根目錄執行。','',
    '```bash','set -e','sha256sum -c tests/rerank-900/models.sha256','build=$(mktemp -d)','bash tests/rerank-900/build.sh "$build"','python3 tests/rerank-900/run.py "$build" gemini gpt63 opus','python3 tests/rerank-900/coverage.py "$build" gemini gpt63 opus','python3 tests/rerank-900/score.py','```','',
    '逐筆結果在 [results.tsv](results.tsv)，兩版首選不同的項目在 [changes.tsv](changes.tsv)，新版重排前正確、重排後不符的項目在 [regressions.tsv](regressions.tsv)。各組的 `-coverage.tsv` 記錄額外量測的扣分次數，已逐筆核對量測版與未插入計數器的新版輸出一致。']
if len(allrows)==1800:
    (d/'README.md').write_text('\n'.join(out)+'\n')
