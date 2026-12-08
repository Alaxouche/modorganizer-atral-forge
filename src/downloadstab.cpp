#include "downloadstab.h"
#include "downloadlist.h"
#include "downloadlistview.h"
#include "modinfo.h"
#include "organizercore.h"
#include "ui_mainwindow.h"
#include "modlistview.h"
#include "unuseddownloads.h"
#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLocale>
#include <QSortFilterProxyModel>
#include <QTimer>
#include <QDir>
#include <QProgressDialog>
#include <archive.h>
#include <atomic>
#include <iplugingame.h>
#include <log.h>
#include <report.h>
#include <thread>

using namespace MOBase;

namespace
{

enum StatusFilter
{
  StatusAll = 0,
  StatusNotInstalled,
  StatusInstalled,
  StatusUninstalled,
  StatusUnfinished
};

// keeps the downloads of one status; rows are the download manager's
class DownloadStatusProxy : public QSortFilterProxyModel
{
public:
  DownloadStatusProxy(DownloadManager& manager, QObject* parent)
      : QSortFilterProxyModel(parent), m_manager(manager)
  {}

  void setStatus(int status)
  {
    if (status != m_status) {
      m_status = status;
      invalidateFilter();
    }
  }

protected:
  bool filterAcceptsRow(int row, const QModelIndex&) const override
  {
    if (m_status == StatusAll || row >= m_manager.numTotalDownloads()) {
      return true;
    }
    const auto state = m_manager.getState(row);
    switch (m_status) {
    case StatusNotInstalled:
      return state == DownloadManager::STATE_READY;
    case StatusInstalled:
      return state == DownloadManager::STATE_INSTALLED;
    case StatusUninstalled:
      return state == DownloadManager::STATE_UNINSTALLED;
    case StatusUnfinished:
      return state < DownloadManager::STATE_READY;
    default:
      return true;
    }
  }

private:
  DownloadManager& m_manager;
  int m_status = StatusAll;
};

}  // namespace

DownloadsTab::DownloadsTab(OrganizerCore& core, Ui::MainWindow* mwui)
    : m_core(core), ui{mwui->btnRefreshDownloads, mwui->downloadView,
                       mwui->showHiddenBox, mwui->downloadFilterEdit, mwui->modList}
{
  DownloadList* sourceModel = new DownloadList(m_core, ui.list);

  auto* statusProxy = new DownloadStatusProxy(*m_core.downloadManager(), ui.list);
  statusProxy->setSourceModel(sourceModel);
  m_statusProxy = statusProxy;

  ui.list->setModel(statusProxy);
  ui.list->setManager(m_core.downloadManager());
  ui.list->setItemDelegate(
      new DownloadProgressDelegate(m_core.downloadManager(), ui.list));

  update();

  m_filter.setEdit(ui.filter);
  m_filter.setList(ui.list);
  m_filter.setSortPredicate([sourceModel, statusProxy](auto&& left, auto&& right) {
    return sourceModel->lessThanPredicate(statusProxy->mapToSource(left),
                                          statusProxy->mapToSource(right));
  });

  // status filter and summary, beside the text filter
  m_status = new QComboBox;
  m_status->addItem(tr("All"), StatusAll);
  m_status->addItem(tr("Not installed"), StatusNotInstalled);
  m_status->addItem(tr("Installed"), StatusInstalled);
  m_status->addItem(tr("Uninstalled"), StatusUninstalled);
  m_status->addItem(tr("Unfinished"), StatusUnfinished);
  m_status->setToolTip(tr("Show only the downloads with this status."));
  m_status->setCurrentIndex(
      std::max(0, m_status->findData(m_core.settings().interface().downloadStatusFilter())));
  statusProxy->setStatus(m_status->currentData().toInt());

  m_summary = new QLabel;
  m_summary->setToolTip(tr("Downloads listed (hidden ones only when shown), their "
                           "size, and how many are not installed."));

  if (auto* row = mwui->horizontalLayout_16) {
    const int filterAt = row->indexOf(ui.filter);
    row->insertWidget(std::max(0, filterAt), m_status);
    // the spacer after the hidden box becomes the summary
    for (int i = 0; i < row->count(); ++i) {
      if (row->itemAt(i)->spacerItem() != nullptr) {
        delete row->takeAt(i);
        row->insertWidget(i, m_summary, 1);
        break;
      }
    }
    for (int i = 0; i < row->count(); ++i) {
      row->setStretch(i, row->itemAt(i)->widget() == m_summary ||
                                 row->itemAt(i)->widget() == ui.filter
                             ? 1
                             : 0);
    }
  }

  connect(m_status, &QComboBox::currentIndexChanged, this, [this, statusProxy] {
    const int status = m_status->currentData().toInt();
    statusProxy->setStatus(status);
    m_core.settings().interface().setDownloadStatusFilter(status);
  });

  m_summaryTimer = new QTimer(this);
  m_summaryTimer->setSingleShot(true);
  m_summaryTimer->setInterval(250);
  connect(m_summaryTimer, &QTimer::timeout, this, [this] {
    updateSummary();
  });
  auto later = [this] {
    m_summaryTimer->start();
  };
  connect(sourceModel, &QAbstractItemModel::modelReset, this, later);
  connect(sourceModel, &QAbstractItemModel::rowsInserted, this, later);
  connect(sourceModel, &QAbstractItemModel::rowsRemoved, this, later);
  connect(m_core.downloadManager(), &DownloadManager::stateChanged, this, later);
  m_summaryTimer->start();

  connect(ui.list, &DownloadListView::installDownloads, this,
          [this](const QStringList& names) {
            installDownloads(names);
          });
  connect(ui.list, &DownloadListView::showInModList, this, [this](int index) {
    showInModList(index);
  });

  connect(ui.refresh, &QPushButton::clicked, [&] {
    refresh();
  });
  connect(ui.list, SIGNAL(installDownload(int)), &m_core, SLOT(installDownload(int)));
  connect(ui.list, SIGNAL(queryInfo(int)), m_core.downloadManager(),
          SLOT(queryInfo(int)));
  connect(ui.list, SIGNAL(queryInfoMd5(int)), m_core.downloadManager(),
          SLOT(queryInfoMd5(int)));
  connect(ui.list, SIGNAL(visitOnNexus(int)), m_core.downloadManager(),
          SLOT(visitOnNexus(int)));
  connect(ui.list, SIGNAL(openFile(int)), m_core.downloadManager(),
          SLOT(openFile(int)));
  connect(ui.list, SIGNAL(openMetaFile(int)), m_core.downloadManager(),
          SLOT(openMetaFile(int)));
  connect(ui.list, SIGNAL(openInDownloadsFolder(int)), m_core.downloadManager(),
          SLOT(openInDownloadsFolder(int)));
  connect(ui.list, SIGNAL(removeDownload(int, bool)), m_core.downloadManager(),
          SLOT(removeDownload(int, bool)));
  connect(ui.list, SIGNAL(removeDownloadPermanently(int)), m_core.downloadManager(),
          SLOT(removeDownloadPermanently(int)));
  connect(ui.list, SIGNAL(restoreDownload(int)), m_core.downloadManager(),
          SLOT(restoreDownload(int)));
  connect(ui.list, &DownloadListView::removeDownloadList, m_core.downloadManager(),
          &DownloadManager::removeDownloadList);
  connect(ui.list, &DownloadListView::restoreDownloadList, m_core.downloadManager(),
          &DownloadManager::restoreDownloadList);
  connect(ui.list, &DownloadListView::markUnusedDownloads, this, [this] {
    markUnusedDownloads();
  });
  connect(ui.list, SIGNAL(cancelDownload(int)), m_core.downloadManager(),
          SLOT(cancelDownload(int)));
  connect(ui.list, SIGNAL(pauseDownload(int)), m_core.downloadManager(),
          SLOT(pauseDownload(int)));
  connect(ui.list, &DownloadListView::resumeDownload, [&](int i) {
    resumeDownload(i);
  });
}

void DownloadsTab::update()
{
  // this means downloadTab initialization hasn't happened yet
  if (ui.list->model() == nullptr) {
    return;
  }

  // set the view attribute and default row sizes
  if (m_core.settings().interface().compactDownloads()) {
    ui.list->setProperty("downloadView", "compact");
    ui.list->setStyleSheet("DownloadListView::item { padding: 4px 2px; }");
  } else {
    ui.list->setProperty("downloadView", "standard");
    ui.list->setStyleSheet("DownloadListView::item { padding: 16px 4px; }");
  }

  ui.list->style()->unpolish(ui.list);
  ui.list->style()->polish(ui.list);
  qobject_cast<DownloadListHeader*>(ui.list->header())->customResizeSections();

  m_core.downloadManager()->refreshList();
}

void DownloadsTab::updateSummary()
{
  const DownloadManager& dm = *m_core.downloadManager();
  const int total           = dm.numTotalDownloads();

  qint64 size      = 0;
  int notInstalled = 0;
  int unfinished   = 0;
  for (int i = 0; i < total; ++i) {
    const auto state = dm.getState(i);
    if (state == DownloadManager::STATE_READY) {
      ++notInstalled;
    } else if (state < DownloadManager::STATE_READY) {
      ++unfinished;
    }
    size += std::max<qint64>(0, dm.getFileSize(i));
  }

  QString text = tr("%n download(s), %1", "", total)
                     .arg(QLocale::system().formattedDataSize(
                         size, 1, QLocale::DataSizeTraditionalFormat));
  if (notInstalled > 0) {
    text += ", " + tr("%n not installed", "", notInstalled);
  }
  if (unfinished > 0) {
    text += ", " + tr("%n unfinished", "", unfinished);
  }
  m_summary->setText(text);
}

void DownloadsTab::installDownloads(const QStringList& fileNames)
{
  DownloadManager& dm = *m_core.downloadManager();
  for (const QString& name : fileNames) {
    const int index = dm.indexByName(name);
    if (index < 0 || dm.getState(index) < DownloadManager::STATE_READY) {
      continue;
    }
    m_core.installDownload(index);
  }
}

void DownloadsTab::showInModList(int index)
{
  DownloadManager& dm = *m_core.downloadManager();
  const QString file  = dm.getFileName(index);
  const int modId     = dm.getModID(index);
  const auto* info    = dm.isInfoIncomplete(index) ? nullptr : dm.getFileInfo(index);

  // the mod installed from this archive, else the one with its Nexus file
  QString byNexus;
  for (unsigned int i = 0; i < ModInfo::getNumMods(); ++i) {
    const ModInfo::Ptr mod = ModInfo::getByIndex(i);
    for (const QString& f : mod->installationFiles()) {
      if (QFileInfo(f).fileName().compare(file, Qt::CaseInsensitive) == 0) {
        ui.modList->selectMod(mod->name());
        return;
      }
    }
    if (byNexus.isEmpty() && info != nullptr && modId > 0 &&
        mod->installedFiles().contains({modId, info->fileID})) {
      byNexus = mod->name();
    }
  }

  if (!byNexus.isEmpty()) {
    ui.modList->selectMod(byNexus);
  } else {
    log::info("no mod was installed from {}", file);
  }
}

void DownloadsTab::refresh()
{
  m_core.downloadManager()->refreshList();
}

void DownloadsTab::resumeDownload(int downloadIndex)
{
  m_core.loggedInAction(ui.list, [this, downloadIndex] {
    m_core.downloadManager()->resumeDownload(downloadIndex);
  });
}

void DownloadsTab::markUnusedDownloads()
{
  DownloadManager& downloads = *m_core.downloadManager();

  // what the mods name: their installation archives, merged ones included, and the
  // Nexus files installed into them
  QSet<QString> usedFiles;
  std::set<std::pair<int, int>> usedNexusFiles;
  std::vector<std::wstring> modFolders;
  for (unsigned int i = 0; i < ModInfo::getNumMods(); ++i) {
    const ModInfo::Ptr mod = ModInfo::getByIndex(i);
    for (const QString& file : mod->installationFiles()) {
      usedFiles.insert(QFileInfo(file).fileName().toLower());
    }
    const auto installed = mod->installedFiles();
    usedNexusFiles.insert(installed.begin(), installed.end());
    if (!mod->isSeparator() && !mod->isForeign() && !mod->isBackup()) {
      modFolders.push_back(QDir::toNativeSeparators(mod->absolutePath()).toStdWString());
    }
  }

  std::vector<std::wstring> candidates;
  for (const auto& archive : downloads.installedArchives()) {
    if (usedFiles.contains(archive.name) ||
        (archive.modID > 0 && archive.fileID > 0 &&
         usedNexusFiles.contains({archive.modID, archive.fileID}))) {
      continue;
    }
    candidates.push_back(archive.name.toStdWString());
  }

  if (candidates.empty()) {
    QMessageBox::information(ui.list, tr("Unused downloads"),
                             tr("Every download marked installed is named by a mod."));
    return;
  }

  // MO2's own folder and the game's: tools and plugins unpacked there by hand come from
  // archives too
  const Settings& settings = m_core.settings();
  const QString base       = QDir::cleanPath(settings.paths().base());
  std::vector<std::wstring> otherFolders{QDir::toNativeSeparators(base).toStdWString()};
  if (const auto* game = m_core.managedGame()) {
    const QString gameDir = QDir::cleanPath(game->gameDirectory().absolutePath());
    if (!gameDir.startsWith(base + "/", Qt::CaseInsensitive)) {
      otherFolders.push_back(QDir::toNativeSeparators(gameDir).toStdWString());
    }
  }
  std::unordered_set<std::wstring> skipped{L"webcache", L"crashdumps", L"logs",
                                           L"profiles"};
  for (const QString& path : {settings.paths().mods(), settings.paths().downloads()}) {
    skipped.insert(QFileInfo(path).fileName().toLower().toStdWString());
  }

  // the folders walked and the archives read on another thread
  const std::wstring folder = QDir::toNativeSeparators(downloads.getOutputDirectory()).toStdWString();
  std::atomic<size_t> done{0};
  std::atomic<bool> cancelled{false};
  std::atomic<bool> finished{false};
  std::vector<std::wstring> unused;
  size_t unreadable = 0;

  std::thread worker([&] {
    const auto files = unuseddownloads::readModFiles(modFolders, otherFolders, skipped);
    auto archive     = CreateArchive();
    for (const std::wstring& name : candidates) {
      if (cancelled) {
        break;
      }
      const auto inUse = archive->isValid()
                             ? unuseddownloads::archiveInUse(*archive, folder + L"\\" + name, files)
                             : std::nullopt;
      if (!inUse) {
        ++unreadable;
      } else if (!*inUse) {
        unused.push_back(name);
      }
      ++done;
    }
    finished = true;
  });

  QProgressDialog progress(tr("Looking for the files of %1 downloads in the mods...")
                               .arg(candidates.size()),
                           tr("Cancel"), 0, static_cast<int>(candidates.size()), ui.list);
  progress.setWindowModality(Qt::WindowModal);
  progress.setMinimumDuration(0);
  while (!finished) {
    progress.setValue(static_cast<int>(done.load()));
    if (progress.wasCanceled()) {
      cancelled = true;
    }
    QApplication::processEvents(QEventLoop::AllEvents, 50);
    Sleep(30);
  }
  worker.join();
  progress.close();

  if (cancelled) {
    return;
  }

  if (unused.empty()) {
    QMessageBox::information(
        ui.list, tr("Unused downloads"),
        tr("%1 downloads marked installed are named by no mod, but files of each of them "
           "are installed: they are left as they are.")
            .arg(candidates.size()));
    return;
  }

  QStringList names;
  for (const std::wstring& name : unused) {
    names.append(QString::fromStdWString(name));
  }
  names.sort(Qt::CaseInsensitive);

  constexpr int shown = 15;
  QStringList lines = names.mid(0, shown);
  if (names.size() > shown) {
    lines.append(tr("... and %1 more").arg(names.size() - shown));
  }

  const auto r =
      MOBase::TaskDialog(ui.list, tr("Unused downloads"))
          .main(tr("Downloads marked installed with none of their files in a mod or in "
                   "the folders of MO2 and the game: %1")
                    .arg(names.size()))
          .content(tr("Marked uninstalled, they can then be deleted with \"Delete "
                      "Uninstalled Downloads\".\nOf the other downloads that no mod "
                      "names, %1 still have files installed and %2 could not be read: "
                      "they are left as they are.\n\n%3")
                       .arg(candidates.size() - names.size() - unreadable)
                       .arg(unreadable)
                       .arg(lines.join("\n")))
          .details(names.join("\n"))
          .icon(QMessageBox::Question)
          .button({tr("Mark them uninstalled"), QMessageBox::Yes})
          .button({tr("Cancel"), QMessageBox::Cancel})
          .exec();

  if (r != QMessageBox::Yes) {
    return;
  }

  log::info("marking {} unused downloads uninstalled: {}", names.size(),
            names.join(", "));
  for (const QString& name : names) {
    downloads.markUninstalled(name);
  }
  downloads.refreshList();
}
