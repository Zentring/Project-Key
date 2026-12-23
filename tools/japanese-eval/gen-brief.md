# 日文生成文字的撰寫指示

盲測集 `written` 類的文字由三家廠商的語言模型各寫 100 則：Claude Opus 5.5、GPT-6.2 Sol、Gemini 4 Neon。
三者收到相同的指示（下方原文），撰寫時不讀取任何檔案、不上網搜尋，也不接觸任何輸入法或其輸出。
寫完的原文保存在 `tests/fair-ja/annotation/written/`。開發集另由 Claude Sonnet 5.5 依同一份指示（則數改為 150，比例相同）另寫一批，與盲測集無關。

## 指示原文

> Write 100 messages in natural Japanese, the way ordinary people in Japan type them on a phone or computer today.
> Mix of situations: 40 LINE-style messages between friends or family, 30 work messages (email or chat to colleagues or clients),
> 30 everyday writing (a diary line, a social media post, a review of a shop or product, a note to a neighbour).
> Each message is one to three sentences. Write as a typical person would: ordinary choices of kanji and kana,
> ordinary punctuation. Do not try to make the text easy or hard for a Japanese input method, and do not use emoji.
> Do not read any files, do not search the web and do not run any programs. Output only the 100 messages,
> one per line, without numbering, and write them to the file named in the task.
