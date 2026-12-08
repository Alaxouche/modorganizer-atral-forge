#include "settingsdialoggeneral.h"
#include "categoriesdialog.h"
#include "colortable.h"
#include "maintabs.h"
#include "pointlessfiles.h"
#include "shared/appconfig.h"
#include "ui_settingsdialog.h"
#include <log.h>
#include <questionboxmemory.h>
#include <utility.h>

#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QGroupBox>
#include <QIcon>
#include <QLabel>
#include <QMessageBox>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

using namespace MOBase;

GeneralSettingsTab::GeneralSettingsTab(Settings& s, SettingsDialog& d)
    : SettingsTab(s, d)
{
  // language
  addLanguages();
  selectLanguage();

  // download list
  ui->compactBox->setChecked(settings().interface().compactDownloads());
  ui->showMetaBox->setChecked(settings().interface().metaDownloads());
  ui->hideDownloadInstallBox->setChecked(
      settings().interface().hideDownloadsAfterInstallation());

  // updates
  ui->checkForUpdates->setChecked(settings().checkForUpdates());
  ui->usePrereleaseBox->setChecked(settings().usePrereleases());

  // profile defaults
  ui->localINIs->setChecked(settings().profileLocalInis());
  ui->localSaves->setChecked(settings().profileLocalSaves());
  ui->automaticArchiveInvalidation->setChecked(settings().profileArchiveInvalidation());

  // miscellaneous
  ui->centerDialogs->setChecked(settings().geometry().centerDialogs());
  ui->changeGameConfirmation->setChecked(
      settings().interface().showChangeGameConfirmation());
  ui->showMenubarOnAlt->setChecked(settings().interface().showMenubarOnAlt());
  ui->doubleClickPreviews->setChecked(
      settings().interface().doubleClicksOpenPreviews());

  ui->installModNameBox->addItem(QObject::tr("Mod page title"), "mod");
  ui->installModNameBox->addItem(QObject::tr("File title"), "file");
  ui->installModNameBox->addItem(QObject::tr("Mod page title - File title"), "modfile");
  ui->installModNameBox->setCurrentIndex(std::max(
      0, ui->installModNameBox->findData(settings().interface().installModName())));

  addTabsGroup();
  addPointlessGroup();
  addIconGroup();

  QObject::connect(ui->categoriesBtn, &QPushButton::clicked, [&] {
    onEditCategories();
  });

  QObject::connect(ui->resetDialogsButton, &QPushButton::clicked, [&] {
    onResetDialogs();
  });
}

void GeneralSettingsTab::update()
{
  // language
  const QString oldLanguage = settings().interface().language();
  const QString newLanguage =
      ui->languageBox->itemData(ui->languageBox->currentIndex()).toString();

  if (newLanguage != oldLanguage) {
    settings().interface().setLanguage(newLanguage);
    emit settings().languageChanged(newLanguage);
  }

  // download list
  settings().interface().setCompactDownloads(ui->compactBox->isChecked());
  settings().interface().setMetaDownloads(ui->showMetaBox->isChecked());
  settings().interface().setHideDownloadsAfterInstallation(
      ui->hideDownloadInstallBox->isChecked());

  // updates
  settings().setCheckForUpdates(ui->checkForUpdates->isChecked());
  settings().setUsePrereleases(ui->usePrereleaseBox->isChecked());

  // profile defaults
  settings().setProfileLocalInis(ui->localINIs->isChecked());
  settings().setProfileLocalSaves(ui->localSaves->isChecked());
  settings().setProfileArchiveInvalidation(
      ui->automaticArchiveInvalidation->isChecked());

  // miscellaneous
  settings().geometry().setCenterDialogs(ui->centerDialogs->isChecked());
  settings().interface().setShowChangeGameConfirmation(
      ui->changeGameConfirmation->isChecked());
  settings().interface().setShowMenubarOnAlt(ui->showMenubarOnAlt->isChecked());
  settings().interface().setDoubleClicksOpenPreviews(
      ui->doubleClickPreviews->isChecked());
  settings().interface().setInstallModName(
      ui->installModNameBox->currentData().toString());

  saveTabs();
  savePointless();
  saveIcon();
}

namespace
{

// the icon file of the settings, absolute, or empty
QString windowIconPath(const Settings& settings)
{
  const QString path = settings.interface().windowIcon();
  if (path.isEmpty()) {
    return {};
  }
  return QDir::isAbsolutePath(path) ? path
                                    : QDir(settings.paths().base()).absoluteFilePath(path);
}

}  // namespace

void GeneralSettingsTab::applyWindowIcon(const Settings& settings)
{
  QIcon icon;
  const QString path = windowIconPath(settings);
  if (!path.isEmpty()) {
    icon = QIcon(path);
    if (icon.isNull() || icon.availableSizes().isEmpty()) {
      log::warn("window icon '{}' cannot be read, keeping the icon of the exe", path);
      icon = QIcon();
    }
  }

  // an empty icon lets Windows use the icon of the exe
  QApplication::setWindowIcon(icon);
  for (QWidget* w : QApplication::topLevelWidgets()) {
    w->setWindowIcon(icon);
  }
}

void GeneralSettingsTab::addIconGroup()
{
  auto* group  = new QGroupBox(QObject::tr("Window icon"));
  auto* layout = new QVBoxLayout(group);

  auto* label = new QLabel(QObject::tr(
      "The icon of the Mod Organizer windows and of their taskbar button, to tell "
      "instances apart. The file is copied into the instance folder. Shortcuts and "
      "pinned taskbar buttons keep the icon of the exe."));
  label->setWordWrap(true);

  m_iconPreview = new QLabel;
  m_iconPreview->setFixedSize(40, 40);
  m_iconPreview->setAlignment(Qt::AlignCenter);
  m_iconName = new QLabel;

  auto* choose = new QPushButton(QObject::tr("Choose..."));
  auto* reset  = new QPushButton(QObject::tr("Default"));

  QObject::connect(choose, &QPushButton::clicked, [this] {
    const QString file = QFileDialog::getOpenFileName(
        parentWidget(), QObject::tr("Window icon"), QString(),
        QObject::tr("Icons (*.ico *.png *.svg)"));
    if (file.isEmpty()) {
      return;
    }
    if (QIcon(file).availableSizes().isEmpty()) {
      QMessageBox::warning(parentWidget(), QObject::tr("Window icon"),
                           QObject::tr("This file cannot be read as an icon."));
      return;
    }
    m_iconSource  = file;
    m_iconChanged = true;
    showIcon(file);
  });

  QObject::connect(reset, &QPushButton::clicked, [this] {
    m_iconSource.clear();
    m_iconChanged = true;
    showIcon({});
  });

  auto* row = new QHBoxLayout;
  row->addWidget(m_iconPreview);
  row->addWidget(m_iconName, 1);
  row->addWidget(choose);
  row->addWidget(reset);

  layout->addWidget(label);
  layout->addLayout(row);

  showIcon(windowIconPath(settings()));

  ui->verticalLayout_8->insertWidget(std::max(0, ui->verticalLayout_8->count() - 2),
                                     group);
}

void GeneralSettingsTab::showIcon(const QString& path)
{
  QIcon icon = path.isEmpty() ? QIcon() : QIcon(path);
  if (icon.isNull() || icon.availableSizes().isEmpty()) {
    // the icon of the exe
    icon = QFileIconProvider().icon(QFileInfo(QApplication::applicationFilePath()));
    m_iconName->setText(QObject::tr("Icon of the exe"));
  } else {
    m_iconName->setText(QFileInfo(path).fileName());
  }
  m_iconPreview->setPixmap(icon.pixmap(32, 32));
}

void GeneralSettingsTab::saveIcon()
{
  if (!m_iconChanged) {
    return;
  }

  QDir base(settings().paths().base());

  // one icon per instance: the one copied before goes
  for (const QString& old : base.entryList({"window_icon.*"}, QDir::Files)) {
    if (!m_iconSource.isEmpty() &&
        QFileInfo(m_iconSource) == QFileInfo(base.absoluteFilePath(old))) {
      continue;
    }
    QFile::remove(base.absoluteFilePath(old));
  }

  if (m_iconSource.isEmpty()) {
    settings().interface().setWindowIcon({});
  } else {
    const QString name = "window_icon." + QFileInfo(m_iconSource).suffix().toLower();
    const QString to   = base.absoluteFilePath(name);
    if (QFileInfo(m_iconSource) != QFileInfo(to)) {
      QFile::remove(to);
      if (!QFile::copy(m_iconSource, to)) {
        log::error("cannot copy the window icon '{}' to '{}'", m_iconSource, to);
        return;
      }
    }
    settings().interface().setWindowIcon(name);
  }

  applyWindowIcon(settings());
  m_iconChanged = false;
}

void GeneralSettingsTab::addTabsGroup()
{
  MainTabs* tabs = MainTabs::instance();
  if (tabs == nullptr) {
    return;
  }

  auto* group  = new QGroupBox(QObject::tr("Tabs of the right pane"));
  auto* layout = new QVBoxLayout(group);
  layout->addWidget(new QLabel(
      QObject::tr("Drag to change the order, uncheck to hide. Tabs added by plugins "
                  "(like the Notes of MO2 Notes) are listed once they are loaded.")));

  m_tabsList = new QListWidget;
  m_tabsList->setDragDropMode(QAbstractItemView::InternalMove);
  m_tabsList->setDefaultDropAction(Qt::MoveAction);
  m_tabsList->setSelectionMode(QAbstractItemView::SingleSelection);

  for (const MainTabs::Tab& t : tabs->tabs()) {
    auto* item = new QListWidgetItem(t.caption);
    item->setData(Qt::UserRole, t.id);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable |
                   Qt::ItemIsDragEnabled);
    item->setCheckState(t.visible ? Qt::Checked : Qt::Unchecked);
    m_tabsList->addItem(item);
  }
  m_tabsList->setMaximumHeight(
      m_tabsList->sizeHintForRow(0) * (m_tabsList->count() + 1) + 8);

  auto* buttons = new QHBoxLayout;
  auto* up      = new QPushButton(QObject::tr("Up"));
  auto* down    = new QPushButton(QObject::tr("Down"));
  buttons->addWidget(up);
  buttons->addWidget(down);
  buttons->addStretch(1);

  auto move = [this](int by) {
    const int row = m_tabsList->currentRow();
    const int to  = row + by;
    if (row < 0 || to < 0 || to >= m_tabsList->count()) {
      return;
    }
    QListWidgetItem* item = m_tabsList->takeItem(row);
    m_tabsList->insertItem(to, item);
    m_tabsList->setCurrentRow(to);
  };
  QObject::connect(up, &QPushButton::clicked, [move] {
    move(-1);
  });
  QObject::connect(down, &QPushButton::clicked, [move] {
    move(1);
  });

  layout->addWidget(m_tabsList);
  layout->addLayout(buttons);

  // above the dialog and categories buttons and the spacer
  ui->verticalLayout_8->insertWidget(std::max(0, ui->verticalLayout_8->count() - 2),
                                     group);
}

void GeneralSettingsTab::saveTabs()
{
  MainTabs* tabs = MainTabs::instance();
  if (tabs == nullptr || m_tabsList == nullptr) {
    return;
  }

  std::vector<MainTabs::Tab> list;
  for (int i = 0; i < m_tabsList->count(); ++i) {
    const auto* item = m_tabsList->item(i);
    list.push_back({item->data(Qt::UserRole).toString(), item->text(),
                    item->checkState() == Qt::Checked});
  }
  tabs->set(list);
}

void GeneralSettingsTab::addPointlessGroup()
{
  auto* group  = new QGroupBox(QObject::tr("Files no game reads"));
  auto* layout = new QVBoxLayout(group);

  m_skipPointless = new QCheckBox(
      QObject::tr("Do not install readmes, licenses and documentation folders"));
  m_skipPointless->setToolTip(QObject::tr(
      "Files matching the patterns below are left out when a mod is installed, "
      "whatever the installer. A mod made of such files only is installed as it is."));
  m_skipPointless->setChecked(settings().interface().skipPointlessFiles());

  m_ignorePointless =
      new QCheckBox(QObject::tr("Do not count them as conflicts in the mod list"));
  m_ignorePointless->setToolTip(QObject::tr(
      "Two mods both shipping a readme.txt are not shown as conflicting. The files "
      "stay in the mods and in the Data tab."));
  m_ignorePointless->setChecked(settings().interface().ignorePointlessConflicts());

  auto* label = new QLabel(QObject::tr(
      "One pattern per line, * and ? wildcards, {a,b} alternatives, case "
      "insensitive.\n\"name\": a file in any folder, \"/name\": a file at the root "
      "of the mod, \"name/\": a folder at the root of the mod."));
  label->setWordWrap(true);

  m_pointlessList = new QPlainTextEdit;
  m_pointlessList->setPlainText(settings().interface().pointlessPatterns().join("\n"));
  m_pointlessList->setMinimumHeight(120);
  m_pointlessList->setMaximumHeight(180);

  auto* reset = new QPushButton(QObject::tr("Default Patterns"));
  QObject::connect(reset, &QPushButton::clicked, [this] {
    m_pointlessList->setPlainText(pointlessfiles::defaultPatterns().join("\n"));
  });
  auto* buttons = new QHBoxLayout;
  buttons->addWidget(reset);
  buttons->addStretch(1);

  layout->addWidget(m_skipPointless);
  layout->addWidget(m_ignorePointless);
  layout->addWidget(label);
  layout->addWidget(m_pointlessList);
  layout->addLayout(buttons);

  ui->verticalLayout_8->insertWidget(std::max(0, ui->verticalLayout_8->count() - 2),
                                     group);
}

void GeneralSettingsTab::savePointless()
{
  if (m_pointlessList == nullptr) {
    return;
  }

  QStringList patterns;
  for (const QString& line : m_pointlessList->toPlainText().split('\n')) {
    if (!line.trimmed().isEmpty()) {
      patterns.append(line.trimmed());
    }
  }

  settings().interface().setSkipPointlessFiles(m_skipPointless->isChecked());
  settings().interface().setIgnorePointlessConflicts(m_ignorePointless->isChecked());

  settings().interface().setPointlessPatterns(patterns);
}

void GeneralSettingsTab::addLanguages()
{
  // matches the end of filenames for something like "_en.qm" or "_zh_CN.qm"
  const QString pattern = QString::fromStdWString(AppConfig::translationPrefix()) +
                          "_([a-z]{2,3}(_[A-Z]{2,2})?).qm";

  const QRegularExpression exp(QRegularExpression::anchoredPattern(pattern));

  QDirIterator iter(QCoreApplication::applicationDirPath() + "/translations",
                    QDir::Files);

  std::vector<std::pair<QString, QString>> languages;

  while (iter.hasNext()) {
    iter.next();

    const QString file = iter.fileName();
    auto match         = exp.match(file);
    if (!match.hasMatch()) {
      continue;
    }

    const QString languageCode = match.captured(1);
    const QLocale locale(languageCode);

    QString languageString = QString("%1 (%2)")
                                 .arg(locale.nativeLanguageName())
                                 .arg(locale.nativeCountryName());

    if (locale.language() == QLocale::Chinese) {
      if (languageCode == "zh_TW") {
        languageString = "Chinese (Traditional)";
      } else {
        languageString = "Chinese (Simplified)";
      }
    }

    languages.push_back({languageString, match.captured(1)});
  }

  if (!ui->languageBox->findText("English")) {
    languages.push_back({QString("English"), QString("en_US")});
  }

  std::sort(languages.begin(), languages.end());

  for (const auto& lang : languages) {
    ui->languageBox->addItem(lang.first, lang.second);
  }
}

void GeneralSettingsTab::selectLanguage()
{
  QString languageCode = settings().interface().language();
  int currentID        = ui->languageBox->findData(languageCode);
  // I made a mess. :( Most languages are stored with only the iso country
  // code (2 characters like "de") but chinese
  // with the exact language variant (zh_TW) so I have to search for both
  // variants
  if (currentID == -1) {
    currentID = ui->languageBox->findData(languageCode.mid(0, 2));
  }
  if (currentID != -1) {
    ui->languageBox->setCurrentIndex(currentID);
  }
}

void GeneralSettingsTab::resetDialogs()
{
  settings().widgets().resetQuestionButtons();
  GlobalSettings::resetDialogs();
}

void GeneralSettingsTab::onEditCategories()
{
  CategoriesDialog catDialog(&dialog());

  if (catDialog.exec() == QDialog::Accepted) {
    catDialog.commitChanges();
  }
}

void GeneralSettingsTab::onResetDialogs()
{
  const auto r = QMessageBox::question(
      parentWidget(), QObject::tr("Confirm?"),
      QObject::tr(
          "This will reset all the choices you made to dialogs and make them all "
          "visible again. Continue?"),
      QMessageBox::Yes | QMessageBox::No);

  if (r == QMessageBox::Yes) {
    resetDialogs();
  }
}
