#include "settingsdialoggeneral.h"
#include "categoriesdialog.h"
#include "colortable.h"
#include "shared/appconfig.h"
#include "ui_settingsdialog.h"
#include <log.h>
#include <questionboxmemory.h>
#include <utility.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMessageBox>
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
  ui->showDownloadNotificationsBox->setChecked(
      settings().interface().showDownloadNotifications());

  // connect MODL button
  QObject::connect(ui->associateModlButton, &QPushButton::clicked, [&] {
    Settings::instance().registerAsMODLHandler(true);
  });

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
  settings().interface().setShowDownloadNotifications(
      ui->showDownloadNotificationsBox->isChecked());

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
                                 .arg(locale.nativeTerritoryName());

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
