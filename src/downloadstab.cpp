#include "downloadstab.h"
#include "downloadlist.h"
#include "downloadlistview.h"
#include "modinfo.h"
#include "organizercore.h"
#include "ui_mainwindow.h"
#include "unuseddownloads.h"
#include <QApplication>
#include <QDir>
#include <QProgressDialog>
#include <archive.h>
#include <atomic>
#include <iplugingame.h>
#include <log.h>
#include <report.h>
#include <thread>

using namespace MOBase;

DownloadsTab::DownloadsTab(OrganizerCore& core, Ui::MainWindow* mwui)
    : m_core(core), ui{mwui->btnRefreshDownloads, mwui->downloadView,
                       mwui->showHiddenBox, mwui->downloadFilterEdit}
{
  DownloadList* sourceModel = new DownloadList(m_core, ui.list);

  ui.list->setModel(sourceModel);
  ui.list->setManager(m_core.downloadManager());
  ui.list->setItemDelegate(
      new DownloadProgressDelegate(m_core.downloadManager(), ui.list));

  update();

  m_filter.setEdit(ui.filter);
  m_filter.setList(ui.list);
  m_filter.setSortPredicate([sourceModel](auto&& left, auto&& right) {
    return sourceModel->lessThanPredicate(left, right);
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
