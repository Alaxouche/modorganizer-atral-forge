#include "overwritetab.h"
#include "modlist.h"
#include "organizercore.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <filesystemutilities.h>
#include <guessedvalue.h>
#include <imodinterface.h>
#include <log.h>
#include <utility.h>

using namespace MOBase;

namespace
{

enum Group
{
  GroupBehavior = 0,
  GroupLogs,
  GroupPlugins,
  GroupMcm,
  GroupExtender,
  GroupScripts,
  GroupInterface,
  GroupAssets,
  GroupOther,
  GroupCount
};

struct GroupInfo
{
  const char* title;
  const char* tip;
  const char* modName;  // suggested name of the mod they are moved to
};

const GroupInfo& groupInfo(int g)
{
  static const GroupInfo infos[GroupCount] = {
      {QT_TRANSLATE_NOOP("OverwriteTab", "Behavior output"),
       QT_TRANSLATE_NOOP("OverwriteTab",
                         "Written by Nemesis, Pandora or FNIS: behavior and animation data"),
       "Behavior Output"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "Logs"),
       QT_TRANSLATE_NOOP("OverwriteTab", "Log files: usually safe to delete"), "Logs"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "Generated plugins"),
       QT_TRANSLATE_NOOP("OverwriteTab",
                         "Plugins written by tools (Synthesis, Bashed Patch, xEdit scripts)"),
       "Generated Plugins"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "MCM settings"),
       QT_TRANSLATE_NOOP("OverwriteTab", "Settings saved by MCM Helper menus"),
       "MCM Settings"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "Script extender plugin settings"),
       QT_TRANSLATE_NOOP("OverwriteTab",
                         "Files written by SKSE plugins (settings, presets, caches)"),
       "SKSE Plugin Settings"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "Scripts"),
       QT_TRANSLATE_NOOP("OverwriteTab", "Compiled and source Papyrus scripts"),
       "Compiled Scripts"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "Interface"),
       QT_TRANSLATE_NOOP("OverwriteTab", "Interface files (translations, menus)"),
       "Interface Files"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "Generated meshes and textures"),
       QT_TRANSLATE_NOOP("OverwriteTab", "Meshes and textures written by tools"),
       "Generated Meshes and Textures"},
      {QT_TRANSLATE_NOOP("OverwriteTab", "Other files"),
       QT_TRANSLATE_NOOP("OverwriteTab", "Everything else"), "Other Overwrite Files"}};
  return infos[g];
}

int classify(const QString& relative)
{
  const QString lower = relative.toLower();
  const QString top   = lower.section('/', 0, 0);
  const QString name  = lower.section('/', -1);
  const QString ext   = name.contains('.') ? name.section('.', -1) : QString();
  const bool atRoot   = !lower.contains('/');

  if (top == "nemesis_engine" || top == "pandora_engine" ||
      (top == "meshes" &&
       (ext == "hkx" || name == "animationdatasinglefile.txt" ||
        name == "animationsetdatasinglefile.txt" || lower.contains("/animationdata/") ||
        lower.contains("/animationsetdata/")))) {
    return GroupBehavior;
  }
  if (ext == "log") {
    return GroupLogs;
  }
  if (atRoot && (ext == "esp" || ext == "esm" || ext == "esl")) {
    return GroupPlugins;
  }
  if (top == "mcm") {
    return GroupMcm;
  }
  if (top == "skse") {
    return GroupExtender;
  }
  if (ext == "pex" || ext == "psc" || top == "scripts" || top == "source") {
    return GroupScripts;
  }
  if (top == "interface") {
    return GroupInterface;
  }
  if (top == "meshes" || top == "textures") {
    return GroupAssets;
  }
  return GroupOther;
}

std::vector<OverwriteTab::File> scan(const QString& root)
{
  std::vector<OverwriteTab::File> files;
  const QDir dir(root);
  QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::System,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    it.next();
    OverwriteTab::File f;
    f.relative = dir.relativeFilePath(it.filePath());
    f.size     = it.fileInfo().size();
    f.group    = classify(f.relative);
    files.push_back(std::move(f));
  }
  std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
    return a.group != b.group ? a.group < b.group
                              : a.relative.compare(b.relative, Qt::CaseInsensitive) < 0;
  });
  return files;
}

QString sizeText(qint64 size)
{
  return QLocale::system().formattedDataSize(size, 1, QLocale::DataSizeTraditionalFormat);
}

constexpr int GroupRole = Qt::UserRole;      // on group rows: the group
constexpr int FileRole  = Qt::UserRole + 1;  // on file rows: index in m_files
constexpr int MaxShown  = 300;               // file rows shown under a group

}  // namespace

OverwriteTab::OverwriteTab(OrganizerCore& core, QWidget* parent)
    : QWidget(parent), m_core(core)
{
  setObjectName("overwriteTab");

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(4, 4, 4, 4);
  layout->setSpacing(4);

  auto* top     = new QHBoxLayout;
  auto* refresh = new QPushButton(tr("Refresh"));
  refresh->setIcon(QIcon(":/MO/gui/resources/view-refresh.png"));
  m_summary = new QLabel;
  m_summary->setEnabled(false);
  auto* folder = new QPushButton(tr("Open Folder"));
  top->addWidget(refresh);
  top->addWidget(m_summary, 1);
  top->addWidget(folder);
  layout->addLayout(top);

  m_list = new QTreeWidget;
  m_list->setColumnCount(3);
  m_list->setHeaderLabels({tr("Group / File"), tr("Files"), tr("Size")});
  m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  m_list->setUniformRowHeights(true);
  m_list->setAlternatingRowColors(true);
  auto* header = m_list->header();
  header->setStretchLastSection(false);
  header->setSectionResizeMode(QHeaderView::Interactive);
  header->setSectionResizeMode(0, QHeaderView::Stretch);
  const QFontMetrics fm(font());
  m_list->setColumnWidth(1, fm.horizontalAdvance("000000") + 20);
  m_list->setColumnWidth(2, fm.horizontalAdvance("0000,0 Mo") + 20);
  layout->addWidget(m_list, 1);

  auto* bottom   = new QHBoxLayout;
  m_moveButton   = new QPushButton(tr("Move to New Mod..."));
  m_moveButton->setToolTip(
      tr("Move the selected group or files into a new mod, enabled at the end of the mod "
         "list: it keeps the priority Overwrite had"));
  m_deleteButton = new QPushButton(tr("Delete..."));
  m_deleteButton->setToolTip(tr("Move the selected group or files to the Recycle Bin"));
  bottom->addWidget(m_moveButton);
  bottom->addWidget(m_deleteButton);
  bottom->addStretch(1);
  layout->addLayout(bottom);

  connect(refresh, &QPushButton::clicked, this, [this] {
    this->refresh();
  });
  connect(folder, &QPushButton::clicked, this, [this] {
    shell::Explore(m_core.overwritePath());
  });
  connect(m_list, &QTreeWidget::itemSelectionChanged, this, [this] {
    updateButtons();
  });
  connect(m_moveButton, &QPushButton::clicked, this, [this] {
    moveToNewMod();
  });
  connect(m_deleteButton, &QPushButton::clicked, this, [this] {
    deleteSelected();
  });
  connect(&m_scan, &QFutureWatcher<std::vector<File>>::finished, this, [this] {
    onScanned();
  });
  updateButtons();
}

OverwriteTab::~OverwriteTab()
{
  m_scan.waitForFinished();
}

void OverwriteTab::activated()
{
  refresh();
}

void OverwriteTab::refresh()
{
  if (m_scan.isRunning()) {
    m_scanAgain = true;
    return;
  }
  const QString root = m_core.overwritePath();
  m_scan.setFuture(QtConcurrent::run([root] {
    return scan(root);
  }));
}

void OverwriteTab::onScanned()
{
  m_files = m_scan.result();

  // expanded groups stay expanded
  QSet<int> expanded;
  for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
    if (m_list->topLevelItem(i)->isExpanded()) {
      expanded.insert(m_list->topLevelItem(i)->data(0, GroupRole).toInt());
    }
  }

  m_list->clear();
  QTreeWidgetItem* groupItem = nullptr;
  int groupFiles             = 0;
  qint64 groupSize           = 0;
  qint64 total               = 0;
  auto closeGroup            = [&] {
    if (groupItem != nullptr) {
      if (groupFiles > MaxShown) {
        auto* more = new QTreeWidgetItem(groupItem);
        more->setText(0, tr("... and %n more", "", groupFiles - MaxShown));
        more->setFlags(Qt::ItemIsEnabled);
      }
      groupItem->setText(1, QString::number(groupFiles));
      groupItem->setText(2, sizeText(groupSize));
    }
  };

  for (size_t i = 0; i < m_files.size(); ++i) {
    const File& f = m_files[i];
    if (groupItem == nullptr || groupItem->data(0, GroupRole).toInt() != f.group) {
      closeGroup();
      groupItem = new QTreeWidgetItem(m_list);
      groupItem->setText(0, tr(groupInfo(f.group).title));
      groupItem->setToolTip(0, tr(groupInfo(f.group).tip));
      groupItem->setData(0, GroupRole, f.group);
      QFont bold = groupItem->font(0);
      bold.setBold(true);
      groupItem->setFont(0, bold);
      groupItem->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
      groupItem->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
      groupFiles = 0;
      groupSize  = 0;
    }
    if (groupFiles < MaxShown) {
      auto* item = new QTreeWidgetItem(groupItem);
      item->setText(0, QDir::toNativeSeparators(f.relative));
      item->setText(2, sizeText(f.size));
      item->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
      item->setData(0, FileRole, static_cast<qulonglong>(i));
    }
    ++groupFiles;
    groupSize += f.size;
    total += f.size;
  }
  closeGroup();

  for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
    auto* item = m_list->topLevelItem(i);
    item->setExpanded(expanded.contains(item->data(0, GroupRole).toInt()));
  }

  m_summary->setText(m_files.empty()
                         ? tr("Overwrite is empty")
                         : tr("%n file(s), %1", "", static_cast<int>(m_files.size()))
                               .arg(sizeText(total)));
  updateButtons();

  if (m_scanAgain) {
    m_scanAgain = false;
    refresh();
  }
}

std::vector<const OverwriteTab::File*> OverwriteTab::selectedFiles() const
{
  QSet<int> groups;
  QSet<qulonglong> single;
  for (auto* item : m_list->selectedItems()) {
    if (item->parent() == nullptr) {
      groups.insert(item->data(0, GroupRole).toInt());
    } else if (item->data(0, FileRole).isValid()) {
      single.insert(item->data(0, FileRole).toULongLong());
    }
  }

  std::vector<const File*> out;
  for (size_t i = 0; i < m_files.size(); ++i) {
    if (groups.contains(m_files[i].group) || single.contains(i)) {
      out.push_back(&m_files[i]);
    }
  }
  return out;
}

int OverwriteTab::selectedGroup() const
{
  int group = -1;
  for (auto* item : m_list->selectedItems()) {
    const auto* top = item->parent() ? item->parent() : item;
    const int g     = top->data(0, GroupRole).toInt();
    if (group >= 0 && g != group) {
      return -1;
    }
    group = g;
  }
  return group;
}

void OverwriteTab::updateButtons()
{
  const bool any = !m_list->selectedItems().isEmpty();
  m_moveButton->setEnabled(any);
  m_deleteButton->setEnabled(any);
}

void OverwriteTab::moveToNewMod()
{
  const auto files = selectedFiles();
  if (files.empty()) {
    return;
  }

  const int group = selectedGroup();
  GuessedValue<QString> name;
  name.setFilter(&fixDirectoryName);
  bool ok             = false;
  const QString given = QInputDialog::getText(
      this, tr("Move to New Mod"),
      tr("%n file(s) of Overwrite are moved into a new mod, enabled at the end of the mod "
         "list.\nName of the mod:",
         "", static_cast<int>(files.size())),
      QLineEdit::Normal, group >= 0 ? QString(groupInfo(group).modName) : QString(), &ok);
  if (!ok) {
    return;
  }
  name.update(given, GUESS_USER);
  if (name->isEmpty()) {
    return;
  }
  const QString modName = name;
  if (m_core.modList()->getMod(modName) != nullptr) {
    QMessageBox::warning(this, tr("Move to New Mod"),
                         tr("A mod named \"%1\" already exists.").arg(modName));
    return;
  }

  IModInterface* mod = m_core.createMod(name);
  if (mod == nullptr) {
    return;
  }

  const QDir from(m_core.overwritePath());
  const QDir to(mod->absolutePath());
  int moved = 0;
  QStringList failed;
  QSet<QString> touched;
  for (const File* f : files) {
    const QString source = from.absoluteFilePath(f->relative);
    const QString target = to.absoluteFilePath(f->relative);
    QDir().mkpath(QFileInfo(target).absolutePath());
    bool done = QFile::rename(source, target);
    if (!done && QFile::copy(source, target)) {
      // another volume
      done = QFile::remove(source);
    }
    if (done) {
      ++moved;
      touched.insert(QFileInfo(source).absolutePath());
    } else {
      failed.append(f->relative);
    }
  }

  // folders of Overwrite left empty
  QStringList dirs(touched.begin(), touched.end());
  std::sort(dirs.begin(), dirs.end(), [](const QString& a, const QString& b) {
    return a.size() > b.size();
  });
  const QString root = QDir::cleanPath(from.absolutePath());
  for (QString dir : dirs) {
    while (QDir::cleanPath(dir).compare(root, Qt::CaseInsensitive) != 0 &&
           QDir(dir).isEmpty() && QDir().rmdir(dir)) {
      dir = QFileInfo(dir).absolutePath();
    }
  }

  log::info("moved {} file(s) of overwrite into the new mod '{}'{}", moved, modName,
            failed.isEmpty() ? QString() : QString(", %1 failed").arg(failed.size()));

  // the new origin only exists once the directory structure is rebuilt;
  // activating before that makes plugins look up an unknown origin
  connect(
      &m_core, &OrganizerCore::directoryStructureReady, this,
      [this, modName] {
        m_core.modList()->setActive(modName, true);
        emit showInModList(modName);
        refresh();
      },
      Qt::SingleShotConnection);
  m_core.refresh();

  if (!failed.isEmpty()) {
    QMessageBox box(QMessageBox::Warning, tr("Move to New Mod"),
                    tr("%n file(s) could not be moved.", "", static_cast<int>(failed.size())),
                    QMessageBox::Ok, this);
    box.setDetailedText(failed.join('\n'));
    box.exec();
  }
}

void OverwriteTab::deleteSelected()
{
  const auto files = selectedFiles();
  if (files.empty()) {
    return;
  }

  if (QMessageBox::question(this, tr("Delete"),
                            tr("Move %n file(s) of Overwrite to the Recycle Bin?", "",
                               static_cast<int>(files.size()))) != QMessageBox::Yes) {
    return;
  }

  const QDir root(m_core.overwritePath());
  QStringList paths;
  for (const File* f : files) {
    paths.append(QDir::toNativeSeparators(root.absoluteFilePath(f->relative)));
  }
  if (!shellDelete(paths, true, this)) {
    log::warn("could not move {} overwrite files to the recycle bin: {}", paths.size(),
              formatSystemMessage(GetLastError()));
  }
  m_core.refresh();
  refresh();
}
