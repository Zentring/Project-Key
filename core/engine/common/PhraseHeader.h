#pragma once

#include "common/PrivateFile.h"

namespace ProjectKey {

// Only replace complete shipped headers. Keep edited comments and all bytes after the header.
inline void MigratePhraseHeader(const std::filesystem::path& file, const std::string& header) {
  namespace fs = std::filesystem;
  const bool excluded = file.filename() == "exclude-phrases.txt";
  if (!excluded && file.filename() != "phrases.txt") return;
  std::error_code ec;
  if (!fs::is_regular_file(fs::symlink_status(file, ec)) || fs::hard_link_count(file, ec) != 1) return;
  auto size = fs::file_size(file, ec);
  if (ec || size > 16 * 1024 * 1024) return;
  std::ifstream in(file, std::ios::binary);
  std::string data(size, '\0');
  if (!in.read(data.data(), size) || data.find('\0') != std::string::npos) return;
  in.close();
  size_t start = data.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
  auto lf = data.find('\n');
  bool crlf = lf != std::string::npos && lf && data[lf - 1] == '\r';
  auto lines = [crlf](std::string text) {
    if (crlf) for (size_t i = 0; (i = text.find('\n', i)) != std::string::npos; i += 2) text.insert(i, 1, '\r');
    return text;
  };
  size_t count = 0;
  if (data[start] == '#') {
    static constexpr const char* legacy[] = {
    "# 每行一個詞：詞、空白、注音\n# 注音的音節以 - 連接，中間不留空白\n# 一聲不標；其他聲調寫在音節後，輕聲寫 ˙（ㄉㄜ˙）\n# 例：小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個不要出現的詞：詞、空白、注音，格式同自訂詞\n# 選字時按 Delete 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個不要出現的詞：詞、空白、注音，格式同自訂詞\n# 選字時按 ⌦ 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個詞：詞、空白、注音或拼音\n# 音節以 - 連接，中間不留空白\n# 注音一聲不標；其他聲調寫在音節後，輕聲寫 ˙（ㄉㄜ˙）\n# 拼音依目前選用的方案；聲調寫成音節後的 1 到 5（輕聲寫 5），不寫則不限聲調\n# 例：小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ，或 小鍵 xiao3-jian4\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個不要出現的詞：詞、空白、注音或拼音，格式同自訂詞\n# 選字時按 Delete 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個不要出現的詞：詞、空白、注音或拼音，格式同自訂詞\n# 選字時按 ⌦ 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個詞：可只寫詞（自動補讀音），或寫 詞、空白、注音或拼音（指定破音字讀音）\n# 音節以 - 連接，中間不留空白\n# 注音一聲不標；其他聲調寫在音節後，輕聲寫 ˙（ㄉㄜ˙）\n# 拼音依目前選用的方案；聲調寫成音節後的 1 到 5（輕聲寫 5），不寫則不限聲調\n# 例：林曉楓，或 小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ，或 小鍵 xiao3-jian4\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個不要出現的詞：可只寫詞，或寫 詞、空白、注音或拼音，格式同自訂詞\n# 選字時按 Delete 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    "# 每行一個不要出現的詞：可只寫詞，或寫 詞、空白、注音或拼音，格式同自訂詞\n# 選字時按 ⌦ 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n",
    };
    for (auto old : legacy) {
      if (excluded != (std::string_view(old).find("# 每行一個不要出現的詞") == 0)) continue;
      auto prefix = lines(old);
      if (data.compare(start, prefix.size(), prefix) == 0) {
        count = prefix.size();
        break;
      }
    }
    if (!count) return;
  }
  SavePrivateFile(Utf8(file), [&](std::ofstream& out) {
    out << data.substr(0, start) << lines(header) << data.substr(start + count);
    // An input service may have appended a phrase while we were preparing the replacement.
    out.flush();
    std::ifstream current(file, std::ios::binary);
    std::string check(size, '\0');
    if (!current.read(check.data(), size) || check != data || current.peek() != EOF || current.bad())
      out.setstate(std::ios::failbit);
  });
}

}  // namespace ProjectKey
