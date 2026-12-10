#include "organizercore.h"
#include "categoriesdialog.h"
#include "credentialsdialog.h"
#include "delayedfilewriter.h"
#include "directoryrefresher.h"
#include "env.h"
#include "envfs.h"
#include "envmodule.h"
#include "filedialogmemory.h"
#include "guessedvalue.h"
#include "imodinterface.h"
#include "imoinfo.h"
#include "instancemanager.h"
#include "iplugingame.h"
#include "iuserinterface.h"
#include "messagedialog.h"
#include "modlistsortproxy.h"
#include "modrepositoryfileinfo.h"
#include "nexusauthors.h"
#include "nexusbugs.h"
#include "nexusinterface.h"
#include "nxmaccessmanager.h"
#include "plugincontainer.h"
#include "previewdialog.h"
#include "profile.h"
#include "shared/appconfig.h"
#include "shared/directoryentry.h"
#include "shared/fileentry.h"
#include "shared/filesorigin.h"
#include "shared/util.h"
#include "modinforegular.h"
#include "spawn.h"
#include "syncoverwritedialog.h"
#include "thread_utils.h"
#include "virtualfiletree.h"
#include <dataarchives.h>
#include <filesystemutilities.h>
#include <ipluginmodpage.h>
#include <localsavegames.h>
#include <questionboxmemory.h>
#include <report.h>
#include <scopeguard.h>
#include <scriptextender.h>
#include <usvfs.h>
#include <utility.h>

#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QProcess>
#include <QTimer>
#include <QUrl>
#include <QWidget>

#include <QtDebug>
#include <QtGlobal>  // for qUtf8Printable, etc

#include <Psapi.h>
#include <Shlobj.h>
#include <tchar.h>  // for _tcsicmp
#include <tlhelp32.h>

#include <limits.h>
#include <stddef.h>
#include <string.h>  // for memset, wcsrchr

#include <boost/algorithm/string/predicate.hpp>
#include <exception>
#include <functional>
#include <memory>
#include <set>
#include <string>  //for wstring
#include <tuple>
#include <utility>

#include "bs_archive.h"

#include "organizerproxy.h"

using namespace MOShared;
using namespace MOBase;

static env::CoreDumpTypes g_coreDumpType = env::CoreDumpTypes::Mini;

template <typename InputIterator>
QStringList toStringList(InputIterator current, InputIterator end)
{
  QStringList result;
  for (; current != end; ++current) {
    result.append(*current);
  }
  return result;
}

OrganizerCore::OrganizerCore(Settings& settings)
    : m_UserInterface(nullptr), m_PluginContainer(nullptr), m_GamePlugin(nullptr),
      m_CurrentProfile(nullptr), m_Settings(settings),
      m_Updater(&NexusInterface::instance()), m_ModList(m_PluginContainer, this),
      m_PluginList(*this),
      m_DirectoryRefresher(new DirectoryRefresher(this, settings.refreshThreadCount())),
      m_DirectoryStructure(new DirectoryEntry(L"data", nullptr, 0)),
      m_VirtualFileTree([this]() {
        return VirtualFileTree::makeTree(m_DirectoryStructure);
      }),
      m_DownloadManager(&NexusInterface::instance(), this), m_DirectoryUpdate(false),
      m_ArchivesInit(false),
      m_PluginListsWriter(std::bind(&OrganizerCore::savePluginList, this))
{
  env::setHandleCloserThreadCount(settings.refreshThreadCount());
  m_DownloadManager.setOutputDirectory(m_Settings.paths().downloads(), false);

  NexusInterface::instance().setCacheDirectory(m_Settings.paths().cache());

  m_InstallationManager.setModsDirectory(m_Settings.paths().mods());
  m_InstallationManager.setDownloadDirectory(m_Settings.paths().downloads());

  connect(&m_DownloadManager, SIGNAL(downloadSpeed(QString, int)), this,
          SLOT(downloadSpeed(QString, int)));
  connect(m_DirectoryRefresher.get(), &DirectoryRefresher::refreshed, this,
          &OrganizerCore::onDirectoryRefreshed);

  connect(&m_ModList, SIGNAL(removeOrigin(QString)), this, SLOT(removeOrigin(QString)));
  connect(&m_ModList, &ModList::modStatesChanged, [=] {
    currentProfile()->writeModlist();
  });
  connect(&m_ModList, &ModList::modPrioritiesChanged, [this](auto&& indexes) {
    modPrioritiesChanged(indexes);
  });

  connect(NexusInterface::instance().getAccessManager(),
          SIGNAL(validateSuccessful(bool)), this, SLOT(loginSuccessful(bool)));
  connect(NexusInterface::instance().getAccessManager(),
          SIGNAL(validateFailed(QString)), this, SLOT(loginFailed(QString)));

  // This seems awfully imperative
  connect(this, SIGNAL(managedGameChanged(MOBase::IPluginGame const*)), &m_Settings,
          SLOT(managedGameChanged(MOBase::IPluginGame const*)));
  connect(this, SIGNAL(managedGameChanged(MOBase::IPluginGame const*)),
          &m_DownloadManager, SLOT(managedGameChanged(MOBase::IPluginGame const*)));
  connect(this, SIGNAL(managedGameChanged(MOBase::IPluginGame const*)), &m_PluginList,
          SLOT(managedGameChanged(MOBase::IPluginGame const*)));

  connect(&m_PluginList, &PluginList::writePluginsList, &m_PluginListsWriter,
          &DelayedFileWriterBase::write);

  // make directory refresher run in a separate thread
  m_RefresherThread.start();
  m_DirectoryRefresher->moveToThread(&m_RefresherThread);

  connect(&settings.plugins(), &PluginSettings::pluginSettingChanged,
          [this](auto const&... args) {
            m_PluginSettingChanged(args...);
          });

  startStartupPrefetch();
}

// The plugins load next, which takes seconds on the UI thread and needs none of the
// files read here: the meta.ini of the mods and the .meta files of the downloads go
// into the caches their first refresh checks, and the plugins are read once so their
// first header read finds them in the system cache.
void OrganizerCore::startStartupPrefetch()
{
  const QString mods      = m_Settings.paths().mods();
  const QString downloads = m_Settings.paths().downloads();
  const QString overwrite = m_Settings.paths().overwrite();
  const std::size_t threads = m_Settings.refreshThreadCount();

  m_StartupPrefetch = MOShared::startSafeThread([=, this] {
    TimeThis tt("OrganizerCore startup prefetch");

    QStringList modPaths;
    QDirIterator modIter(QDir::fromNativeSeparators(mods),
                         QDir::Dirs | QDir::NoDotAndDotDot);
    while (modIter.hasNext()) {
      modPaths.append(QDir(modIter.next()).absolutePath());
    }

    ModInfoRegular::prefetchMeta(modPaths, threads);
    m_PrefetchedDownloads = DownloadManager::prefetchMeta(downloads, threads);

    std::vector<std::wstring> plugins;
    modPaths.append(QDir::fromNativeSeparators(overwrite));
    for (const QString& modPath : modPaths) {
      const QDir dir(modPath);
      for (const QString& name :
           dir.entryList({"*.esp", "*.esm", "*.esl"}, QDir::Files)) {
        plugins.push_back(QDir::toNativeSeparators(dir.filePath(name)).toStdWString());
      }
    }

    MOShared::parallelMap(
        plugins.begin(), plugins.end(),
        [](const std::wstring& path) {
          HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
          if (h != INVALID_HANDLE_VALUE) {
            // the header and the record groups ESP::File looks at come first
            std::vector<char> buffer(64 * 1024);
            DWORD read = 0;
            ReadFile(h, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr);
            CloseHandle(h);
          }
        },
        threads);
  });
}

void OrganizerCore::finishStartupPrefetch()
{
  if (m_StartupPrefetch.joinable()) {
    m_StartupPrefetch.join();
  }

  m_DownloadManager.adoptPrefetchedMeta(std::move(m_PrefetchedDownloads));
}

OrganizerCore::~OrganizerCore()
{
  if (m_StartupPrefetch.joinable()) {
    m_StartupPrefetch.join();
  }

  m_RefresherThread.exit();
  m_RefresherThread.wait();

  if (m_StructureDeleter.joinable()) {
    m_StructureDeleter.join();
  }

  saveCurrentProfile();

  // profile has to be cleaned up before the modinfo-buffer is cleared
  m_CurrentProfile.reset();

  ModInfo::clear();
  m_ModList.setProfile(nullptr);
  //  NexusInterface::instance()->cleanup();

  delete m_DirectoryStructure;
}

void OrganizerCore::storeSettings()
{
  if (m_CurrentProfile != nullptr) {
    m_Settings.game().setSelectedProfileName(m_CurrentProfile->name());
  }

  m_ExecutablesList.store(m_Settings);

  FileDialogMemory::save(m_Settings);

  const auto result = m_Settings.sync();

  if (result != QSettings::NoError) {
    QString reason;

    if (result == QSettings::AccessError) {
      reason = tr("File is write protected");
    } else if (result == QSettings::FormatError) {
      reason = tr("Invalid file format (probably a bug)");
    } else {
      reason = tr("Unknown error %1").arg(result);
    }

    QMessageBox::critical(
        qApp->activeWindow(), tr("Failed to write settings"),
        tr("An error occurred trying to write back MO settings to %1: %2")
            .arg(m_Settings.filename(), reason));
  }
}

void OrganizerCore::updateExecutablesList()
{
  if (m_PluginContainer == nullptr) {
    log::error("can't update executables list now");
    return;
  }

  m_ExecutablesList.load(managedGame(), m_Settings);
}

void OrganizerCore::updateModInfoFromDisc()
{
  finishStartupPrefetch();

  ModInfo::updateFromDisc(m_Settings.paths().mods(), *this,
                          m_Settings.interface().displayForeign(),
                          m_Settings.refreshThreadCount());
}

void OrganizerCore::setUserInterface(IUserInterface* ui)
{
  storeSettings();

  m_UserInterface = ui;

  QWidget* w = nullptr;
  if (m_UserInterface) {
    w = m_UserInterface->mainWindow();
  }

  m_InstallationManager.setParentWidget(w);
  m_Updater.setUserInterface(w);
  m_UILocker.setUserInterface(w);
  m_DownloadManager.setParentWidget(w);

  checkForUpdates();
}

void OrganizerCore::checkForUpdates()
{
  // this currently wouldn't work reliably if the ui isn't initialized yet to
  // display the result
  if (m_UserInterface != nullptr) {
    m_Updater.testForUpdate(m_Settings);
  }
}

void OrganizerCore::connectPlugins(PluginContainer* container)
{
  m_PluginContainer = container;
  m_Updater.setPluginContainer(m_PluginContainer);
  m_InstallationManager.setPluginContainer(m_PluginContainer);
  m_DownloadManager.setPluginContainer(m_PluginContainer);
  m_ModList.setPluginContainer(m_PluginContainer);

  if (!m_GameName.isEmpty()) {
    m_GamePlugin = m_PluginContainer->game(m_GameName);
    emit managedGameChanged(m_GamePlugin);
  }

  connect(m_PluginContainer, &PluginContainer::pluginEnabled, [&](IPlugin* plugin) {
    m_PluginEnabled(plugin);
  });
  connect(m_PluginContainer, &PluginContainer::pluginDisabled, [&](IPlugin* plugin) {
    m_PluginDisabled(plugin);
  });

  connect(&m_PluginContainer->gameFeatures(), &GameFeatures::modDataContentUpdated,
          [this](ModDataContent const* contentFeature) {
            if (contentFeature) {
              m_Contents = ModDataContentHolder(contentFeature->getAllContents());
            } else {
              m_Contents = ModDataContentHolder();
            }
          });
}

void OrganizerCore::setManagedGame(MOBase::IPluginGame* game)
{
  m_GameName   = game->gameName();
  m_GamePlugin = game;
  qApp->setProperty("managed_game", QVariant::fromValue(m_GamePlugin));
  emit managedGameChanged(m_GamePlugin);
}

Settings& OrganizerCore::settings()
{
  return m_Settings;
}

bool OrganizerCore::nexusApi(bool retry)
{
  auto* accessManager = NexusInterface::instance().getAccessManager();

  if ((accessManager->validateAttempted() || accessManager->validated()) && !retry) {
    // previous attempt, maybe even successful
    return false;
  } else {
    QString apiKey;
    if (GlobalSettings::nexusApiKey(apiKey)) {
      // credentials stored or user entered them manually
      log::debug("attempt to verify nexus api key");
      accessManager->apiCheck(apiKey);
      return true;
    } else {
      // no credentials stored and user didn't enter them
      accessManager->refuseValidation();
      return false;
    }
  }
}

void OrganizerCore::startMOUpdate()
{
  if (nexusApi()) {
    m_PostLoginTasks.append([&]() {
      m_Updater.startUpdate();
    });
  } else {
    m_Updater.startUpdate();
  }
}

void OrganizerCore::downloadRequestedNXM(const QString& url)
{
  log::debug("download requested: {}", url);
  if (nexusApi()) {
    m_PendingDownloads.append(url);
  } else {
    m_DownloadManager.addNXMDownload(url);
  }
}

void OrganizerCore::userInterfaceInitialized()
{
  m_UserInterfaceInitialized(m_UserInterface->mainWindow());
}

void OrganizerCore::profileCreated(MOBase::IProfile* profile)
{
  m_ProfileCreated(profile);
}

void OrganizerCore::profileRenamed(MOBase::IProfile* profile, QString const& oldName,
                                   QString const& newName)
{
  m_ProfileRenamed(profile, oldName, newName);
}

void OrganizerCore::profileRemoved(QString const& profileName)
{
  m_ProfileRemoved(profileName);
}

void OrganizerCore::downloadRequested(QNetworkReply* reply, QString gameName, int modID,
                                      const QString& fileName)
{
  try {
    if (m_DownloadManager.addDownload(reply, QStringList(), fileName, gameName, modID,
                                      0, new ModRepositoryFileInfo(gameName, modID))) {
      MessageDialog::showMessage(tr("Download started"), qApp->activeWindow());
    }
  } catch (const std::exception& e) {
    MessageDialog::showMessage(tr("Download failed"), qApp->activeWindow());
    log::error("exception starting download: {}", e.what());
  }
}

void OrganizerCore::removeOrigin(const QString& name)
{
  FilesOrigin& origin = m_DirectoryStructure->getOriginByName(ToWString(name));
  origin.enable(false);
  refreshLists();
}

void OrganizerCore::downloadSpeed(const QString& serverName, int bytesPerSecond)
{
  m_Settings.network().setDownloadSpeed(serverName, bytesPerSecond);
}

InstallationManager* OrganizerCore::installationManager()
{
  return &m_InstallationManager;
}

bool OrganizerCore::createDirectory(const QString& path)
{
  if (!QDir(path).exists() && !QDir().mkpath(path)) {
    QMessageBox::critical(nullptr, QObject::tr("Error"),
                          QObject::tr("Failed to create \"%1\". Your user "
                                      "account probably lacks permission.")
                              .arg(QDir::toNativeSeparators(path)));
    return false;
  } else {
    return true;
  }
}

bool OrganizerCore::checkPathSymlinks()
{
  const bool hasSymlink = (QFileInfo(m_Settings.paths().profiles()).isSymLink() ||
                           QFileInfo(m_Settings.paths().mods()).isSymLink() ||
                           QFileInfo(m_Settings.paths().overwrite()).isSymLink());

  if (hasSymlink) {
    log::warn(
        "{}",
        QObject::tr(
            "One of the configured MO2 directories (profiles, mods, or overwrite) "
            "is on a path containing a symbolic (or other) link. This is likely to "
            "be incompatible with MO2's virtual filesystem."));

    return false;
  }

  return true;
}

bool OrganizerCore::bootstrap()
{
  const auto dirs = {m_Settings.paths().profiles(), m_Settings.paths().mods(),
                     m_Settings.paths().downloads(), m_Settings.paths().overwrite(),
                     QString::fromStdWString(getGlobalCoreDumpPath())};

  for (auto&& dir : dirs) {
    if (!createDirectory(dir)) {
      return false;
    }
  }

  if (!checkPathSymlinks()) {
    return false;
  }

  if (!cycleDiagnostics()) {
    return false;
  }

  // log if there are any dmp files
  const auto hasCrashDumps = !QDir(QString::fromStdWString(getGlobalCoreDumpPath()))
                                  .entryList({"*.dmp"}, QDir::Files)
                                  .empty();

  if (hasCrashDumps) {
    log::debug("there are crash dumps in '{}'",
               QString::fromStdWString(getGlobalCoreDumpPath()));
  }

  return true;
}

void OrganizerCore::createDefaultProfile()
{
  QString profilesPath = settings().paths().profiles();
  if (QDir(profilesPath).entryList(QDir::AllDirs | QDir::NoDotAndDotDot).size() == 0) {
    Profile newProf(QString::fromStdWString(AppConfig::defaultProfileName()),
                    managedGame(), gameFeatures(), false);

    m_ProfileCreated(&newProf);
  }
}

void OrganizerCore::prepareVFS()
{
  const auto fileCounts = m_DirectoryStructure != nullptr
                              ? m_DirectoryStructure->originFileCounts()
                              : std::vector<std::pair<std::wstring, size_t>>();
  m_USVFS.updateMapping(fileMapping(m_CurrentProfile->name(), QString()), &fileCounts);
}

void OrganizerCore::updateVFSParams(log::Levels logLevel,
                                    env::CoreDumpTypes coreDumpType,
                                    const QString& crashDumpsPath,
                                    std::chrono::seconds spawnDelay,
                                    QString executableBlacklist,
                                    const QStringList& skipFileSuffixes,
                                    const QStringList& skipDirectories)
{
  setGlobalCoreDumpType(coreDumpType);

  m_USVFS.updateParams(logLevel, coreDumpType, crashDumpsPath, spawnDelay,
                       executableBlacklist, skipFileSuffixes, skipDirectories);
}

void OrganizerCore::setLogLevel(log::Levels level)
{
  m_Settings.diagnostics().setLogLevel(level);

  updateVFSParams(
      m_Settings.diagnostics().logLevel(), m_Settings.diagnostics().coreDumpType(),
      QString::fromStdWString(getGlobalCoreDumpPath()),
      m_Settings.diagnostics().spawnDelay(), m_Settings.executablesBlacklist(),
      m_Settings.skipFileSuffixes(), m_Settings.skipDirectories());

  log::getDefault().setLevel(m_Settings.diagnostics().logLevel());
}

bool OrganizerCore::cycleDiagnostics()
{
  const auto maxDumps = settings().diagnostics().maxCoreDumps();
  const auto path     = QString::fromStdWString(getGlobalCoreDumpPath());

  if (maxDumps > 0) {
    removeOldFiles(path, "*.dmp", maxDumps, QDir::Time | QDir::Reversed);
  }

  return true;
}

env::CoreDumpTypes OrganizerCore::getGlobalCoreDumpType()
{
  return g_coreDumpType;
}

void OrganizerCore::setGlobalCoreDumpType(env::CoreDumpTypes type)
{
  g_coreDumpType = type;
}

std::wstring OrganizerCore::getGlobalCoreDumpPath()
{
  if (qApp) {
    const auto dp = qApp->property("dataPath");
    if (!dp.isNull()) {
      return dp.toString().toStdWString() + L"/" + AppConfig::dumpsDir();
    }
  }

  return {};
}

void OrganizerCore::setCurrentProfile(const QString& profileName)
{
  if ((m_CurrentProfile != nullptr) && (profileName == m_CurrentProfile->name())) {
    return;
  }

  log::debug("selecting profile '{}'", profileName);

  QDir profileBaseDir(settings().paths().profiles());

  const auto subdirs = profileBaseDir.entryList(QDir::AllDirs | QDir::NoDotAndDotDot);

  QString profileDir;

  // the profile name may not have the correct case, which breaks other parts
  // of the ui like the profile combobox, which walks directories on its own
  //
  // find the real name with the correct case by walking the directories
  for (auto&& dirName : subdirs) {
    if (QString::compare(dirName, profileName, Qt::CaseInsensitive) == 0) {
      profileDir = profileBaseDir.absoluteFilePath(dirName);
      break;
    }
  }

  if (profileDir.isEmpty()) {
    log::error("profile '{}' does not exist", profileName);

    // selected profile doesn't exist. Ensure there is at least one profile,
    // then pick any one
    createDefaultProfile();

    profileDir = profileBaseDir.absoluteFilePath(
        profileBaseDir.entryList(QDir::AllDirs | QDir::NoDotAndDotDot).at(0));

    log::error("picked profile '{}' instead", QDir(profileDir).dirName());

    reportError(tr("The selected profile '%1' does not exist. The profile '%2' will be "
                   "used instead")
                    .arg(profileName)
                    .arg(QDir(profileDir).dirName()));
  }

  // Keep the old profile to emit signal-changed:
  auto oldProfile = std::move(m_CurrentProfile);

  m_CurrentProfile =
      std::make_unique<Profile>(QDir(profileDir), managedGame(), gameFeatures());

  m_ModList.setProfile(m_CurrentProfile.get());

  if (m_CurrentProfile->invalidationActive(nullptr)) {
    m_CurrentProfile->activateInvalidation();
  } else {
    m_CurrentProfile->deactivateInvalidation();
  }

  m_Settings.game().setSelectedProfileName(m_CurrentProfile->name());

  connect(m_CurrentProfile.get(), qOverload<uint>(&Profile::modStatusChanged),
          [this](auto&& index) {
            modStatusChanged(index);
          });
  connect(m_CurrentProfile.get(), qOverload<QList<uint>>(&Profile::modStatusChanged),
          [this](auto&& indexes) {
            modStatusChanged(indexes);
          });
  refreshDirectoryStructure();

  m_CurrentProfile->debugDump();

  emit profileChanged(oldProfile.get(), m_CurrentProfile.get());
  m_ProfileChanged(oldProfile.get(), m_CurrentProfile.get());
}

MOBase::IModRepositoryBridge* OrganizerCore::createNexusBridge() const
{
  return new NexusBridge(m_PluginContainer);
}

QString OrganizerCore::profileName() const
{
  if (m_CurrentProfile != nullptr) {
    return m_CurrentProfile->name();
  } else {
    return "";
  }
}

QString OrganizerCore::profilePath() const
{
  if (m_CurrentProfile != nullptr) {
    return m_CurrentProfile->absolutePath();
  } else {
    return "";
  }
}

QString OrganizerCore::downloadsPath() const
{
  return QDir::fromNativeSeparators(m_Settings.paths().downloads());
}

QString OrganizerCore::overwritePath() const
{
  return QDir::fromNativeSeparators(m_Settings.paths().overwrite());
}

QString OrganizerCore::basePath() const
{
  return QDir::fromNativeSeparators(m_Settings.paths().base());
}

QString OrganizerCore::modsPath() const
{
  return QDir::fromNativeSeparators(m_Settings.paths().mods());
}

MOBase::VersionInfo OrganizerCore::appVersion() const
{
  return m_Updater.getVersion();
}

MOBase::IPluginGame* OrganizerCore::getGame(const QString& name) const
{
  for (IPluginGame* game : m_PluginContainer->plugins<IPluginGame>()) {
    if (game != nullptr &&
        game->gameShortName().compare(name, Qt::CaseInsensitive) == 0)
      return game;
  }
  return nullptr;
}

MOBase::IModInterface* OrganizerCore::createMod(GuessedValue<QString>& name)
{
  // plugins can pass any name; a "/" would create nested folders and a mod that can't
  // be removed, so apply the same rules as the create mod dialog
  QString fixedName = name;
  if (!fixDirectoryName(fixedName)) {
    log::error("can't create a mod named '{}', the name is not a valid folder name",
               static_cast<const QString&>(name));
    return nullptr;
  }
  if (fixedName != static_cast<const QString&>(name)) {
    log::warn("mod name '{}' changed to '{}' to be a valid folder name",
              static_cast<const QString&>(name), fixedName);
    name->clear();
    name->append(fixedName);
  }

  auto result = m_InstallationManager.testOverwrite(name);
  if (!result) {
    return nullptr;
  }

  m_InstallationManager.setModsDirectory(m_Settings.paths().mods());

  QString targetDirectory =
      QDir::fromNativeSeparators(m_Settings.paths().mods()).append("/").append(name);

  QSettings settingsFile(targetDirectory + "/meta.ini", QSettings::IniFormat);

  if (!result.merged()) {
    settingsFile.setValue("modid", 0);
    settingsFile.setValue("version", "");
    settingsFile.setValue("newestVersion", "");
    settingsFile.setValue("category", 0);
    settingsFile.setValue("installationFile", "");

    settingsFile.remove("installedFiles");
    settingsFile.beginWriteArray("installedFiles", 0);
    settingsFile.endArray();
  }

  // shouldn't this use the existing mod in case of a merge? also, this does not refresh
  // the indices in the ModInfo structure
  return ModInfo::createFrom(QDir(targetDirectory), *this).data();
}

void OrganizerCore::modDataChanged(MOBase::IModInterface*)
{
  refresh(false);
}

QVariant OrganizerCore::pluginSetting(const QString& pluginName,
                                      const QString& key) const
{
  return m_Settings.plugins().setting(pluginName, key);
}

void OrganizerCore::setPluginSetting(const QString& pluginName, const QString& key,
                                     const QVariant& value)
{
  m_Settings.plugins().setSetting(pluginName, key, value);
}

QVariant OrganizerCore::persistent(const QString& pluginName, const QString& key,
                                   const QVariant& def) const
{
  return m_Settings.plugins().persistent(pluginName, key, def);
}

void OrganizerCore::setPersistent(const QString& pluginName, const QString& key,
                                  const QVariant& value, bool sync)
{
  m_Settings.plugins().setPersistent(pluginName, key, value, sync);
}

QString OrganizerCore::pluginDataPath()
{
  return qApp->applicationDirPath() + "/" + ToQString(AppConfig::pluginPath()) +
         "/data";
}

MOBase::IModInterface* OrganizerCore::installMod(const QString& archivePath,
                                                 int priority, bool reinstallation,
                                                 ModInfo::Ptr currentMod,
                                                 const QString& initModName)
{
  return installArchive(archivePath, reinstallation ? -1 : priority, reinstallation,
                        currentMod, initModName)
      .get();
}

std::pair<unsigned int, ModInfo::Ptr>
OrganizerCore::doInstall(const QString& archivePath, GuessedValue<QString> modName,
                         ModInfo::Ptr currentMod, int priority, bool reinstallation)
{
  if (m_CurrentProfile == nullptr) {
    return {-1, nullptr};
  }

  if (m_InstallationManager.isRunning()) {
    QMessageBox::information(qApp->activeWindow(), tr("Installation cancelled"),
                             tr("Another installation is currently in progress."),
                             QMessageBox::Ok);
    return {-1, nullptr};
  }

  bool hasIniTweaks = false;
  m_CurrentProfile->writeModlistNow();
  m_InstallationManager.setModsDirectory(m_Settings.paths().mods());
  m_InstallationManager.notifyInstallationStart(archivePath, reinstallation,
                                                currentMod);
  auto result = m_InstallationManager.install(archivePath, modName, hasIniTweaks);

  if (result) {
    MessageDialog::showMessage(tr("Installation successful"), qApp->activeWindow());

    // we wait for the directory structure to be ready before notifying the mod list,
    // this prevents issue with third-party plugins, e.g., if the installed mod is
    // activated before the structure is ready
    //
    // we need to fetch modIndex() within the call back because the index is only
    // valid after the call to refresh(), but we do not want to connect after
    // refresh()
    //
    connect(
        this, &OrganizerCore::directoryStructureReady, this,
        [=] {
          const int modIndex = ModInfo::getIndex(modName);
          if (modIndex != UINT_MAX) {
            const auto modInfo = ModInfo::getByIndex(modIndex);
            m_ModList.notifyModInstalled(modInfo.get());
          }
        },
        Qt::SingleShotConnection);

    refreshAfterInstall(modName);

    const auto modIndex  = ModInfo::getIndex(modName);
    ModInfo::Ptr modInfo = nullptr;
    if (modIndex != UINT_MAX) {
      modInfo = ModInfo::getByIndex(modIndex);

      if (priority != -1 && !result.mergedOrReplaced()) {
        m_ModList.changeModPriority(modIndex, priority);
      }

      if (hasIniTweaks && m_UserInterface != nullptr &&
          (QMessageBox::question(qApp->activeWindow(), tr("Configure Mod"),
                                 tr("This mod contains ini tweaks. Do you "
                                    "want to configure them now?"),
                                 QMessageBox::Yes | QMessageBox::No) ==
           QMessageBox::Yes)) {
        m_UserInterface->displayModInformation(modInfo, modIndex,
                                               ModInfoTabIDs::IniFiles);
      }

      m_InstallationManager.notifyInstallationEnd(result, modInfo);
    } else {
      reportError(tr("mod not found: %1").arg(qUtf8Printable(modName)));
    }
    emit modInstalled(modName);
    QTimer::singleShot(2000, this, [this] {
      nexusAuthors().queryMissing();
    });
    return {modIndex, modInfo};
  } else {
    if (result.result() == MOBase::IPluginInstaller::RESULT_CATEGORYREQUESTED) {
      CategoriesDialog dialog(qApp->activeWindow());

      if (dialog.exec() == QDialog::Accepted) {
        dialog.commitChanges();
        refresh();
      }
    } else {
      m_InstallationManager.notifyInstallationEnd(result, nullptr);
      if (m_InstallationManager.wasCancelled()) {
        QMessageBox::information(
            qApp->activeWindow(), tr("Extraction cancelled"),
            tr("The installation was cancelled while extracting files. "
               "If this was prior to a FOMOD setup, this warning may be ignored. "
               "However, if this was during installation, the mod will likely be "
               "missing "
               "files."),
            QMessageBox::Ok);
        refresh();
      }
    }
  }

  return {-1, nullptr};
}

ModInfo::Ptr OrganizerCore::installDownload(int index, int priority)
{
  ScopedDisableDirWatcher scopedDirwatcher(&m_DownloadManager);

  try {
    QString fileName        = m_DownloadManager.getFilePath(index);
    QString downloadName    = m_DownloadManager.getFileName(index);
    QString gameName        = m_DownloadManager.getGameName(index);
    int modID               = m_DownloadManager.getModID(index);
    int fileID              = m_DownloadManager.getFileInfo(index)->fileID;
    ModInfo::Ptr currentMod = nullptr;
    GuessedValue<QString> modName;

    // see if there already are mods with the specified mod id
    if (modID > 0) {
      std::vector<ModInfo::Ptr> modInfo = ModInfo::getByModID(gameName, modID);
      for (auto iter = modInfo.begin(); iter != modInfo.end(); ++iter) {
        std::vector<ModInfo::EFlag> flags = (*iter)->getFlags();
        if (std::find(flags.begin(), flags.end(), ModInfo::FLAG_BACKUP) ==
            flags.end()) {
          modName.update((*iter)->name(), GUESS_PRESET);
          currentMod = *iter;
          (*iter)->saveMeta();
        }
      }
    }

    const auto [modIndex, modInfo] =
        doInstall(fileName, modName, currentMod, priority, false);

    if (modInfo != nullptr) {
      // written now: the next install into this mod (a merge) reads meta.ini again,
      // and the periodic save may not have come by then
      modInfo->addInstalledFile(modID, fileID);
      modInfo->saveMeta();

      // the installer runs the event loop, downloads can be added or removed
      // meanwhile and the index may now point to another download
      const int downloadIndex = m_DownloadManager.indexByName(downloadName);
      if (downloadIndex >= 0) {
        m_DownloadManager.markInstalled(downloadIndex);
        if (settings().interface().hideDownloadsAfterInstallation()) {
          m_DownloadManager.removeDownload(downloadIndex, false);
        }
      }
    }

    return modInfo;
  } catch (const std::exception& e) {
    reportError(QString(e.what()));
  }

  return nullptr;
}

ModInfo::Ptr OrganizerCore::installArchive(const QString& archivePath, int priority,
                                           bool reinstallation, ModInfo::Ptr currentMod,
                                           const QString& initModName)
{
  GuessedValue<QString> modName;
  if (!initModName.isEmpty()) {
    modName.update(initModName, GUESS_USER);
  }
  const auto [modIndex, modInfo] =
      doInstall(archivePath, modName, currentMod, priority, reinstallation);
  if (m_CurrentProfile == nullptr) {
    return nullptr;
  }

  if (modInfo != nullptr) {
    auto dlIdx = m_DownloadManager.indexByName(QFileInfo(archivePath).fileName());
    if (dlIdx != -1) {
      int modId  = m_DownloadManager.getModID(dlIdx);
      int fileId = m_DownloadManager.getFileInfo(dlIdx)->fileID;
      modInfo->addInstalledFile(modId, fileId);
      modInfo->saveMeta();
    }
    m_DownloadManager.markInstalled(archivePath);
  }
  return modInfo;
}

QString OrganizerCore::resolvePath(const QString& fileName) const
{
  if (m_DirectoryStructure == nullptr) {
    return QString();
  }
  const FileEntryPtr file =
      m_DirectoryStructure->searchFile(ToWString(fileName), nullptr);
  if (file.get() != nullptr) {
    return ToQString(file->getFullPath());
  } else {
    return QString();
  }
}

QStringList OrganizerCore::listDirectories(const QString& directoryName) const
{
  QStringList result;
  DirectoryEntry* dir = m_DirectoryStructure;
  if (!directoryName.isEmpty())
    dir = dir->findSubDirectoryRecursive(ToWString(directoryName));
  if (dir != nullptr) {
    for (const auto& d : dir->getSubDirectories()) {
      result.append(ToQString(d->getName()));
    }
  }
  return result;
}

QStringList
OrganizerCore::findFiles(const QString& path,
                         const std::function<bool(const QString&)>& filter) const
{
  QStringList result;
  DirectoryEntry* dir = m_DirectoryStructure;
  if (!path.isEmpty() && path != ".")
    dir = dir->findSubDirectoryRecursive(ToWString(path));
  if (dir != nullptr) {
    std::vector<FileEntryPtr> files = dir->getFiles();
    for (FileEntryPtr& file : files) {
      QString fullPath = ToQString(file->getFullPath());
      if (filter(ToQString(file->getName()))) {
        result.append(fullPath);
      }
    }
  }
  return result;
}

QStringList OrganizerCore::getFileOrigins(const QString& fileName) const
{
  QStringList result;
  const FileEntryPtr file =
      m_DirectoryStructure->searchFile(ToWString(fileName), nullptr);

  if (file.get() != nullptr) {
    result.append(
        ToQString(m_DirectoryStructure->getOriginByID(file->getOrigin()).getName()));
    foreach (const auto& i, file->getAlternatives()) {
      result.append(
          ToQString(m_DirectoryStructure->getOriginByID(i.originID()).getName()));
    }
  }
  return result;
}

QList<MOBase::IOrganizer::FileInfo> OrganizerCore::findFileInfos(
    const QString& path,
    const std::function<bool(const MOBase::IOrganizer::FileInfo&)>& filter) const
{
  QList<IOrganizer::FileInfo> result;
  DirectoryEntry* dir = m_DirectoryStructure;
  if (!path.isEmpty() && path != ".")
    dir = dir->findSubDirectoryRecursive(ToWString(path));
  if (dir != nullptr) {
    std::vector<FileEntryPtr> files = dir->getFiles();
    for (FileEntryPtr file : files) {
      IOrganizer::FileInfo info;
      info.filePath    = ToQString(file->getFullPath());
      bool fromArchive = false;
      info.origins.append(ToQString(
          m_DirectoryStructure->getOriginByID(file->getOrigin(fromArchive)).getName()));
      info.archive = fromArchive ? ToQString(file->getArchive().name()) : "";
      for (const auto& idx : file->getAlternatives()) {
        info.origins.append(
            ToQString(m_DirectoryStructure->getOriginByID(idx.originID()).getName()));
      }

      if (filter(info)) {
        result.append(info);
      }
    }
  }
  return result;
}

DownloadManager* OrganizerCore::downloadManager()
{
  return &m_DownloadManager;
}

PluginList* OrganizerCore::pluginList()
{
  return &m_PluginList;
}

ModList* OrganizerCore::modList()
{
  return &m_ModList;
}

bool OrganizerCore::previewFileWithAlternatives(QWidget* parent, QString fileName,
                                                int selectedOrigin)
{
  fileName = QDir::fromNativeSeparators(fileName);

  // what we have is an absolute path to the file in its actual location (for the
  // primary origin) what we want is the path relative to the virtual data directory

  // we need to look in the virtual directory for the file to make sure the info is up
  // to date.

  // check if the file comes from the actual data folder instead of a mod
  QDir gameDirectory   = managedGame()->dataDirectory().absolutePath();
  QString relativePath = gameDirectory.relativeFilePath(fileName);
  QDir dirRelativePath = gameDirectory.relativeFilePath(fileName);

  // if the file is on a different drive the dirRelativePath will actually be an
  // absolute path so we make sure that is not the case
  if (!dirRelativePath.isAbsolute() && !relativePath.startsWith("..")) {
    fileName = relativePath;
  } else {
    // crude: we search for the next slash after the base mod directory to skip
    // everything up to the data-relative directory
    int offset = settings().paths().mods().size() + 1;
    offset     = fileName.indexOf("/", offset);
    fileName   = fileName.mid(offset + 1);
  }

  const FileEntryPtr file =
      directoryStructure()->searchFile(ToWString(fileName), nullptr);

  if (file.get() == nullptr) {
    reportError(tr("file not found: %1").arg(qUtf8Printable(fileName)));
    return false;
  }

  // set up preview dialog
  PreviewDialog preview(fileName, parent);

  auto addFunc = [&](int originId, std::wstring archiveName = L"") {
    FilesOrigin& origin = directoryStructure()->getOriginByID(originId);
    QString filePath =
        QDir::fromNativeSeparators(ToQString(origin.getPath())) + "/" + fileName;
    if (QFile::exists(filePath)) {
      // it's very possible the file doesn't exist, because it's inside an archive. we
      // don't support that
      QWidget* wid = m_PluginContainer->previewGenerator().genPreview(filePath);
      if (wid == nullptr) {
        reportError(tr("failed to generate preview for %1").arg(filePath));
      } else {
        preview.addVariant(ToQString(origin.getName()), wid);
      }
    } else if (archiveName != L"") {
      auto archiveFile = directoryStructure()->searchFile(archiveName);
      if (archiveFile.get() != nullptr) {
        try {
          libbsarch::bs_archive archiveLoader;
          archiveLoader.load_from_disk(archiveFile->getFullPath());
          libbsarch::memory_blob fileData =
              archiveLoader.extract_to_memory(fileName.toStdWString());
          QByteArray convertedFileData((char*)(fileData.data), fileData.size);
          QWidget* wid = m_PluginContainer->previewGenerator().genArchivePreview(
              convertedFileData, filePath);
          if (wid == nullptr) {
            reportError(tr("failed to generate preview for %1").arg(filePath));
          } else {
            preview.addVariant(ToQString(origin.getName()), wid);
          }
        } catch (std::exception& e) {
        }
      }
    }
  };

  if (selectedOrigin == -1) {
    // don't bother with the vector of origins, just add them as they come
    addFunc(file->getOrigin(), file->isFromArchive() ? file->getArchive().name() : L"");
    for (const auto& alt : file->getAlternatives()) {
      addFunc(alt.originID(), alt.isFromArchive() ? alt.archive().name() : L"");
    }
  } else {
    std::vector<int> origins;

    // start with the primary origin
    origins.push_back(file->getOrigin());

    // add other origins, push to front if it's the selected one
    for (const auto& alt : file->getAlternatives()) {
      if (alt.originID() == selectedOrigin) {
        origins.insert(origins.begin(), alt.originID());
      } else {
        origins.push_back(alt.originID());
      }
    }

    // can't be empty; either the primary origin was the selected one, or it
    // was one of the alternatives, which got inserted in front

    if (origins[0] != selectedOrigin) {
      // sanity check, this shouldn't happen unless the caller passed an
      // incorrect id

      log::warn("selected preview origin {} not found in list of alternatives",
                selectedOrigin);
    }

    for (int id : origins) {
      addFunc(id);
    }
  }

  if (preview.numVariants() > 0) {
    preview.exec();
    return true;
  } else {
    QMessageBox::information(parent, tr("Sorry"),
                             tr("Sorry, can't preview anything. This function "
                                "currently does not support extracting from bsas."));

    return false;
  }
}

bool OrganizerCore::previewFile(QWidget* parent, const QString& originName,
                                const QString& path)
{
  if (!QFile::exists(path)) {
    reportError(tr("File '%1' not found.").arg(path));
    return false;
  }

  PreviewDialog preview(path, parent);

  QWidget* wid = m_PluginContainer->previewGenerator().genPreview(path);
  if (wid == nullptr) {
    reportError(tr("Failed to generate preview for %1").arg(path));
    return false;
  }

  preview.addVariant(originName, wid);
  preview.exec();

  return true;
}

boost::signals2::connection OrganizerCore::onAboutToRun(
    const std::function<bool(const QString&, const QDir&, const QString&)>& func)
{
  return m_AboutToRun.connect(func);
}

boost::signals2::connection OrganizerCore::onFinishedRun(
    const std::function<void(const QString&, unsigned int)>& func)
{
  return m_FinishedRun.connect(func);
}

boost::signals2::connection
OrganizerCore::onUserInterfaceInitialized(std::function<void(QMainWindow*)> const& func)
{
  return m_UserInterfaceInitialized.connect(func);
}

boost::signals2::connection
OrganizerCore::onProfileCreated(std::function<void(MOBase::IProfile*)> const& func)
{
  return m_ProfileCreated.connect(func);
}

boost::signals2::connection OrganizerCore::onProfileRenamed(
    std::function<void(MOBase::IProfile*, QString const&, QString const&)> const& func)
{
  return m_ProfileRenamed.connect(func);
}

boost::signals2::connection
OrganizerCore::onProfileRemoved(std::function<void(QString const&)> const& func)
{
  return m_ProfileRemoved.connect(func);
}

boost::signals2::connection
OrganizerCore::onProfileChanged(std::function<void(IProfile*, IProfile*)> const& func)
{
  return m_ProfileChanged.connect(func);
}

boost::signals2::connection OrganizerCore::onPluginSettingChanged(
    std::function<void(QString const&, const QString& key, const QVariant&,
                       const QVariant&)> const& func)
{
  return m_PluginSettingChanged.connect(func);
}

boost::signals2::connection
OrganizerCore::onPluginEnabled(std::function<void(const IPlugin*)> const& func)
{
  return m_PluginEnabled.connect(func);
}

boost::signals2::connection
OrganizerCore::onPluginDisabled(std::function<void(const IPlugin*)> const& func)
{
  return m_PluginDisabled.connect(func);
}

boost::signals2::connection
OrganizerCore::onNextRefresh(std::function<void()> const& func,
                             RefreshCallbackGroup group, RefreshCallbackMode mode)
{
  if (m_DirectoryUpdate || mode == RefreshCallbackMode::FORCE_WAIT_FOR_REFRESH) {
    return m_OnNextRefreshCallbacks.connect(static_cast<int>(group), func);
  } else {
    func();
    return {};
  }
}

void OrganizerCore::refresh(bool saveChanges)
{
  // don't lose changes!
  if (saveChanges) {
    m_CurrentProfile->writeModlistNow(true);
  }

  updateModInfoFromDisc();
  m_CurrentProfile->refreshModStatus();

  m_ModList.notifyChange(-1);

  refreshDirectoryStructure();

  emit refreshTriggered();
}

void OrganizerCore::refreshAfterInstall(const QString& modName)
{
  m_CurrentProfile->writeModlistNow(true);

  finishStartupPrefetch();
  ModInfo::updateFromDiscAfterInstall(m_Settings.paths().mods(), *this,
                                      m_Settings.interface().displayForeign(),
                                      m_Settings.refreshThreadCount(), modName);
  m_CurrentProfile->refreshModStatus();

  m_ModList.notifyChange(-1);

  refreshDirectoryStructure();

  emit refreshTriggered();
}

void OrganizerCore::discardQueuedPluginListSaves()
{
  ++m_PluginListRereads;
}

void OrganizerCore::refreshESPList(bool force)
{
  onNextRefresh(
      [this, force] {
        TimeThis tt("OrganizerCore::refreshESPList()");

        m_CurrentProfile->writeModlist();

        if (m_BeforePluginListRefresh) {
          m_BeforePluginListRefresh();
        }

        // clear list
        try {
          m_PluginList.refresh(m_CurrentProfile->name(), *m_DirectoryStructure,
                               m_CurrentProfile->getLockedOrderFileName(), force);

          if (m_InRefreshCallbacks && force) {
            m_FreshPluginListFiles = pluginListFilesState();
          }
        } catch (const std::exception& e) {
          m_FreshPluginListFiles.reset();
          reportError(tr("Failed to refresh list of esps: %1").arg(e.what()));
        }
      },
      RefreshCallbackGroup::CORE, RefreshCallbackMode::RUN_NOW_IF_POSSIBLE);
}

void OrganizerCore::refreshBSAList()
{
  TimeThis tt("OrganizerCore::refreshBSAList()");

  auto archives = gameFeatures().gameFeature<DataArchives>();

  if (archives != nullptr) {
    m_ArchivesInit = false;

    // default archives are the ones enabled outside MO. if the list can't be
    // found (which might
    // happen if ini files are missing) use hard-coded defaults (preferrably the
    // same the game would use)
    m_DefaultArchives = archives->archives(m_CurrentProfile.get());
    if (m_DefaultArchives.length() == 0) {
      m_DefaultArchives = archives->vanillaArchives();
    }

    m_ActiveArchives.clear();

    auto iter        = enabledArchives();
    m_ActiveArchives = toStringList(iter.begin(), iter.end());
    if (m_ActiveArchives.isEmpty()) {
      m_ActiveArchives = m_DefaultArchives;
    }

    if (m_UserInterface != nullptr) {
      m_UserInterface->updateBSAList(m_DefaultArchives, m_ActiveArchives);
      m_UserInterface->archivesWriter().write();
    }

    m_ArchivesInit = true;
  }
}

void OrganizerCore::refreshLists()
{
  if ((m_CurrentProfile != nullptr) && m_DirectoryStructure->isPopulated()) {
    if (m_InRefreshCallbacks && m_FreshPluginListFiles &&
        *m_FreshPluginListFiles == pluginListFilesState()) {
      log::debug("plugin list already refreshed against this structure");
    } else {
      refreshESPList(true);
    }
    refreshBSAList();
  }  // no point in refreshing lists if no files have been added to the directory
     // tree
}

QString OrganizerCore::pluginListFilesState() const
{
  // the contents, not the times: bsplugins rewrites lockedorder.txt with the same
  // contents on each of its refreshes
  QString state = m_CurrentProfile->name();
  for (const QString& path :
       {m_CurrentProfile->getPluginsFileName(), m_CurrentProfile->getLoadOrderFileName(),
        m_CurrentProfile->getLockedOrderFileName()}) {
    QFile file(path);
    const QByteArray hash =
        file.open(QIODevice::ReadOnly)
            ? QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha1).toHex()
            : QByteArray("missing");
    state += QString("|%1:%2").arg(path, QString::fromLatin1(hash));
  }
  return state;
}

void OrganizerCore::updateModActiveState(int index, bool active)
{
  QList<unsigned int> modsToUpdate;
  modsToUpdate.append(index);
  updateModsActiveState(modsToUpdate, active);
}

void OrganizerCore::updateModsActiveState(const QList<unsigned int>& modIndices,
                                          bool active)
{
  int enabled = 0;
  for (auto index : modIndices) {
    ModInfo::Ptr modInfo = ModInfo::getByIndex(index);
    QDir dir(modInfo->absolutePath());
    for (const QString& esm : dir.entryList(QStringList() << "*.esm", QDir::Files)) {
      const FileEntryPtr file = m_DirectoryStructure->findFile(ToWString(esm));
      if (file.get() == nullptr) {
        log::warn("failed to activate {}", esm);
        continue;
      }

      if (active != m_PluginList.isEnabled(esm) && file->getAlternatives().empty()) {
        m_PluginList.blockSignals(true);
        m_PluginList.enableESP(esm, active);
        m_PluginList.blockSignals(false);
      }
    }

    for (const QString& esl : dir.entryList(QStringList() << "*.esl", QDir::Files)) {
      const FileEntryPtr file = m_DirectoryStructure->findFile(ToWString(esl));
      if (file.get() == nullptr) {
        log::warn("failed to activate {}", esl);
        continue;
      }

      if (active != m_PluginList.isEnabled(esl) && file->getAlternatives().empty()) {
        m_PluginList.blockSignals(true);
        m_PluginList.enableESP(esl, active);
        m_PluginList.blockSignals(false);
        ++enabled;
      }
    }
    QStringList esps = dir.entryList(QStringList() << "*.esp", QDir::Files);
    for (const QString& esp : esps) {
      const FileEntryPtr file = m_DirectoryStructure->findFile(ToWString(esp));
      if (file.get() == nullptr) {
        log::warn("failed to activate {}", esp);
        continue;
      }

      if (active != m_PluginList.isEnabled(esp) && file->getAlternatives().empty()) {
        m_PluginList.blockSignals(true);
        m_PluginList.enableESP(esp, active);
        m_PluginList.blockSignals(false);
        ++enabled;
      }
    }
  }
  if (active && (enabled > 1)) {
    MessageDialog::showMessage(
        tr("Multiple esps/esls activated, please check that they don't conflict."),
        qApp->activeWindow());
  }
  m_PluginList.refreshLoadOrder();
  // immediately save affected lists
  m_PluginListsWriter.writeImmediately(false);
}

void OrganizerCore::updateModInDirectoryStructure(unsigned int index,
                                                  ModInfo::Ptr modInfo)
{
  QMap<unsigned int, ModInfo::Ptr> allModInfo;
  allModInfo[index] = modInfo;
  updateModsInDirectoryStructure(allModInfo);
}

void OrganizerCore::updateModsInDirectoryStructure(
    QMap<unsigned int, ModInfo::Ptr> modInfo)
{
  // the structure changes in place, so no plugin list refreshed meanwhile is fresh
  m_FreshPluginListFiles.reset();
  const bool inRefreshCallbacks = m_InRefreshCallbacks;
  m_InRefreshCallbacks          = false;
  ON_BLOCK_EXIT([&]() {
    m_InRefreshCallbacks = inRefreshCallbacks;
  });

  addModsFilesToStructure(modInfo);
  activateModsPluginsAndArchives(modInfo);
}

void OrganizerCore::addModsFilesToStructure(const QMap<unsigned int, ModInfo::Ptr>& modInfo)
{
  std::vector<DirectoryRefresher::EntryInfo> entries;

  for (auto idx : modInfo.keys()) {
    entries.push_back({modInfo[idx]->name(),
                       modInfo[idx]->absolutePath(),
                       modInfo[idx]->stealFiles(),
                       {},
                       m_CurrentProfile->getModPriority(idx)});
  }

  m_DirectoryRefresher->addMultipleModsFilesToStructure(m_DirectoryStructure, entries);

  DirectoryRefresher::cleanStructure(m_DirectoryStructure);
}

bool OrganizerCore::activateModsPluginsAndArchives(
    const QMap<unsigned int, ModInfo::Ptr>& modInfo)
{
  // Most mods have neither plugins nor archives; for those, the plugin list has nothing
  // to activate, and the callers refresh it once the origins are sorted anyway.
  bool pluginsOrArchives = false;
  for (auto idx : modInfo.keys()) {
    const QDir dir(modInfo[idx]->absolutePath());
    if (!dir.entryList({"*.esp", "*.esm", "*.esl", "*.bsa", "*.ba2"}, QDir::Files)
             .isEmpty()) {
      pluginsOrArchives = true;
      break;
    }
  }

  if (pluginsOrArchives) {
    // need to refresh plugin list now so we can activate esps
    refreshESPList(true);
    // activate all esps of the specified mod so the bsas get activated along with
    // it
    m_PluginList.blockSignals(true);
    updateModsActiveState(modInfo.keys(), true);
    m_PluginList.blockSignals(false);

    // now we need to refresh the bsa list and save it so there is no confusion
    // about what archives are available and active; without plugins or archives in
    // these mods, the list stays the same
    refreshBSAList();
    if (m_UserInterface != nullptr) {
      m_UserInterface->archivesWriter().writeImmediately(false);
    }
  }

  std::vector<QString> archives = enabledArchives();
  m_DirectoryRefresher->setMods(m_CurrentProfile->getActiveMods(),
                                std::set<QString>(archives.begin(), archives.end()));

  // finally also add files from bsas to the directory structure
  for (auto idx : modInfo.keys()) {
    m_DirectoryRefresher->addModBSAToStructure(
        m_DirectoryStructure, modInfo[idx]->name(),
        m_CurrentProfile->getModPriority(idx), modInfo[idx]->absolutePath(),
        modInfo[idx]->archives());
  }

  return pluginsOrArchives;
}

void OrganizerCore::loggedInAction(QWidget* parent, std::function<void()> f)
{
  if (NexusInterface::instance().getAccessManager()->validated()) {
    f();
  } else if (!m_Settings.network().offlineMode()) {
    QString apiKey;
    if (GlobalSettings::nexusApiKey(apiKey)) {
      doAfterLogin([f] {
        f();
      });
      NexusInterface::instance().getAccessManager()->apiCheck(apiKey);
    } else {
      MessageDialog::showMessage(tr("You need to be logged in with Nexus"), parent);
    }
  }
}

void OrganizerCore::requestDownload(const QUrl& url, QNetworkReply* reply)
{
  if (!m_PluginContainer) {
    return;
  }
  for (IPluginModPage* modPage : m_PluginContainer->plugins<MOBase::IPluginModPage>()) {
    if (m_PluginContainer->isEnabled(modPage)) {
      ModRepositoryFileInfo* fileInfo = new ModRepositoryFileInfo();
      if (modPage->handlesDownload(url, reply->url(), *fileInfo)) {
        fileInfo->repository = modPage->name();
        m_DownloadManager.addDownload(reply, fileInfo);
        return;
      }
    }
  }

  // no mod found that could handle the download. Is it a nexus mod?
  if (url.host() == "www.nexusmods.com") {
    QString gameName = "";
    int modID        = 0;
    int fileID       = 0;
    QRegularExpression nameExp("www\\.nexusmods\\.com/(\\a+)/");
    auto match = nameExp.match(url.toString());
    if (match.hasMatch()) {
      gameName = match.captured(1);
    }
    QRegularExpression modExp("mods/(\\d+)");
    match = modExp.match(url.toString());
    if (match.hasMatch()) {
      modID = match.captured(1).toInt();
    }
    QRegularExpression fileExp("fid=(\\d+)");
    match = fileExp.match(url.toString());
    if (match.hasMatch()) {
      fileID = match.captured(1).toInt();
    }
    m_DownloadManager.addDownload(reply,
                                  new ModRepositoryFileInfo(gameName, modID, fileID));
  } else {
    if (QMessageBox::question(qApp->activeWindow(), tr("Download?"),
                              tr("A download has been started but no installed "
                                 "page plugin recognizes it.\n"
                                 "If you download anyway no information (i.e. "
                                 "version) will be associated with the "
                                 "download.\n"
                                 "Continue?"),
                              QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
      m_DownloadManager.addDownload(reply, new ModRepositoryFileInfo());
    }
  }
}

PluginContainer& OrganizerCore::pluginContainer() const
{
  return *m_PluginContainer;
}

GameFeatures& OrganizerCore::gameFeatures() const
{
  return pluginContainer().gameFeatures();
}

IPluginGame const* OrganizerCore::managedGame() const
{
  return m_GamePlugin;
}

IOrganizer const* OrganizerCore::managedGameOrganizer() const
{
  return m_PluginContainer->requirements(m_GamePlugin).m_Organizer;
}

std::vector<QString> OrganizerCore::enabledArchives()
{
  std::vector<QString> result;
  if (settings().archiveParsing()) {
    QFile archiveFile(m_CurrentProfile->getArchivesFileName());
    if (archiveFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
      const QByteArray contents = archiveFile.readAll();
      archiveFile.close();
      const QStringList lines =
          QString::fromUtf8(contents).split('\n', Qt::SkipEmptyParts);
      result.reserve(lines.size());
      for (const QString& line : lines) {
        result.emplace_back(line.trimmed());
      }
    }
  }
  return result;
}

void OrganizerCore::refreshDirectoryStructure()
{
  if (m_DirectoryUpdate) {
    log::debug("can't refresh, already in progress");
    return;
  }

  log::debug("refreshing structure");
  m_DirectoryUpdate = true;

  m_CurrentProfile->writeModlistNow(true);
  const auto activeModList = m_CurrentProfile->getActiveMods();
  const auto archives      = enabledArchives();

  m_DirectoryRefresher->setMods(activeModList,
                                std::set<QString>(archives.begin(), archives.end()));

  // runs refresh() in a thread
  QTimer::singleShot(0, m_DirectoryRefresher.get(), &DirectoryRefresher::refresh);
}

void OrganizerCore::onDirectoryRefreshed()
{
  log::debug("directory refreshed, finishing up");
  TimeThis tt("OrganizerCore::onDirectoryRefreshed()");

  DirectoryEntry* newStructure = m_DirectoryRefresher->stealDirectoryStructure();
  Q_ASSERT(newStructure != m_DirectoryStructure);

  if (newStructure == nullptr) {
    // TODO: don't know why this happens, this slot seems to get called twice
    // with only one emit
    return;
  }

  std::swap(m_DirectoryStructure, newStructure);
  m_VirtualFileTree.invalidate();

  if (m_StructureDeleter.joinable()) {
    m_StructureDeleter.join();
  }

  m_StructureDeleter = MOShared::startSafeThread([=] {
    log::debug("structure deleter thread start");
    delete newStructure;
    log::debug("structure deleter thread done");
  });

  log::debug("clearing caches");
  for (int i = 0; i < m_ModList.rowCount(); ++i) {
    ModInfo::Ptr modInfo = ModInfo::getByIndex(i);
    modInfo->clearCaches();
  }

  // needs to be done before post refresh tasks
  m_DirectoryUpdate = false;

  log::debug("running post refresh tasks");
  m_InRefreshCallbacks = true;
  m_FreshPluginListFiles.reset();
  m_OnNextRefreshCallbacks();
  m_OnNextRefreshCallbacks.disconnect_all_slots();

  if (m_CurrentProfile != nullptr) {
    log::debug("refreshing lists");
    refreshLists();
  }

  m_InRefreshCallbacks = false;
  m_FreshPluginListFiles.reset();

  emit directoryStructureReady();

  // diagnostics only: how much of the private memory is live heap blocks and how
  // much is freed blocks the heaps keep, a few seconds after each refresh
  static const bool heapReport = qEnvironmentVariableIsSet("MO2_HEAP_REPORT");
  if (heapReport) {
    QTimer::singleShot(5000, [] {
      HANDLE heaps[64];
      const DWORD count = GetProcessHeaps(64, heaps);
      for (DWORD h = 0; h < std::min<DWORD>(count, 64); ++h) {
        std::uint64_t busy = 0, freeBytes = 0, blocks = 0, regions = 0;
        std::map<std::size_t, std::uint64_t> bySize;
        if (!HeapLock(heaps[h])) {
          continue;
        }
        PROCESS_HEAP_ENTRY e{};
        while (HeapWalk(heaps[h], &e)) {
          if (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) {
            busy += e.cbData;
            ++blocks;
            if (e.cbData < 4096) {
              bySize[e.cbData / 16 * 16] += e.cbData;
            } else {
              // large blocks by power of two, as 1xxxxx
              std::size_t p = 4096;
              while (p * 2 <= e.cbData) {
                p *= 2;
              }
              bySize[1000000000 + p] += e.cbData;
            }
          } else if (e.wFlags & PROCESS_HEAP_REGION) {
            ++regions;
          } else if (!(e.wFlags & PROCESS_HEAP_UNCOMMITTED_RANGE)) {
            freeBytes += e.cbData;
          }
        }
        HeapUnlock(heaps[h]);
        if (busy < 1024 * 1024) {
          continue;
        }
        std::vector<std::pair<std::uint64_t, std::size_t>> top;
        for (auto&& [size, bytes] : bySize) {
          top.emplace_back(bytes, size);
        }
        std::sort(top.rbegin(), top.rend());
        std::string sizes;
        for (std::size_t i = 0; i < std::min<std::size_t>(top.size(), 20); ++i) {
          const std::size_t s = top[i].second;
          sizes += s >= 1000000000 ? std::format(" >={}K:{}MB", (s - 1000000000) >> 10,
                                                 top[i].first >> 20)
                                   : std::format(" {}B:{}MB", s, top[i].first >> 20);
        }
        log::info("heap {}: busy {} MB in {} blocks, free {} MB; by size{}", h,
                  busy >> 20, blocks, freeBytes >> 20, sizes);
      }
    });
  }

  // the authors of the mods installed from Nexus, once a session, a little after the
  // start so that it does not compete with it
  if (!m_AuthorsAsked) {
    m_AuthorsAsked = true;
    QTimer::singleShot(15000, this, [this] {
      nexusAuthors().queryMissing();
    });
    // the bug reports in the background, when enabled, after that
    QTimer::singleShot(60000, this, [this] {
      if (m_Settings.nexus().bugChecks()) {
        nexusBugs().checkStale();
      }
    });
  }

  log::debug("refresh done");
}

NexusAuthors& OrganizerCore::nexusAuthors()
{
  if (!m_NexusAuthors) {
    m_NexusAuthors = std::make_unique<NexusAuthors>(*this);
  }
  return *m_NexusAuthors;
}

NexusBugs& OrganizerCore::nexusBugs()
{
  if (!m_NexusBugs) {
    m_NexusBugs = std::make_unique<NexusBugs>(*this);
  }
  return *m_NexusBugs;
}

void OrganizerCore::clearCaches(std::vector<unsigned int> const& indices) const
{
  const auto insert = [](auto& dest, const auto& from) {
    dest.insert(from.begin(), from.end());
  };
  std::set<unsigned int> allIndices;
  for (const auto index : indices) {
    ModInfo::Ptr modInfo = ModInfo::getByIndex(index);

    if (m_CurrentProfile->modEnabled(index)) {
      // if the mod is enabled, we need to first clear its cache so that
      // getModOverwrite(), ..., returns the newly conflicting mods (in case
      // the mod just got enabled)
      modInfo->clearCaches();
      insert(allIndices, modInfo->getModOverwrite());
      insert(allIndices, modInfo->getModOverwritten());
      insert(allIndices, modInfo->getModArchiveOverwrite());
      insert(allIndices, modInfo->getModArchiveOverwritten());
      insert(allIndices, modInfo->getModArchiveLooseOverwrite());
      insert(allIndices, modInfo->getModArchiveLooseOverwritten());
    } else {
      // if the mod is disabled, we need to first fetch the conflicting
      // mods, and then clear the cache
      insert(allIndices, modInfo->getModOverwrite());
      insert(allIndices, modInfo->getModOverwritten());
      insert(allIndices, modInfo->getModArchiveOverwrite());
      insert(allIndices, modInfo->getModArchiveOverwritten());
      insert(allIndices, modInfo->getModArchiveLooseOverwrite());
      insert(allIndices, modInfo->getModArchiveLooseOverwritten());
      modInfo->clearCaches();
    }
  }

  for (auto& index : allIndices) {
    ModInfo::getByIndex(index)->clearCaches();
  }
}

void OrganizerCore::modPrioritiesChanged(const QModelIndexList& indices)
{
  for (unsigned int i = 0; i < currentProfile()->numMods(); ++i) {
    int priority = currentProfile()->getModPriority(i);
    if (currentProfile()->modEnabled(i)) {
      ModInfo::Ptr modInfo = ModInfo::getByIndex(i);
      // priorities in the directory structure are one higher because data is 0
      directoryStructure()
          ->getOriginByName(MOBase::ToWString(modInfo->internalName()))
          .setPriority(priority + 1);
    }
  }
  refreshBSAList();
  currentProfile()->writeModlist();
  directoryStructure()->getFileRegister()->sortOrigins();

  std::vector<unsigned int> vindices;

  for (auto& idx : indices) {
    vindices.push_back(idx.data(ModList::IndexRole).toInt());
  }

  clearCaches(vindices);
}

namespace
{

// whether a mod has, at its root, files the plugin and archive lists are made from:
// plugins, archives and the .ini read along with a plugin of the same name
bool affectsPluginLists(const ModInfo::Ptr& modInfo)
{
  const QDir dir(modInfo->absolutePath());
  for (const QString& name : dir.entryList(
           {"*.esp", "*.esm", "*.esl", "*.bsa", "*.ba2", "*.ini"}, QDir::Files)) {
    // MO2's own file, never part of the data folder
    if (name.compare("meta.ini", Qt::CaseInsensitive) != 0) {
      return true;
    }
  }
  return false;
}

bool hasPlugins(const ModInfo::Ptr& modInfo)
{
  const QDir dir(modInfo->absolutePath());
  return !dir.entryList({"*.esp", "*.esm", "*.esl"}, QDir::Files).isEmpty();
}

struct SortedFile
{
  OriginID origin;
  std::wstring archive;
  int order;
  std::vector<std::tuple<OriginID, std::wstring, int>> alternatives;

  bool operator==(const SortedFile&) const = default;
};

std::vector<std::optional<SortedFile>> snapshotOrigins(const FileRegister& files)
{
  std::vector<std::optional<SortedFile>> result(files.highestCount());
  for (FileIndex i = 0; i < result.size(); ++i) {
    if (const FileEntryPtr file = files.getFile(i)) {
      SortedFile s{file->getOrigin(), file->getArchive().name(),
                   file->getArchive().order(), {}};
      for (const auto& alt : file->getAlternatives()) {
        s.alternatives.emplace_back(alt.originID(), alt.archive().name(),
                                    alt.archive().order());
      }
      result[i] = std::move(s);
    }
  }
  return result;
}

}  // namespace

void OrganizerCore::modStatusChanged(unsigned int index)
{
  modStatusChanged(QList<unsigned int>{index});
}

void OrganizerCore::modStatusChanged(QList<unsigned int> index)
{
  TimeThis total("OrganizerCore::modStatusChanged()");

  // the structure changes in place, so no plugin list refreshed meanwhile is fresh
  m_FreshPluginListFiles.reset();
  const bool inRefreshCallbacks = m_InRefreshCallbacks;
  m_InRefreshCallbacks          = false;
  ON_BLOCK_EXIT([&]() {
    m_InRefreshCallbacks = inRefreshCallbacks;
  });

  try {
    QMap<unsigned int, ModInfo::Ptr> modsToEnable;
    QMap<unsigned int, ModInfo::Ptr> modsToDisable;
    std::vector<unsigned int> vindices;
    // a mod with no plugin, archive or plugin .ini at its root leaves the plugin and
    // archive lists as they are, so they are not rebuilt for it
    bool listsAffected = false;
    for (auto idx : index) {
      const ModInfo::Ptr modInfo = ModInfo::getByIndex(idx);
      if (m_CurrentProfile->modEnabled(idx)) {
        modsToEnable[idx] = modInfo;
      } else {
        modsToDisable[idx] = modInfo;
      }
      vindices.push_back(idx);
      if (!listsAffected && affectsPluginLists(modInfo)) {
        listsAffected = true;
      }
    }

    // the files whose origins the toggle changed; only these need sorting again when
    // no other origin changes priority
    std::set<std::wstring> toggledOrigins;
    std::vector<FileEntryPtr> touchedFiles;

    if (!modsToEnable.isEmpty()) {
      // only the loose files for now: the plugin list is refreshed for the enabled
      // plugins once the origins are sorted, so it is not refreshed twice
      TimeThis tt("OrganizerCore::modStatusChanged() enable");
      addModsFilesToStructure(modsToEnable);
      for (const auto& modInfo : modsToEnable) {
        const std::wstring name = ToWString(modInfo->name());
        toggledOrigins.insert(name);
        if (m_DirectoryStructure->originExists(name)) {
          const auto files = m_DirectoryStructure->getOriginByName(name).getFiles();
          touchedFiles.insert(touchedFiles.end(), files.begin(), files.end());
        }
      }
    }
    if (!modsToDisable.isEmpty()) {
      TimeThis tt("OrganizerCore::modStatusChanged() disable");
      bool anyPlugins = false;
      for (const auto& modInfo : modsToDisable) {
        if (hasPlugins(modInfo)) {
          anyPlugins = true;
          break;
        }
      }
      if (anyPlugins) {
        updateModsActiveState(modsToDisable.keys(), false);
      }
      for (auto idx : modsToDisable.keys()) {
        const std::wstring name = ToWString(modsToDisable[idx]->name());
        toggledOrigins.insert(name);
        if (m_DirectoryStructure->originExists(name)) {
          FilesOrigin& origin = m_DirectoryStructure->getOriginByName(name);
          const auto files    = origin.getFiles();
          touchedFiles.insert(touchedFiles.end(), files.begin(), files.end());
          origin.enable(false);
        }
      }
      if (m_UserInterface != nullptr) {
        m_UserInterface->archivesWriter().write();
      }
    }

    bool otherOriginsMoved = false;
    {
      TimeThis tt("OrganizerCore::modStatusChanged() priorities");
      for (unsigned int i = 0; i < m_CurrentProfile->numMods(); ++i) {
        ModInfo::Ptr modInfo = ModInfo::getByIndex(i);
        // priorities in the directory structure are one higher because data is 0
        const int priority     = m_CurrentProfile->getModPriority(i) + 1;
        const std::wstring name = ToWString(modInfo->name());
        if (m_DirectoryStructure->originExists(name)) {
          FilesOrigin& origin = m_DirectoryStructure->getOriginByName(name);
          if (origin.getPriority() != priority) {
            if (!otherOriginsMoved && !toggledOrigins.contains(name) &&
                !origin.getFiles().empty()) {
              otherOriginsMoved = true;
            }
            origin.setPriority(priority);
          }
        }
      }
    }

    {
      TimeThis tt("OrganizerCore::modStatusChanged() sortOrigins");
      auto* const fileRegister = m_DirectoryStructure->getFileRegister().get();
      if (otherOriginsMoved) {
        fileRegister->sortOrigins();
      } else {
        for (const auto& file : touchedFiles) {
          if (file && fileRegister->getFile(file->getIndex()) == file) {
            file->sortOrigins();
          }
        }
      }
    }

    // the plugins and archives of the enabled mods, now that the origins are sorted
    bool listsFresh = false;
    if (!modsToEnable.isEmpty()) {
      TimeThis tt("OrganizerCore::modStatusChanged() activate");
      std::set<OriginID> enabledIDs;
      for (const auto& modInfo : modsToEnable) {
        const std::wstring name = ToWString(modInfo->name());
        if (m_DirectoryStructure->originExists(name)) {
          enabledIDs.insert(m_DirectoryStructure->getOriginByName(name).getID());
        }
      }

      const bool activated = activateModsPluginsAndArchives(modsToEnable);

      // files from their archives came in after the sort
      bool archivesAdded = false;
      for (const auto& modInfo : modsToEnable) {
        if (!modInfo->archives().isEmpty()) {
          archivesAdded = true;
          break;
        }
      }
      bool archiveFilesAtRoot = false;
      if (archivesAdded) {
        auto* const fileRegister = m_DirectoryStructure->getFileRegister().get();
        for (const auto& modInfo : modsToEnable) {
          const std::wstring name = ToWString(modInfo->name());
          if (m_DirectoryStructure->originExists(name)) {
            for (const auto& file : m_DirectoryStructure->getOriginByName(name).getFiles()) {
              if (file && fileRegister->getFile(file->getIndex()) == file) {
                file->sortOrigins();
              }
            }
          }
        }

        // the lists are made from the files at the root of the data folder only
        for (const auto& file : m_DirectoryStructure->getFiles()) {
          if (!file) {
            continue;
          }
          bool archive = false;
          if (enabledIDs.contains(file->getOrigin(archive)) && archive) {
            archiveFilesAtRoot = true;
            break;
          }
          for (const auto& alt : file->getAlternatives()) {
            if (enabledIDs.contains(alt.originID()) && alt.isFromArchive()) {
              archiveFilesAtRoot = true;
              break;
            }
          }
          if (archiveFilesAtRoot) {
            break;
          }
        }
      }

      // refreshed and activated after the disabled origins were removed and the
      // origins sorted: nothing left for refreshLists() to pick up
      listsFresh = activated && !archiveFilesAtRoot;
    }

    static const bool verify = qEnvironmentVariableIntValue("MO2_VERIFY_TOGGLE_SORT") == 1;
    if (verify && !otherOriginsMoved) {
      auto* const fileRegister = m_DirectoryStructure->getFileRegister().get();
      const auto partial       = snapshotOrigins(*fileRegister);
      fileRegister->sortOrigins();
      const auto full       = snapshotOrigins(*fileRegister);
      std::size_t different = 0;
      for (std::size_t i = 0; i < std::min(partial.size(), full.size()); ++i) {
        if (partial[i] != full[i]) {
          ++different;
        }
      }
      log::info("toggle sort check: {} files sorted, {} of {} differ from a full sort, "
                "lists {}",
                touchedFiles.size(), different, full.size(),
                !listsAffected ? "untouched" : (listsFresh ? "refreshed once" : "refreshed"));
    }

    // what the second refresh would have given
    const auto listsState = [this] {
      QStringList state;
      for (const QString& name : m_PluginList.pluginNames()) {
        state << QString("%1|%2|%3|%4")
                     .arg(name)
                     .arg(m_PluginList.priority(name))
                     .arg(static_cast<int>(m_PluginList.state(name)))
                     .arg(m_PluginList.origin(name));
      }
      state.sort();
      state << m_ActiveArchives;
      return state;
    };
    if (verify && (listsFresh || !listsAffected)) {
      const QStringList once = listsState();
      refreshLists();
      const QStringList again = listsState();
      log::info("toggle lists check: {} entries, same after refreshing again: {}",
                once.size(), once == again);
      if (once != again) {
        const QSet<QString> a(once.begin(), once.end()), b(again.begin(), again.end());
        log::info("  only after one refresh: {}", QStringList((a - b).values()).join("; "));
        log::info("  only after two: {}", QStringList((b - a).values()).join("; "));
      }
    }

    if (listsAffected && !listsFresh) {
      TimeThis tt("OrganizerCore::modStatusChanged() refreshLists");
      refreshLists();
    }
    clearCaches(vindices);
    m_ModList.notifyModStateChanged(index);

  } catch (const std::exception& e) {
    reportError(tr("failed to update mod list: %1").arg(e.what()));
  }
}

void OrganizerCore::loginSuccessful(bool necessary)
{
  if (necessary) {
    MessageDialog::showMessage(tr("login successful"), qApp->activeWindow());
  }
  for (QString url : m_PendingDownloads) {
    downloadRequestedNXM(url);
  }
  m_PendingDownloads.clear();
  for (auto task : m_PostLoginTasks) {
    task();
  }

  m_PostLoginTasks.clear();
  NexusInterface::instance().loginCompleted();
}

void OrganizerCore::loginSuccessfulUpdate(bool necessary)
{
  if (necessary) {
    MessageDialog::showMessage(tr("login successful"), qApp->activeWindow());
  }
  m_Updater.startUpdate();
}

void OrganizerCore::loginFailed(const QString& message)
{
  qCritical().nospace().noquote() << "Nexus API validation failed: " << message;

  if (QMessageBox::question(qApp->activeWindow(), tr("Login failed"),
                            tr("Login failed, try again?")) == QMessageBox::Yes) {
    if (nexusApi(true)) {
      return;
    }
  }

  if (!m_PendingDownloads.isEmpty()) {
    MessageDialog::showMessage(
        tr("login failed: %1. Download will not be associated with an account")
            .arg(message),
        qApp->activeWindow());
    for (QString url : m_PendingDownloads) {
      downloadRequestedNXM(url);
    }
    m_PendingDownloads.clear();
  } else {
    MessageDialog::showMessage(tr("login failed: %1").arg(message),
                               qApp->activeWindow());
    m_PostLoginTasks.clear();
  }
  NexusInterface::instance().loginCompleted();
}

void OrganizerCore::loginFailedUpdate(const QString& message)
{
  MessageDialog::showMessage(
      tr("login failed: %1. You need to log-in with Nexus to update MO.").arg(message),
      qApp->activeWindow());
}

void OrganizerCore::syncOverwrite()
{
  ModInfo::Ptr modInfo = ModInfo::getOverwrite();
  SyncOverwriteDialog syncDialog(modInfo->absolutePath(), m_DirectoryStructure,
                                 qApp->activeWindow());
  if (syncDialog.exec() == QDialog::Accepted) {
    syncDialog.apply(QDir::fromNativeSeparators(m_Settings.paths().mods()));
    modInfo->diskContentModified();
    refreshDirectoryStructure();
  }
}

QString OrganizerCore::oldMO1HookDll() const
{
  if (auto extender = gameFeatures().gameFeature<ScriptExtender>()) {
    QString hookdll =
        QDir::toNativeSeparators(managedGame()->dataDirectory().absoluteFilePath(
            extender->PluginPath() + "/hook.dll"));
    if (QFile(hookdll).exists())
      return hookdll;
  }
  return QString();
}

std::vector<unsigned int> OrganizerCore::activeProblems() const
{
  std::vector<unsigned int> problems;
  const auto& hookdll = oldMO1HookDll();
  if (!hookdll.isEmpty()) {
    // This warning will now be shown every time the problems are checked, which is a
    // bit of a "log spam". But since this is a sever error which will most likely make
    // the game crash/freeze/etc. and is very hard to diagnose,  this "log spam" will
    // make it easier for the user to notice the warning.
    log::warn("hook.dll found in game folder: {}", hookdll);
    problems.push_back(PROBLEM_MO1SCRIPTEXTENDERWORKAROUND);
  }
  return problems;
}

QString OrganizerCore::shortDescription(unsigned int key) const
{
  switch (key) {
  case PROBLEM_MO1SCRIPTEXTENDERWORKAROUND: {
    return tr(
        "MO1 \"Script Extender\" load mechanism has left hook.dll in your game folder");
  } break;
  default: {
    return tr("Description missing");
  } break;
  }
}

QString OrganizerCore::fullDescription(unsigned int key) const
{
  switch (key) {
  case PROBLEM_MO1SCRIPTEXTENDERWORKAROUND: {
    return tr("<a href=\"%1\">hook.dll</a> has been found in your game folder (right "
              "click to copy the full path). "
              "This is most likely a leftover of setting the ModOrganizer 1 load "
              "mechanism to \"Script Extender\", "
              "in which case you must remove this file either by changing the load "
              "mechanism in ModOrganizer 1 or "
              "manually removing the file, otherwise the game is likely to crash and "
              "burn.")
        .arg(oldMO1HookDll());
    break;
  }
  default: {
    return tr("Description missing");
  } break;
  }
}

bool OrganizerCore::hasGuidedFix(unsigned int) const
{
  return false;
}

void OrganizerCore::startGuidedFix(unsigned int) const {}

bool OrganizerCore::saveCurrentLists()
{
  if (m_DirectoryUpdate) {
    log::warn("not saving lists during directory update");
    return false;
  }

  try {
    savePluginList();
    if (m_UserInterface != nullptr) {
      m_UserInterface->archivesWriter().write();
    }
  } catch (const std::exception& e) {
    reportError(tr("failed to save load order: %1").arg(e.what()));
  }

  return true;
}

void OrganizerCore::savePluginList()
{
  onNextRefresh(
      [this, rereads = m_PluginListRereads]() {
        if (rereads != m_PluginListRereads) {
          log::debug("skipping a plugin list save queued before the files were reread");
          return;
        }

        m_PluginList.saveTo(m_CurrentProfile->getLockedOrderFileName());
        m_PluginList.saveLoadOrder(*m_DirectoryStructure);

        // the files now hold what the list holds
        if (m_FreshPluginListFiles) {
          m_FreshPluginListFiles = pluginListFilesState();
        }
      },
      RefreshCallbackGroup::CORE, RefreshCallbackMode::RUN_NOW_IF_POSSIBLE);
}

void OrganizerCore::saveCurrentProfile()
{
  if (m_CurrentProfile == nullptr) {
    return;
  }

  m_CurrentProfile->writeModlist();
  m_CurrentProfile->createTweakedIniFile();
  saveCurrentLists();
  storeSettings();
}

ProcessRunner OrganizerCore::processRunner()
{
  return ProcessRunner(*this, m_UserInterface);
}

bool OrganizerCore::beforeRun(
    const QFileInfo& binary, const QDir& cwd, const QString& arguments,
    const QString& profileName, const QString& customOverwrite,
    const QList<MOBase::ExecutableForcedLoadSetting>& forcedLibraries)
{
  saveCurrentProfile();

  // need to wait until directory structure is ready
  if (m_DirectoryUpdate) {
    QEventLoop loop;
    connect(this, &OrganizerCore::directoryStructureReady, &loop, &QEventLoop::quit,
            Qt::ConnectionType::QueuedConnection);
    loop.exec();
  }

  // need to make sure all data is saved before we start the application
  if (m_CurrentProfile != nullptr) {
    m_CurrentProfile->writeModlistNow(true);
  }

  if (!m_AboutToRun(binary.absoluteFilePath(), cwd, arguments)) {
    log::debug("start of \"{}\" cancelled by plugin", binary.absoluteFilePath());
    return false;
  }

  try {
    // the files of each mod, to size the VFS tree before linking it
    const auto fileCounts = m_DirectoryStructure != nullptr
                                ? m_DirectoryStructure->originFileCounts()
                                : std::vector<std::pair<std::wstring, size_t>>();
    m_USVFS.updateMapping(fileMapping(profileName, customOverwrite), &fileCounts);
    m_USVFS.updateForcedLibraries(forcedLibraries);
  } catch (const UsvfsConnectorException& e) {
    log::debug("{}", e.what());
    return false;
  } catch (const std::exception& e) {
    QWidget* w = nullptr;
    if (m_UserInterface) {
      w = m_UserInterface->mainWindow();
    }
    QMessageBox::warning(w, tr("Error"), e.what());
    return false;
  }

  return true;
}

void OrganizerCore::afterRun(const QFileInfo& binary, DWORD exitCode)
{
  // need to remove our stored load order because it may be outdated if a
  // foreign tool changed the file time. After removing that file,
  // refreshESPList will use the file time as the order
  if (managedGame()->loadOrderMechanism() ==
      IPluginGame::LoadOrderMechanism::FileTime) {
    log::debug("removing loadorder.txt");
    QFile::remove(m_CurrentProfile->getLoadOrderFileName());
  }

  refreshDirectoryStructure();

  refreshESPList(true);
  savePluginList();
  cycleDiagnostics();

  // These callbacks should not fiddle with directory structure and ESPs.
  // refreshDirectoryStructure() above is asynchronous, run them once it is done so
  // they see the files the program created
  onNextRefresh(
      [this, path = binary.absoluteFilePath(), exitCode] {
        m_FinishedRun(path, exitCode);
      },
      RefreshCallbackGroup::INTERNAL, RefreshCallbackMode::RUN_NOW_IF_POSSIBLE);
}

ProcessRunner::Results OrganizerCore::waitForAllUSVFSProcesses(UILocker::Reasons reason)
{
  return processRunner().waitForAllUSVFSProcessesWithLock(reason);
}

std::vector<Mapping> OrganizerCore::fileMapping(const QString& profileName,
                                                const QString& customOverwrite)
{
  // need to wait until directory structure is ready
  if (m_DirectoryUpdate) {
    QEventLoop loop;
    connect(this, &OrganizerCore::directoryStructureReady, &loop, &QEventLoop::quit,
            Qt::ConnectionType::QueuedConnection);
    loop.exec();
  }

  IPluginGame* game = qApp->property("managed_game").value<IPluginGame*>();
  Profile profile(QDir(m_Settings.paths().profiles() + "/" + profileName), game,
                  gameFeatures());

  MappingType result;

  QStringList dataPaths;
  dataPaths.append(QDir::toNativeSeparators(game->dataDirectory().absolutePath()));

  for (auto directory : game->secondaryDataDirectories()) {
    dataPaths.append(directory.absolutePath());
  }

  bool overwriteActive = false;

  for (const auto& mod : profile.getActiveMods()) {
    if (std::get<0>(mod).compare("overwrite", Qt::CaseInsensitive) == 0) {
      continue;
    }

    unsigned int modIndex = ModInfo::getIndex(std::get<0>(mod));
    ModInfo::Ptr modPtr   = ModInfo::getByIndex(modIndex);

    bool createTarget = customOverwrite == std::get<0>(mod);

    overwriteActive |= createTarget;

    if (modPtr->isRegular()) {
      for (auto dataPath : dataPaths) {
        result.insert(result.end(), {QDir::toNativeSeparators(std::get<1>(mod)),
                                     dataPath, true, createTarget});
      }
    }
  }

  if (!overwriteActive && !customOverwrite.isEmpty()) {
    throw MyException(
        tr("The designated write target \"%1\" is not enabled.").arg(customOverwrite));
  }

  // the saves of the profile the mapping is for, which is not always the current one
  // (IOrganizer::startApplication with a profile)
  if (profile.localSavesEnabled()) {
    auto localSaves = gameFeatures().gameFeature<LocalSavegames>();
    if (localSaves != nullptr) {
      MappingType saveMap = localSaves->mappings(profile.absolutePath() + "/saves");
      result.reserve(result.size() + saveMap.size());
      result.insert(result.end(), saveMap.begin(), saveMap.end());
    } else {
      log::warn("local save games not supported by this game plugin");
    }
  }

  for (auto dataPath : dataPaths) {
    result.insert(result.end(),
                  {QDir::toNativeSeparators(m_Settings.paths().overwrite()), dataPath,
                   true, customOverwrite.isEmpty()});
  }

  for (MOBase::IPluginFileMapper* mapper :
       m_PluginContainer->plugins<MOBase::IPluginFileMapper>()) {
    IPlugin* plugin = dynamic_cast<IPlugin*>(mapper);
    if (m_PluginContainer->isEnabled(plugin)) {
      MappingType pluginMap = mapper->mappings();
      result.reserve(result.size() + pluginMap.size());
      result.insert(result.end(), pluginMap.begin(), pluginMap.end());
    }
  }

  return result;
}

std::vector<Mapping> OrganizerCore::fileMapping(const QString& dataPath,
                                                const QString& relPath,
                                                const DirectoryEntry* base,
                                                const DirectoryEntry* directoryEntry,
                                                int createDestination)
{
  std::vector<Mapping> result;

  for (FileEntryPtr current : directoryEntry->getFiles()) {
    bool isArchive = false;
    int origin     = current->getOrigin(isArchive);
    if (isArchive || (origin == 0)) {
      continue;
    }

    QString originPath = QString::fromStdWString(base->getOriginByID(origin).getPath());
    QString fileName   = QString::fromStdWString(current->getName());
    //    QString fileName = ToQString(current->getName());
    QString source = originPath + relPath + fileName;
    QString target = dataPath + relPath + fileName;
    if (source != target) {
      result.push_back({source, target, false, false});
    }
  }

  // recurse into subdirectories
  for (const auto& d : directoryEntry->getSubDirectories()) {
    int origin = d->anyOrigin();

    QString originPath = QString::fromStdWString(base->getOriginByID(origin).getPath());
    QString dirName    = QString::fromStdWString(d->getName());
    QString source     = originPath + relPath + dirName;
    QString target     = dataPath + relPath + dirName;

    bool writeDestination = (base == directoryEntry) && (origin == createDestination);

    result.push_back({source, target, true, writeDestination});
    std::vector<Mapping> subRes =
        fileMapping(dataPath, relPath + dirName + "\\", base, d, createDestination);
    result.insert(result.end(), subRes.begin(), subRes.end());
  }
  return result;
}
