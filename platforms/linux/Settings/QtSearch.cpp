// The settings window's search (common/SettingsSearch.h): a field over the sidebar, whose results stand in
// for the pages while it has text.
#include <QAbstractButton>
#include <QCheckBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QRubberBand>
#include <QScrollArea>
#include <QTimer>

#include "Qt.h"
#include "common/SettingsSearch.h"

namespace {

// The settings the search finds, and FindSettings's list of them.
struct SearchedSettings {
  struct Setting {
    QString title;
    int page;
    QWidget* control;
  };
  std::vector<Setting> settings;
  std::string lines;
};

// What the pages' forms have, once they are filled and before TranslateWindow changes their text.
SearchedSettings ListSettings(const std::vector<QScrollArea*>& pages, const std::vector<const char*>& pageTitles) {
  std::vector<SearchedSettings::Setting> settings;
  std::vector<std::vector<std::string>> lines;
  for (size_t page = 0; page < pages.size(); page++) {
    for (auto* form : pages[page]->widget()->findChildren<QFormLayout*>()) {
      QString group;
      for (int i = 0; i < form->rowCount(); i++) {
        auto* name = form->itemAt(i, QFormLayout::LabelRole);
        auto* field = form->itemAt(i, QFormLayout::FieldRole);
        if (!field) field = form->itemAt(i, QFormLayout::SpanningRole);
        if (!field) continue;
        // 繁體中文 and 簡體中文 are a line of their switch and its layouts.
        QWidget* control = field->layout() && field->layout()->count() ? field->layout()->itemAt(0)->widget() : field->widget();
        auto* label = name ? qobject_cast<QLabel*>(name->widget()) : nullptr;
        auto* text = qobject_cast<QLabel*>(control);
        if (!label && text) {
          if (text->font().bold()) group = text->text();                  // a heading
          else if (!lines.empty()) lines.back().push_back(text->text().toStdString());  // the note under a setting
          continue;
        }
        auto* button = qobject_cast<QAbstractButton*>(control);
        if (!label && (!button || (field->layout() && !qobject_cast<QCheckBox*>(button)))) continue;
        QString title = label ? label->text() : button->text();
        if (title.endsWith("：")) title.chop(1);
        std::vector<std::string> line = {title.toStdString(), pageTitles[page], group.toStdString()};
        if (auto* choice = qobject_cast<QComboBox*>(control)) {
          for (int option = 0; option < choice->count(); option++) line.push_back(choice->itemText(option).toStdString());
        }
        if (QVariant more = control->property("searchOptions"); more.isValid()) line.push_back(more.toString().toStdString());
        lines.push_back(line);
        settings.push_back({title, static_cast<int>(page), control});
      }
    }
  }
  std::string list;
  for (const auto& line : lines) list += ProjectKey::SettingLine(line);
  return {settings, list};
}

// Goes to a setting's page and marks the setting there for a moment.
void OpenSetting(QListWidget* sidebar, const std::vector<QScrollArea*>& pages, const SearchedSettings::Setting& setting) {
  for (int i = 0; i < sidebar->count(); i++) {
    QVariant page = sidebar->item(i)->data(Qt::UserRole);
    if (page.isValid() && page.toInt() == setting.page) sidebar->setCurrentRow(i);
  }
  // Once the page is laid out.
  QTimer::singleShot(0, setting.control, [scroll = pages[setting.page], control = setting.control] {
    scroll->ensureWidgetVisible(control, 0, scroll->height() / 3);
    control->setFocus(Qt::TabFocusReason);
    // Not every style shows the focus, and a disabled control takes none.
    auto* mark = new QRubberBand(QRubberBand::Rectangle, control->parentWidget());
    mark->setGeometry(control->geometry().adjusted(-3, -3, 3, 3));
    mark->show();
    QTimer::singleShot(1500, mark, &QObject::deleteLater);
  });
}

}  // namespace

void AddSearch(QVBoxLayout* side, QListWidget* sidebar, const std::vector<QScrollArea*>& pages, const std::vector<const char*>& pageTitles) {
  const SearchedSettings searched = ListSettings(pages, pageTitles);
  auto* search = new QLineEdit;
  search->setObjectName("search");
  search->setClearButtonEnabled(true);
  auto* results = new QListWidget;
  results->setWordWrap(true);
  results->hide();
  auto* none = DimLabel("沒有符合的設定");
  none->setAlignment(Qt::AlignCenter);
  none->hide();
  side->insertWidget(0, search);
  side->addWidget(results, 1);
  side->addWidget(none, 1);
  QObject::connect(search, &QLineEdit::textChanged, results, [=](const QString& query) {
    results->clear();
    for (size_t found : ProjectKey::FindSettings(query.toStdString(), searched.lines)) {
      const SearchedSettings::Setting& setting = searched.settings[found];
      if (setting.control->isHidden()) continue;  // it applies only with another setting on
      auto* item = new QListWidgetItem(
          QString("%1\n%2").arg(Interface::Tr(setting.title.toUtf8().constData()), Interface::Tr(pageTitles[setting.page])), results);
      item->setData(Qt::UserRole, static_cast<int>(found));
    }
    bool searching = !query.trimmed().isEmpty();
    sidebar->setVisible(!searching);
    results->setVisible(searching && results->count());
    none->setVisible(searching && !results->count());
  });
  auto open = [=](QListWidgetItem* item) {
    OpenSetting(sidebar, pages, searched.settings[item->data(Qt::UserRole).toInt()]);
  };
  QObject::connect(results, &QListWidget::itemClicked, open);
  QObject::connect(results, &QListWidget::itemActivated, open);
  QObject::connect(search, &QLineEdit::returnPressed, results, [=] {
    if (results->count()) open(results->item(0));
  });
}

void RefreshSearch(QWidget& window) {
  if (auto* search = window.findChild<QLineEdit*>("search")) emit search->textChanged(search->text());
}
