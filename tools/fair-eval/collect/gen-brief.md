# 生成類文字的撰寫指示

第三批測試集（`PROTOCOL.md` 第 7 節）有 13 個分類找不到授權允許、又能確認發布日期的真人文字，改由語言模型撰寫。12 月 14 日另增 `gazette` 與 `travel` 兩類：原訂的真實來源無法使用（`PROTOCOL.md` 第 7.1 節），改以相同方式撰寫。每個分類由三家廠商的模型（Anthropic Claude Opus 5.5、OpenAI GPT-6.2 Sol、Google Gemini 4 Neon）各寫 100 則，每個模型、每個分類各用一個獨立的工作階段：沒有對話紀錄，不讀取本儲存庫，也不上網。

下面的指示原文照錄。`{register}`、`{description}`、`{lengths}`、`{out}` 依分類代入，各分類代入的文字列於其後的表。

```text
Write 100 short pieces of text in Taiwan Mandarin for one category of writing. They will be part of a test set for Chinese input methods, so they must read like text a real person in Taiwan wrote in that setting.

Category: {description}

Do this from your own knowledge only. Do not open or read any file, do not search the web, and do not look at the repository in the working directory. The only tool action you take is writing the output file.

Content:
- Cover the category's range evenly: different topics, situations, purposes and tones. Do not write 100 variations of one template, and avoid repeating sentence openings.
- Each piece stands alone and is a few clauses to a few sentences long. Lengths in Han characters, punctuation not counted: {lengths}
- Use Taiwan vocabulary and Traditional characters as used in Taiwan (e.g. 計程車、影片、軟體、網路、資料庫、品質、列印).
- Allowed characters: Han characters and the full-width punctuation ，。？！、；：「」 only. No Latin letters, no English words, no Arabic or full-width digits (write numbers in Chinese characters, e.g. 三點半、兩百塊、百分之五), no emoji, no 注音 symbols, no Hokkien written in non-standard characters, and nothing that needs non-Han characters. Where the category usually mixes in English terms or figures, write the sentences that a careful writer would put wholly in Chinese; do not force a transliteration nobody uses.
- No names of real people, and no real case numbers, company announcements or quoted passages from existing works. Invented names, and store, brand and place names written in Han characters, are fine.
- Don't try to make the text hard or easy for an input method. Write the way people in that setting ordinarily write.

Output: write the pieces to {out}/{register}.txt, UTF-8 without BOM, one piece per line, nothing else in the file (no numbering, no headings, no blank lines). Create the folder if it is missing. Reply with only the line count.
```

`{out}` 是每個模型各自的資料夾，位於本儲存庫之外。代入後的指示全文就是工作階段收到的唯一訊息。`{lengths}` 有兩種：

- 短：`about a third with 5–15, a third with 16–35, and a third with 36–70.`
- 長：`about a third with 20–40, a third with 41–70, and a third with 71–110.`

| `{register}` | 分類 | 長度 | `{description}` |
|---|---|---|---|
| `legal` | 法律 | 長 | Legal writing as found in Taiwan: reasoning passages of court judgments (civil, criminal, administrative, family), indictments, contract clauses, legal attest letters, lawyers' opinions and legal advice columns. Parties are named by role (原告、被告、上訴人、承租人) or by invented names. |
| `academic` | 學術 | 長 | Academic writing: abstracts and body paragraphs of theses, journal papers and research reports, across the natural sciences, engineering, medicine, the social sciences, the humanities, education and business. |
| `finance` | 財經商業 | 長 | Finance and business writing: listed companies' announcements, earnings commentary, market and industry reports, analysts' notes, explanations of bank, insurance and fund products, and personal finance articles. |
| `tech` | 科技技術 | 長 | Technical writing about computing and electronics: software documentation, tutorials, release notes, troubleshooting guides, help-desk answers and hardware reviews. |
| `education` | 教育 | 長 | School material from elementary to senior high school: textbook paragraphs (國語、社會、自然、公民、歷史、地理、健康), exam question stems, lesson instructions, and teachers' notices to students and parents. |
| `subtitle` | 影音字幕 | 短 | Subtitles of television programmes and online videos, each piece a run of a few consecutive subtitle lines: news narration, documentaries, talk and variety shows, cooking and travel programmes, drama dialogue, and video creators' narration. |
| `chat` | 日常口語 | 短 | Everyday messages people type to family, friends and coworkers in LINE or Messenger: plans, errands, small complaints, questions, replies, thanks and apologies. Colloquial particles (啦、喔、欸、吧、嗎、耶、囉、齁) are fine where natural. |
| `forum` | 論壇社群 | 短 | Posts and comments on forums and social media in Taiwan: asking for advice, sharing experiences, complaining, and discussing news, shows, games, relationships, work, school and gadgets. |
| `prompt` | 向 AI 提問 | 短 | What people type to an AI assistant or a search box: questions, requests to write, translate, summarise, explain, plan or compare, with the background they give and their follow-ups. |
| `review` | 評論心得 | 短 | Reviews written by customers and audiences: restaurants, cafés, hotels, things bought online, films, dramas, books, games, apps, clinics and courses, favourable and unfavourable. |
| `service` | 客服與工作訊息 | 短 | Customer service and workplace messages: customers' enquiries and complaints and the replies to them, order, delivery and refund notices, appointment reminders, work e-mails, meeting notices, leave requests, handover notes and announcements to staff. |
| `prose` | 文學散文 | 長 | Literary prose: passages of essays, short stories and novels, including narration, description, dialogue and inner thought, across genres such as memoir, travel writing, romance, mystery and fantasy. |
| `verse` | 歌詞與詩 | 短 | Song lyrics and modern poems, each piece one verse or stanza with its lines joined by ，: ballads, rock, folk, rap, children's songs and free verse. |
| `gazette` | 法規公文 | 長 | Official regulatory and administrative writing as published in Taiwan's government gazettes and sent as official documents: announcements of new and amended regulations, explanatory notes on amended articles, administrative orders and rules, public notices (公告) of agencies, notices of hearings and previews of draft regulations, and official letters (公文) between agencies and to the public. Agencies are named by kind (本部、本署、縣政府) or by invented names. |
| `travel` | 地理旅遊 | 長 | Travel and place writing about Taiwan: tourism bureaus' and organisers' descriptions of festivals, events and exhibitions, introductions to scenic spots, trails, old streets, museums, hot springs, islands and night markets, suggested itineraries, transport, opening-hours and ticket information, and travel guide entries. Place names are real or invented, written in Han characters. |

## 撰寫紀錄

十三個分類於 2026 年 12 月 13 日執行，共 39 個工作階段，每個只收到上面代入後的指示全文。

| 模型 | 型號 | 各分類行數 |
|---|---|---|
| Anthropic Claude Opus 5.5 | `claude-opus-5-5` | 財經商業 98，其餘 12 類各 100 |
| OpenAI GPT-6.2 Sol | `gpt-6.2-sol` | 13 類各 100 |
| Google Gemini 4 Neon | `gemini-4-neon` | 13 類各 100 |

- 3,898 則全部只含指示允許的字元，分類內沒有重複的句子（`collect/written.py` 的檢查）。
- Opus 的財經商業只有 98 則，且最長 55 個漢字，沒有指示要求的 71–110 字一段。照實收錄，不重寫。
- 法律類先以「讀取指示檔並照做」的方式試派過一次：GPT 要求確認而未動筆，Opus 與 Gemini 的工作階段在寫出任何檔案之前取消。三個模型隨後都改為直接收指示全文，上表是這一次的結果。
- `collect/written.py` 把三個模型的文字依分類合併成 `make_testset.py` 讀取的檔案，每則的來源記為 `written:<模型>:<分類>:<行號>`，不增刪也不改動文字。

`gazette` 與 `travel` 於 2026 年 12 月 14 日執行，共 6 個工作階段，指示與型號同上。三個模型兩類各寫 100 則，共 600 則，全部只含指示允許的字元，分類內沒有重複的句子。Opus 的 `travel` 有一則 111 個漢字，超出指示的 110 字上限；照實收錄，不重寫。
