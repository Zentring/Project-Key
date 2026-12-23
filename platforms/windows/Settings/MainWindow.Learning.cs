using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace ProjectKey.Settings;

public sealed partial class MainWindow {
  private async void OnManageLearning(object sender, RoutedEventArgs e) => await new LearningDialog(UserDataFolder()).Show(Root.XamlRoot);

  private async void OnEditPhrases(object sender, RoutedEventArgs e) {
    await OpenUserFile(EditPhrases, "phrases.txt", "# 自訂詞彙\n# 每行寫一個詞，輸入法會自動推算讀音。若讀音不符，可在詞後加一個空格，再寫注音或拼音。\n# 以下三種寫法擇一。使用範例時，請移除行首的 # 和空格。\n# 小鍵\n# 小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n# 小鍵 xiao3-jian4\n#\n# 用 - 連接音節，中間不留空格。\n# 注音一聲不標，其他聲調標在音節後，輕聲也放在最後（如 ㄉㄜ˙）。\n# 漢語拼音可跨方案共用，聲調用 1 到 5 表示，5 為輕聲，省略數字則不限聲調。\n# 讀音後可加 @zhuyin 或 @pinyin 限定輸入方式。\n# 加 @nospeech 停用語音提示，或加 @ja=と-う-きょ-う 指定日文讀音。\n# 加 @key=tokyo 可自訂縮寫。按 Ctrl+Shift+; 後可用縮寫、倉頡或速成查詞。\n# 以 # 開頭的行會略過。存檔後，下次打字時生效。\n", "自訂詞");
  }

  // The same for the words that are never offered (exclude-phrases.txt).
  private async void OnEditExcluded(object sender, RoutedEventArgs e) {
    await OpenUserFile(EditExcluded, "exclude-phrases.txt", "# 排除詞\n# 每行寫一個不想在候選列表看到的詞，輸入法會自動推算讀音。\n# 若要指定讀音，請在詞後加一個空格，再寫注音或拼音。\n# 以下三種寫法擇一。使用範例時，請移除行首的 # 和空格。\n# 小鍵\n# 小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n# 小鍵 xiao3-jian4\n#\n# 用 - 連接音節，中間不留空格。\n# 注音一聲不標，其他聲調標在音節後，輕聲也放在最後（如 ㄉㄜ˙）。\n# 漢語拼音可跨方案共用，聲調用 1 到 5 表示，5 為輕聲，省略數字則不限聲調。\n# 讀音後可加 @zhuyin 或 @pinyin 限定輸入方式。\n# 選字時按 Delete 也能將候選詞加入排除詞清單。\n# 以 # 開頭的行會略過。存檔後，下次打字時生效。\n", "排除詞");
  }

  // 日's, with kana readings (core/engine JapanesePhrasesPath).
  private async void OnEditJapanesePhrases(object sender, RoutedEventArgs e) {
    await OpenUserFile(EditJapanesePhrases, "japanese-phrases.txt", "# 每行一個日文詞：詞、空白、平假名讀音\n# 讀音的假名以 - 連接，中間不留空白\n# 例：漢字 か-ん-じ\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n", "日文自訂詞");
  }

  private async void OnEditJapaneseExcluded(object sender, RoutedEventArgs e) {
    await OpenUserFile(EditJapaneseExcluded, "japanese-exclude-phrases.txt", "# 每行一個不要出現的日文詞：詞、空白、讀音，格式同日文自訂詞\n# 選字時按 Delete 也會加到這裡\n# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n", "日文排除詞");
  }

  [DllImport("ProjectKeyStats.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
  [DefaultDllImportSearchPaths(DllImportSearchPath.AssemblyDirectory)]
  [return: MarshalAs(UnmanagedType.LPUTF8Str)]
  private static extern string? ReadPhraseText(string file);

  [DllImport("ProjectKeyStats.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
  [DefaultDllImportSearchPaths(DllImportSearchPath.AssemblyDirectory)]
  private static extern int SavePhraseText(string file, [MarshalAs(UnmanagedType.LPUTF8Str)] string original,
                                          [MarshalAs(UnmanagedType.LPUTF8Str)] string text);

  private async Task OpenUserFile(Button button, string name, string header, string title) {
    string file = Path.Combine(UserDataFolder(), name);
    string? original;
    while (true) {
      try {
        original = ReadPhraseText(file);
      } catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException) {
        original = null;
      }
      if (original != null) break;
      var error = new ContentDialog {
        XamlRoot = Root.XamlRoot, Title = InterfaceLanguage.Text(title),
        Content = StorageMessage("無法開啟"), PrimaryButtonText = InterfaceLanguage.Text("重試"),
        CloseButtonText = InterfaceLanguage.Text("取消")
      };
      if (await error.ShowAsync() != ContentDialogResult.Primary) return;
    }
    var editor = new TextBox {
      AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, Height = 340,
      IsSpellCheckEnabled = false, IsTextPredictionEnabled = false,
      Text = original.Length == 0 ? header : original
    };
    var warning = new InfoBar { Severity = InfoBarSeverity.Error, IsClosable = false };
    var content = new StackPanel { Spacing = 8 };
    content.Children.Add(warning);
    content.Children.Add(editor);
    var dialog = new ContentDialog {
      XamlRoot = Root.XamlRoot, Title = InterfaceLanguage.Text(title), Content = content,
      PrimaryButtonText = InterfaceLanguage.Text("儲存"), CloseButtonText = InterfaceLanguage.Text("取消")
    };
    dialog.PrimaryButtonClick += (_, e) => {
      string text = editor.Text.ReplaceLineEndings("\n");
      try {
        if (!text.Contains('\0') && SavePhraseText(file, original, text) != 0) return;
        warning.Message = StorageMessage("無法儲存");
      } catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException) {
        warning.Message = InterfaceLanguage.Text("無法儲存");
      }
      e.Cancel = true;
      warning.IsOpen = true;
      dialog.PrimaryButtonText = InterfaceLanguage.Text("重試");
    };
    await dialog.ShowAsync();
  }

  // Shows the folder of the user's files (phrases.txt, exclude-phrases.txt, personal.txt) in Explorer.
  private void OnShowFolder(object sender, RoutedEventArgs e) {
    try {
      Directory.CreateDirectory(UserDataFolder());
      // The folder is this app's own, not input.
      Process.Start(new ProcessStartInfo(UserDataFolder()) { UseShellExecute = true });  // nosemgrep
    } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.ComponentModel.Win32Exception) {
      ShowFolder.Content = InterfaceLanguage.Text("無法開啟");
    }
  }
}
