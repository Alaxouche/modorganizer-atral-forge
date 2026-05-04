#include "modinforegular.h"

#include "categories.h"
#include "messagedialog.h"
#include "moddatacontent.h"
#include "organizercore.h"
#include "plugincontainer.h"
#include "report.h"
#include "settings.h"
#include "thread_utils.h"
#include <iplugingame.h>

#include <QApplication>
#include <QDirIterator>
#include <QMutex>
#include <QSettings>

#include <sstream>
#include <unordered_map>

using namespace MOBase;
using namespace MOShared;

namespace
{
// Arguably this should be a class static or we should be using FileString rather
// than QString for the names. Or both.
static bool ByName(const ModInfo::Ptr& LHS, const ModInfo::Ptr& RHS)
{
  return QString::compare(LHS->name(), RHS->name(), Qt::CaseInsensitive) < 0;
}
}  // namespace

ModInfoRegular::ModInfoRegular(const QDir& path, OrganizerCore& core)
    : ModInfoWithConflictInfo(core), m_Name(path.dirName()),
      m_Path(path.absolutePath()), m_Repository(),
      m_GameName(core.managedGame()->gameShortName()), m_IsAlternate(false),
      m_Converted(false), m_Validated(false), m_MetaInfoChanged(false),
      m_EndorsedState(EndorsedState::ENDORSED_UNKNOWN),
      m_TrackedState(TrackedState::TRACKED_UNKNOWN),
      m_NexusBridge(&core.pluginContainer())
{
  m_CreationTime = QFileInfo(path.absolutePath()).birthTime();
  // read out the meta-file for information
  readMeta();
  if (m_GameName.compare(core.managedGame()->gameShortName(), Qt::CaseInsensitive) != 0)
    if (!core.managedGame()->primarySources().contains(m_GameName, Qt::CaseInsensitive))
      m_IsAlternate = true;

  // populate m_Archives
  m_Archives = QStringList();
  if (Settings::instance().archiveParsing()) {
    archives(true);
  }

  connect(&m_NexusBridge,
          SIGNAL(descriptionAvailable(QString, int, QVariant, QVariant)), this,
          SLOT(nxmDescriptionAvailable(QString, int, QVariant, QVariant)));
  connect(&m_NexusBridge, SIGNAL(endorsementToggled(QString, int, QVariant, QVariant)),
          this, SLOT(nxmEndorsementToggled(QString, int, QVariant, QVariant)));
  connect(&m_NexusBridge, SIGNAL(trackingToggled(QString, int, QVariant, bool)), this,
          SLOT(nxmTrackingToggled(QString, int, QVariant, bool)));
  connect(&m_NexusBridge,
          SIGNAL(requestFailed(QString, int, int, QVariant, int, QString)), this,
          SLOT(nxmRequestFailed(QString, int, int, QVariant, int, QString)));
}

ModInfoRegular::~ModInfoRegular()
{
  try {
    saveMeta();
  } catch (const std::exception& e) {
    log::error("failed to save meta information for \"{}\": {}", m_Name, e.what());
  }
}

bool ModInfoRegular::isEmpty() const
{
  if (const int known = m_EmptyState.load(); known >= 0) {
    return known == 1;
  }

  bool empty = false;
  QDirIterator iter(m_Path, QDir::NoDotAndDotDot | QDir::Files | QDir::Dirs);
  if (!iter.hasNext()) {
    empty = true;
  } else {
    iter.next();
    empty = (iter.fileName() == "meta.ini") && !iter.hasNext();
  }

  m_EmptyState.store(empty ? 1 : 0);
  return empty;
}

void ModInfoRegular::diskContentModified()
{
  m_EmptyState.store(-1);
  ModInfoWithConflictInfo::diskContentModified();
}

ModInfoRegular::MetaData ModInfoRegular::readMetaData(const QString& metaPath)
{
  QSettings metaFile(metaPath, QSettings::IniFormat);

  MetaData meta;
  meta.comments = metaFile.value("comments", "").toString();
  meta.author         = metaFile.value("author").toString();
  meta.uploader       = metaFile.value("uploader").toString();
  meta.uploaderId     = metaFile.value("uploaderId", 0).toInt();
  meta.authorsChecked = QDateTime::fromString(
      metaFile.value("authorsChecked").toString(), Qt::ISODate);
  meta.bugReports  = metaFile.value("bugReports", 0).toInt();
  meta.bugsChecked = QDateTime::fromString(metaFile.value("bugsChecked").toString(),
                                           Qt::ISODate);
  meta.notes    = metaFile.value("notes", "").toString();
  if (metaFile.contains("gameName")) {
    meta.gameName = metaFile.value("gameName").toString();
  }
  meta.nexusID = metaFile.value("modid", -1).toInt();
  meta.version.parse(metaFile.value("version", "").toString());
  meta.newestVersion    = metaFile.value("newestVersion", "").toString();
  meta.ignoredVersion   = metaFile.value("ignoredVersion", "").toString();
  meta.installationFile = metaFile.value("installationFile", "").toString();
  meta.mergedInstallationFiles =
      metaFile.value("mergedInstallationFiles").toStringList();
  meta.nexusDescription = metaFile.value("nexusDescription", "").toString();
  meta.nexusFileStatus  = metaFile.value("nexusFileStatus", "1").toInt();
  meta.nexusCategory    = metaFile.value("nexusCategory", 0).toInt();
  meta.repository       = metaFile.value("repository", "Nexus").toString();
  meta.converted        = metaFile.value("converted", false).toBool();
  meta.validated        = metaFile.value("validated", false).toBool();
  meta.customURL        = metaFile.value("url").toString();
  if (metaFile.contains("hasCustomURL")) {
    meta.hasCustomURL = metaFile.value("hasCustomURL").toBool();
  }

  meta.lastNexusQuery = QDateTime::fromString(
      metaFile.value("lastNexusQuery", "").toString(), Qt::ISODate);
  meta.lastNexusUpdate = QDateTime::fromString(
      metaFile.value("lastNexusUpdate", "").toString(), Qt::ISODate);
  if (metaFile.contains("nexusLastModified")) {
    meta.nexusLastModified = QDateTime::fromString(
        metaFile.value("nexusLastModified").toString(), Qt::ISODate);
  }
  meta.color   = metaFile.value("color", QColor()).value<QColor>();
  meta.tracked = metaFile.value("tracked", false).toBool();
  if (metaFile.contains("endorsed")) {
    if (metaFile.value("endorsed").canConvert<int>()) {
      using ut = std::underlying_type_t<EndorsedState>;
      switch (metaFile.value("endorsed").toInt()) {
      case static_cast<ut>(EndorsedState::ENDORSED_FALSE):
        meta.endorsed = EndorsedState::ENDORSED_FALSE;
        break;
      case static_cast<ut>(EndorsedState::ENDORSED_TRUE):
        meta.endorsed = EndorsedState::ENDORSED_TRUE;
        break;
      case static_cast<ut>(EndorsedState::ENDORSED_NEVER):
        meta.endorsed = EndorsedState::ENDORSED_NEVER;
        break;
      default:
        meta.endorsed = EndorsedState::ENDORSED_UNKNOWN;
        break;
      }
    } else {
      meta.endorsed = metaFile.value("endorsed", false).toBool()
                          ? EndorsedState::ENDORSED_TRUE
                          : EndorsedState::ENDORSED_FALSE;
    }
  }

  meta.categories = metaFile.value("category", "").toString();

  int numFiles = metaFile.beginReadArray("installedFiles");
  for (int i = 0; i < numFiles; ++i) {
    metaFile.setArrayIndex(i);
    meta.installedFileIDs.emplace_back(metaFile.value("modid").toInt(),
                                       metaFile.value("fileid").toInt());
  }
  metaFile.endArray();

  // Plugin settings:
  metaFile.beginGroup("Plugins");
  for (auto pluginName : metaFile.childGroups()) {
    metaFile.beginGroup(pluginName);
    for (auto settingKey : metaFile.childKeys()) {
      meta.pluginSettings[pluginName][settingKey] = metaFile.value(settingKey);
    }
    metaFile.endGroup();
  }
  metaFile.endGroup();

  meta.iniTweaks = readIniTweakNames(metaFile);

  return meta;
}

std::vector<QString> ModInfoRegular::readIniTweakNames(QSettings& metaFile)
{
  std::vector<QString> names;
  const int numTweaks = metaFile.beginReadArray("INI Tweaks");
  for (int i = 0; i < numTweaks; ++i) {
    metaFile.setArrayIndex(i);
    names.push_back(metaFile.value("name").toString());
  }
  metaFile.endArray();
  return names;
}

void ModInfoRegular::applyMetaData(const MetaData& meta)
{
  m_Comments                 = meta.comments;
  m_Author                   = meta.author;
  m_Uploader                 = meta.uploader;
  m_UploaderId               = meta.uploaderId;
  m_AuthorsChecked           = meta.authorsChecked;
  m_BugReports               = meta.bugReports;
  m_BugsChecked              = meta.bugsChecked;
  m_Notes                    = meta.notes;
  const QString tempGameName = meta.gameName.value_or(m_GameName);
  if (tempGameName.size())
    m_GameName = tempGameName;
  m_NexusID          = meta.nexusID;
  m_Version          = meta.version;
  m_NewestVersion    = meta.newestVersion;
  m_IgnoredVersion   = meta.ignoredVersion;
  m_InstallationFile = meta.installationFile;
  m_MergedInstallationFiles = meta.mergedInstallationFiles;
  m_NexusDescription = meta.nexusDescription;
  m_NexusFileStatus  = meta.nexusFileStatus;
  m_NexusCategory    = meta.nexusCategory;
  m_Repository       = meta.repository;
  m_Converted        = meta.converted;
  m_Validated        = meta.validated;

  // this handles changes to how the URL works after 2.2.0
  //
  // in 2.2.0, "hasCustomUrl" does not exist and "url" is only used when the mod
  // id is invalid, although it can be set at any time in the mod info dialog
  //
  // post 2.2.0, a custom url can be set on any mod, whether the mod id is
  // valid or not, so an additional flag "hasCustomURL" is required, with a
  // corresponding checkbox in the mod info dialog
  //
  // there are several cases to handle to make sure no data is lost and to
  // determine whether the user has set a custom url before:
  //
  //   1) some mods have an incorrect url set along with a valid mod id;
  //      there is apparently a bug with the fomod installer that can set the
  //      url of a mod to a value used by a _previous_ installation
  //
  //   2) it is possible to set the url even if the mod id is valid, in which
  //      case it is saved, but never used in 2.2.0
  //
  //   3) opening the mod info dialog on the nexus tab for a mod that has a
  //      valid id will force the url to be the same as what the plugin gives
  //      back
  //
  // the algorithm is as follows:
  //   always read the url from the meta file and store it so this piece of data
  //   is never lost; the problem then only becomes about whether to enable
  //   hasCustomURL
  //
  //   if hasCustomURL is present in the meta file, just read that and be
  //   done with it
  //
  //   if not, then the flag depends on the mod id and the url
  //      if the mod id is valid, the custom url is disabled; although the url
  //      could be _set_ by the user when a mod id was valid, it was never
  //      _used_, so the behaviour won't change
  //
  //      if the mod id is invalid, the url should normally be empty, unless the
  //      user specified one, in which case hasCustomURL should be true
  //        (the only case where this fails is if a mod id was valid before and
  //        the user visited the nexus tab, in which case the url was set
  //        automatically, but then the id was manually changed to 0
  //
  //        in that case, the mod id is invalid and the url is not empty, but it
  //        was never set by the user; this case is impossible to distinguish
  //        from a user manually entering a url, and so is handled as such)

  // always read the url
  m_CustomURL = meta.customURL;

  if (meta.hasCustomURL) {
    m_HasCustomURL = *meta.hasCustomURL;
  } else {
    if (m_NexusID > 0) {
      // the mod id is valid, disable the custom url
      m_HasCustomURL = false;
    } else {
      if (!m_CustomURL.isEmpty()) {
        // the mod id is invalid and the url is not empty, enable it
        m_HasCustomURL = true;
      }
    }
  }

  m_LastNexusQuery  = meta.lastNexusQuery;
  m_LastNexusUpdate = meta.lastNexusUpdate;
  m_NexusLastModified =
      meta.nexusLastModified
          ? *meta.nexusLastModified
          : QDateTime::fromString(QVariant(QDateTime::currentDateTimeUtc()).toString(),
                                  Qt::ISODate);
  m_Color = meta.color;
  m_TrackedState =
      meta.tracked ? TrackedState::TRACKED_TRUE : TrackedState::TRACKED_FALSE;
  if (meta.endorsed) {
    m_EndorsedState = *meta.endorsed;
  }

  QStringList categories = meta.categories.split(',', Qt::SkipEmptyParts);
  for (QStringList::iterator iter = categories.begin(); iter != categories.end();
       ++iter) {
    bool ok        = false;
    int categoryID = iter->toInt(&ok);
    if (categoryID < 0) {
      // ignore invalid id
      continue;
    }
    if (ok && (categoryID != 0) &&
        (CategoryFactory::instance().categoryExists(categoryID))) {
      m_Categories.insert(categoryID);
      if (iter == categories.begin()) {
        m_PrimaryCategory = categoryID;
      }
    }
  }

  // in the order of the installs, the most recent last
  m_InstalledFileIDs.assign(meta.installedFileIDs.begin(), meta.installedFileIDs.end());
  m_PluginSettings = meta.pluginSettings;

  m_MetaInfoChanged = false;
}

// A full refresh recreates every mod, which would otherwise parse every meta.ini on the
// UI thread. What a meta.ini holds is kept for as long as its write time and size stay
// the same.
struct ModInfoRegular::MetaCache
{
  struct Entry
  {
    FILETIME writeTime;
    DWORD sizeHigh;
    DWORD sizeLow;
    MetaData data;

    bool matches(const WIN32_FILE_ATTRIBUTE_DATA& attributes) const
    {
      return sizeHigh == attributes.nFileSizeHigh &&
             sizeLow == attributes.nFileSizeLow &&
             CompareFileTime(&writeTime, &attributes.ftLastWriteTime) == 0;
    }
  };

  QMutex mutex;
  std::unordered_map<QString, Entry> entries;
};

ModInfoRegular::MetaCache& ModInfoRegular::metaCache()
{
  static MetaCache cache;
  return cache;
}

void ModInfoRegular::prefetchMeta(const QStringList& modPaths, std::size_t threads)
{
  {
    QMutexLocker lock(&metaCache().mutex);
    if (!metaCache().entries.empty()) {
      // only the first refresh has them all to read
      return;
    }
  }

  MOShared::parallelMap(
      modPaths.begin(), modPaths.end(),
      [](const QString& modPath) {
        const QString metaPath = modPath + "/meta.ini";

        WIN32_FILE_ATTRIBUTE_DATA attributes;
        if (GetFileAttributesExW(metaPath.toStdWString().c_str(), GetFileExInfoStandard,
                                 &attributes)) {
          MetaData meta = readMetaData(metaPath);

          QMutexLocker lock(&metaCache().mutex);
          metaCache().entries.insert_or_assign(
              metaPath,
              MetaCache::Entry{attributes.ftLastWriteTime, attributes.nFileSizeHigh,
                               attributes.nFileSizeLow, std::move(meta)});
        }
      },
      threads);
}

void ModInfoRegular::readMeta()
{
  static const bool verify = qEnvironmentVariableIsSet("MO2_VERIFY_META_CACHE");

  const QString metaPath = m_Path + "/meta.ini";

  WIN32_FILE_ATTRIBUTE_DATA attributes;
  if (!GetFileAttributesExW(metaPath.toStdWString().c_str(), GetFileExInfoStandard,
                            &attributes)) {
    applyMetaData(readMetaData(metaPath));
    return;
  }

  MetaCache& cache = metaCache();
  QMutexLocker lock(&cache.mutex);

  const auto cached = cache.entries.find(metaPath);
  if (cached != cache.entries.end() && cached->second.matches(attributes)) {
    if (verify && !(cached->second.data == readMetaData(metaPath))) {
      log::error("meta cache: {} is stale", metaPath);
    }
    applyMetaData(cached->second.data);
    return;
  }

  MetaData meta = readMetaData(metaPath);
  applyMetaData(meta);
  cache.entries.insert_or_assign(
      metaPath, MetaCache::Entry{attributes.ftLastWriteTime, attributes.nFileSizeHigh,
                                 attributes.nFileSizeLow, std::move(meta)});
}

// Leaves the write of meta.ini to MainWindow's timer, which saves the changed mods on
// another thread every 5 s, or to the destructor. These setters run in bursts: a plugin
// setting several settings at the end of an installation, an update check over many
// mods; each write syncs the file to the disk (QSaveFile), about 10 to 30 ms here, all
// on the UI thread.
void ModInfoRegular::saveMetaSoon()
{
  m_MetaInfoChanged = true;
}

void ModInfoRegular::saveMeta()
{
  // only write meta data if the mod directory exists
  if (m_MetaInfoChanged && QFile::exists(absolutePath())) {
    QSettings metaFile(absolutePath().append("/meta.ini"), QSettings::IniFormat);
    if (metaFile.status() == QSettings::NoError) {
      std::set<int> temp = m_Categories;
      temp.erase(m_PrimaryCategory);
      metaFile.setValue("category", QString("%1").arg(m_PrimaryCategory) + "," +
                                        SetJoin(temp, ","));
      metaFile.setValue("newestVersion", m_NewestVersion.canonicalString());
      metaFile.setValue("ignoredVersion", m_IgnoredVersion.canonicalString());
      metaFile.setValue("version", m_Version.canonicalString());
      metaFile.setValue("installationFile", m_InstallationFile);
      metaFile.setValue("repository", m_Repository);
      metaFile.setValue("gameName", m_GameName);
      metaFile.setValue("modid", m_NexusID);
      metaFile.setValue("comments", m_Comments);
      if (m_AuthorsChecked.isValid()) {
        metaFile.setValue("author", m_Author);
        metaFile.setValue("uploader", m_Uploader);
        metaFile.setValue("uploaderId", m_UploaderId);
        metaFile.setValue("authorsChecked", m_AuthorsChecked.toString(Qt::ISODate));
      }
      if (m_BugsChecked.isValid()) {
        metaFile.setValue("bugReports", m_BugReports);
        metaFile.setValue("bugsChecked", m_BugsChecked.toString(Qt::ISODate));
      }
      metaFile.setValue("notes", m_Notes);
      metaFile.setValue("nexusDescription", m_NexusDescription);
      metaFile.setValue("url", m_CustomURL);
      metaFile.setValue("hasCustomURL", m_HasCustomURL);
      metaFile.setValue("nexusFileStatus", m_NexusFileStatus);
      metaFile.setValue("lastNexusQuery", m_LastNexusQuery.toString(Qt::ISODate));
      metaFile.setValue("lastNexusUpdate", m_LastNexusUpdate.toString(Qt::ISODate));
      metaFile.setValue("nexusLastModified", m_NexusLastModified.toString(Qt::ISODate));
      metaFile.setValue("nexusCategory", m_NexusCategory);
      metaFile.setValue("converted", m_Converted);
      metaFile.setValue("validated", m_Validated);
      metaFile.setValue("color", m_Color);
      if (m_EndorsedState != EndorsedState::ENDORSED_UNKNOWN) {
        metaFile.setValue(
            "endorsed",
            static_cast<std::underlying_type_t<EndorsedState>>(m_EndorsedState));
      }
      if (m_TrackedState != TrackedState::TRACKED_UNKNOWN) {
        metaFile.setValue("tracked", static_cast<std::underlying_type_t<TrackedState>>(
                                         m_TrackedState));
      }

      metaFile.remove("installedFiles");
      metaFile.beginWriteArray("installedFiles");
      int idx = 0;
      for (auto iter = m_InstalledFileIDs.begin(); iter != m_InstalledFileIDs.end();
           ++iter) {
        metaFile.setArrayIndex(idx++);
        metaFile.setValue("modid", iter->first);
        metaFile.setValue("fileid", iter->second);
      }
      metaFile.endArray();

      // Plugin settings:
      metaFile.remove("Plugins");
      metaFile.beginGroup("Plugins");
      for (const auto& [pluginName, pluginSettings] : m_PluginSettings) {
        metaFile.beginGroup(pluginName);
        for (const auto& [settingName, settingValue] : pluginSettings) {
          metaFile.setValue(settingName, settingValue);
        }
        metaFile.endGroup();
      }
      metaFile.endGroup();

      metaFile.sync();  // sync needs to be called to ensure the file is created

      if (metaFile.status() == QSettings::NoError) {
        m_MetaInfoChanged = false;
      } else {
        log::error("failed to write {}/meta.ini: error {}", absolutePath(),
                   metaFile.status());
      }
    } else {
      log::error("failed to write {}/meta.ini: error {}", absolutePath(),
                 metaFile.status());
    }
  }
}

bool ModInfoRegular::updateAvailable() const
{
  if (m_IgnoredVersion.isValid() && (m_IgnoredVersion == m_NewestVersion)) {
    return false;
  }
  if (!NexusInterface::isActiveFileStatus(m_NexusFileStatus)) {
    return true;
  }
  return m_NewestVersion.isValid() && (m_Version < m_NewestVersion);
}

bool ModInfoRegular::downgradeAvailable() const
{
  if (m_IgnoredVersion.isValid() && (m_IgnoredVersion == m_NewestVersion)) {
    return false;
  }
  return m_NewestVersion.isValid() && (m_NewestVersion < m_Version);
}

void ModInfoRegular::nxmDescriptionAvailable(QString, int, QVariant,
                                             QVariant resultData)
{
  QVariantMap result = resultData.toMap();
  setNexusDescription(result["description"].toString());

  if ((m_EndorsedState != EndorsedState::ENDORSED_NEVER) &&
      (result.contains("endorsement"))) {
    QVariantMap endorsement   = result["endorsement"].toMap();
    QString endorsementStatus = endorsement["endorse_status"].toString();
    if (endorsementStatus.compare("Endorsed", Qt::CaseInsensitive) == 00)
      setEndorsedState(EndorsedState::ENDORSED_TRUE);
    else if (endorsementStatus.compare("Abstained", Qt::CaseInsensitive) == 00)
      setEndorsedState(EndorsedState::ENDORSED_NEVER);
    else
      setEndorsedState(EndorsedState::ENDORSED_FALSE);
  }
  m_LastNexusQuery = QDateTime::currentDateTimeUtc();
  m_NexusLastModified =
      QDateTime::fromSecsSinceEpoch(result["updated_timestamp"].toInt(), Qt::UTC);
  m_MetaInfoChanged = true;
  saveMetaSoon();
  disconnect(sender(), SIGNAL(descriptionAvailable(QString, int, QVariant, QVariant)));
  emit modDetailsUpdated(true);
}

void ModInfoRegular::nxmEndorsementToggled(QString, int, QVariant, QVariant resultData)
{
  QMap results = resultData.toMap();
  if (results["status"].toString().compare("Endorsed") == 0) {
    m_EndorsedState = EndorsedState::ENDORSED_TRUE;
  } else if (results["status"].toString().compare("Abstained") == 0) {
    m_EndorsedState = EndorsedState::ENDORSED_NEVER;
  } else {
    m_EndorsedState = EndorsedState::ENDORSED_FALSE;
  }
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

void ModInfoRegular::nxmTrackingToggled(QString, int, QVariant, bool tracked)
{
  if (tracked)
    m_TrackedState = TrackedState::TRACKED_TRUE;
  else
    m_TrackedState = TrackedState::TRACKED_FALSE;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

void ModInfoRegular::nxmRequestFailed(QString, int, int, QVariant userData,
                                      int errorCode, const QString& errorMessage)
{
  QString fullMessage = errorMessage;
  if (userData.canConvert<int>() && (userData.toInt() == 1)) {
    fullMessage += "\nNexus will reject endorsements within 15 Minutes of a failed "
                   "attempt, the error message may be misleading.";
  }
  if (QApplication::activeWindow() != nullptr) {
    MessageDialog::showMessage(fullMessage, QApplication::activeWindow());
  }
  emit modDetailsUpdated(false);
}

bool ModInfoRegular::updateNXMInfo()
{
  if (needsDescriptionUpdate()) {
    m_NexusBridge.requestDescription(m_GameName, m_NexusID, QVariant());
    return true;
  }

  return false;
}

bool ModInfoRegular::needsDescriptionUpdate() const
{
  if (m_NexusID > 0) {
    QDateTime time   = QDateTime::currentDateTimeUtc();
    QDateTime target = m_LastNexusQuery.addDays(1);

    if (time >= target) {
      return true;
    }
  }

  return false;
}

void ModInfoRegular::setCategory(int categoryID, bool active)
{
  m_MetaInfoChanged = true;

  if (active) {
    m_Categories.insert(categoryID);
    if (m_PrimaryCategory == -1) {
      m_PrimaryCategory = categoryID;
    }
  } else {
    std::set<int>::iterator iter = m_Categories.find(categoryID);
    if (iter != m_Categories.end()) {
      m_Categories.erase(iter);
    }
    if (categoryID == m_PrimaryCategory) {
      if (m_Categories.size() == 0) {
        m_PrimaryCategory = -1;
      } else {
        m_PrimaryCategory = *(m_Categories.begin());
      }
    }
  }
}

bool ModInfoRegular::setName(const QString& name)
{
  if (name.contains('/') || name.contains('\\')) {
    return false;
  }

  QString newPath =
      m_Path.mid(0).replace(m_Path.length() - m_Name.length(), m_Name.length(), name);
  QDir modDir(m_Path.mid(0, m_Path.length() - m_Name.length()));

  if (m_Name.compare(name, Qt::CaseInsensitive) == 0) {
    QString tempName = name;
    tempName.append("_temp");
    while (modDir.exists(tempName)) {
      tempName.append("_");
    }
    if (!modDir.rename(m_Name, tempName)) {
      return false;
    }
    if (!modDir.rename(tempName, name)) {
      log::error(
          "rename to final name failed after successful rename to intermediate name");
      modDir.rename(tempName, m_Name);
      return false;
    }
  } else {
    if (!shellRename(modDir.absoluteFilePath(m_Name), modDir.absoluteFilePath(name))) {
      log::error("failed to rename mod {} (errorcode {})", name, ::GetLastError());
      return false;
    }
  }

  std::map<QString, unsigned int>::iterator nameIter = s_ModsByName.find(m_Name);
  if (nameIter != s_ModsByName.end()) {
    QMutexLocker locker(&s_Mutex);

    unsigned int index = nameIter->second;
    s_ModsByName.erase(nameIter);

    m_Name = name;
    m_Path = newPath;

    s_ModsByName[m_Name] = index;

    std::sort(s_Collection.begin(), s_Collection.end(), ModInfo::ByName);
    updateIndices();
  } else {  // otherwise mod isn't registered yet?
    m_Name = name;
    m_Path = newPath;
  }

  return true;
}

void ModInfoRegular::setComments(const QString& comments)
{
  m_Comments        = comments;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setNotes(const QString& notes)
{
  m_Notes           = notes;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setGameName(const QString& gameName)
{
  m_GameName        = gameName;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setNexusID(int modID)
{
  m_NexusID         = modID;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setVersion(const VersionInfo& version)
{
  m_Version         = version;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setNewestVersion(const VersionInfo& version)
{
  if (version != m_NewestVersion) {
    m_NewestVersion   = version;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setNexusDescription(const QString& description)
{
  if (qHash(description) != qHash(m_NexusDescription)) {
    m_NexusDescription = description;
    m_MetaInfoChanged  = true;
  }
}

void ModInfoRegular::setEndorsedState(EndorsedState endorsedState)
{
  if (endorsedState != m_EndorsedState) {
    m_EndorsedState   = endorsedState;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setTrackedState(TrackedState trackedState)
{
  if (trackedState != m_TrackedState) {
    m_TrackedState    = trackedState;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setInstallationFile(const QString& fileName)
{
  m_InstallationFile = fileName;
  m_MetaInfoChanged  = true;
}

void ModInfoRegular::addNexusCategory(int categoryID)
{
  m_Categories.insert(CategoryFactory::instance().resolveNexusID(categoryID));
}

void ModInfoRegular::setIsEndorsed(bool endorsed)
{
  if (m_EndorsedState != EndorsedState::ENDORSED_NEVER) {
    m_EndorsedState =
        endorsed ? EndorsedState::ENDORSED_TRUE : EndorsedState::ENDORSED_FALSE;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setNeverEndorse()
{
  m_EndorsedState   = EndorsedState::ENDORSED_NEVER;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setIsTracked(bool tracked)
{
  if (tracked != (m_TrackedState == TrackedState::TRACKED_TRUE)) {
    m_TrackedState = tracked ? TrackedState::TRACKED_TRUE : TrackedState::TRACKED_FALSE;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setColor(QColor color)
{
  m_Color           = color;
  m_MetaInfoChanged = true;
}

QColor ModInfoRegular::color() const
{
  return m_Color;
}

void ModInfoRegular::endorse(bool doEndorse)
{
  if (doEndorse != (m_EndorsedState == EndorsedState::ENDORSED_TRUE)) {
    m_NexusBridge.requestToggleEndorsement(
        m_GameName, nexusId(), m_Version.canonicalString(), doEndorse, QVariant(1));
  }
}

void ModInfoRegular::track(bool doTrack)
{
  if (doTrack != (m_TrackedState == TrackedState::TRACKED_TRUE)) {
    m_NexusBridge.requestToggleTracking(m_GameName, nexusId(), doTrack, QVariant(1));
  }
}

void ModInfoRegular::markConverted(bool converted)
{
  m_Converted       = converted;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

void ModInfoRegular::markValidated(bool validated)
{
  m_Validated       = validated;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

QString ModInfoRegular::absolutePath() const
{
  return m_Path;
}

void ModInfoRegular::ignoreUpdate(bool ignore)
{
  if (ignore) {
    m_IgnoredVersion = m_NewestVersion;
  } else {
    m_IgnoredVersion.clear();
  }
  m_MetaInfoChanged = true;
}

bool ModInfoRegular::canBeUpdated() const
{
  QDateTime now    = QDateTime::currentDateTimeUtc();
  QDateTime target = getExpires();
  if (now >= target)
    return m_NexusID > 0;
  return false;
}

QDateTime ModInfoRegular::getExpires() const
{
  return m_LastNexusUpdate.addSecs(300);
}

std::vector<ModInfo::EFlag> ModInfoRegular::getFlags() const
{
  std::vector<ModInfo::EFlag> result = ModInfoWithConflictInfo::getFlags();
  if ((m_NexusID > 0) && (endorsedState() == EndorsedState::ENDORSED_FALSE) &&
      Settings::instance().nexus().endorsementIntegration()) {
    result.push_back(ModInfo::FLAG_NOTENDORSED);
  }
  if ((m_NexusID > 0) && (trackedState() == TrackedState::TRACKED_TRUE) &&
      Settings::instance().nexus().trackedIntegration()) {
    result.push_back(ModInfo::FLAG_TRACKED);
  }
  if (!isValid() && !m_Validated) {
    result.push_back(ModInfo::FLAG_INVALID);
  }
  if (m_Notes.length() != 0) {
    result.push_back(ModInfo::FLAG_NOTES);
  }
  if (m_PluginSelected) {
    result.push_back(ModInfo::FLAG_PLUGIN_SELECTED);
  }
  if (m_IsAlternate && !m_Converted) {
    result.push_back(ModInfo::FLAG_ALTERNATE_GAME);
  }
  return result;
}

std::set<int> ModInfoRegular::doGetContents() const
{
  auto contentFeature =
      m_Core.pluginContainer().gameFeatures().gameFeature<ModDataContent>();

  if (contentFeature) {
    auto result = contentFeature->getContentsFor(fileTree());
    return std::set<int>(std::begin(result), std::end(result));
  }

  return {};
}

int ModInfoRegular::getHighlight() const
{
  if (!isValid() && !m_Validated)
    return HIGHLIGHT_INVALID;
  auto flags = getFlags();
  if (std::find(flags.begin(), flags.end(), ModInfo::FLAG_PLUGIN_SELECTED) !=
      flags.end())
    return HIGHLIGHT_PLUGIN;
  return HIGHLIGHT_NONE;
}

QString ModInfoRegular::getDescription() const
{
  if (!isValid() && !m_Validated) {
    return tr("%1 contains no esp/esm/esl and no asset (textures, meshes, interface, "
              "...) directory")
        .arg(name());
  } else {
    const std::set<int>& categories = getCategories();
    if (categories.empty()) {
      return QString();
    }

    std::wostringstream categoryString;
    categoryString << ToWString(tr("Categories: <br>"));
    CategoryFactory& categoryFactory = CategoryFactory::instance();
    for (std::set<int>::const_iterator catIter = categories.begin();
         catIter != categories.end(); ++catIter) {
      if (catIter != categories.begin()) {
        categoryString << " , ";
      }
      categoryString << "<span style=\"white-space: nowrap;\"><i>"
                     << ToWString(categoryFactory.getCategoryName(
                            categoryFactory.getCategoryIndex(*catIter)))
                     << "</font></span>";
    }

    return ToQString(categoryString.str());
  }
}

int ModInfoRegular::getNexusFileStatus() const
{
  return m_NexusFileStatus;
}

void ModInfoRegular::setNexusFileStatus(int status)
{
  m_NexusFileStatus = status;
  m_MetaInfoChanged = true;
  saveMetaSoon();
  emit modDetailsUpdated(true);
}

QString ModInfoRegular::comments() const
{
  return m_Comments;
}

QString ModInfoRegular::notes() const
{
  return m_Notes;
}

QDateTime ModInfoRegular::creationTime() const
{
  return m_CreationTime;
}

QString ModInfoRegular::getNexusDescription() const
{
  return m_NexusDescription;
}

QString ModInfoRegular::repository() const
{
  return m_Repository;
}

EndorsedState ModInfoRegular::endorsedState() const
{
  return m_EndorsedState;
}

TrackedState ModInfoRegular::trackedState() const
{
  return m_TrackedState;
}

QDateTime ModInfoRegular::getLastNexusUpdate() const
{
  return m_LastNexusUpdate;
}

void ModInfoRegular::setLastNexusUpdate(QDateTime time)
{
  m_LastNexusUpdate = time;
  m_MetaInfoChanged = true;
  saveMetaSoon();
  emit modDetailsUpdated(true);
}

QDateTime ModInfoRegular::getLastNexusQuery() const
{
  return m_LastNexusQuery;
}

void ModInfoRegular::setLastNexusQuery(QDateTime time)
{
  m_LastNexusQuery  = time;
  m_MetaInfoChanged = true;
  saveMetaSoon();
  emit modDetailsUpdated(true);
}

QDateTime ModInfoRegular::getNexusLastModified() const
{
  return m_NexusLastModified;
}

void ModInfoRegular::setNexusLastModified(QDateTime time)
{
  m_NexusLastModified = time;
  m_MetaInfoChanged   = true;
  saveMetaSoon();
  emit modDetailsUpdated(true);
}

int ModInfoRegular::getNexusCategory() const
{
  return m_NexusCategory;
}

void ModInfoRegular::setNexusCategory(int category)
{
  m_NexusCategory   = category;
  m_MetaInfoChanged = true;
  saveMetaSoon();
}

void ModInfoRegular::setCustomURL(QString const& url)
{
  m_CustomURL       = url;
  m_MetaInfoChanged = true;
}

QString ModInfoRegular::url() const
{
  return m_CustomURL;
}

void ModInfoRegular::setHasCustomURL(bool b)
{
  m_HasCustomURL    = b;
  m_MetaInfoChanged = true;
}

bool ModInfoRegular::hasCustomURL() const
{
  return m_HasCustomURL;
}

QStringList ModInfoRegular::archives(bool checkOnDisk)
{
  if (checkOnDisk) {
    QStringList result;
    QDir dir(this->absolutePath());
    QStringList bsaList = dir.entryList(QStringList({"*.bsa", "*.ba2"}));
    for (const QString& archive : bsaList) {
      result.append(this->absolutePath() + "/" + archive);
    }
    m_Archives = result;
  }
  return m_Archives;
}

void ModInfoRegular::addInstalledFile(int modId, int fileId)
{
  const auto entry = std::make_pair(modId, fileId);
  const auto existing =
      std::find(m_InstalledFileIDs.begin(), m_InstalledFileIDs.end(), entry);
  if (existing != m_InstalledFileIDs.end()) {
    m_InstalledFileIDs.erase(existing);
  }
  m_InstalledFileIDs.push_back(entry);
  m_MetaInfoChanged = true;
}

// Every launch rebuilds the profile's initweaks.ini from the tweaks of all the active
// mods. The names come from the meta.ini cache (readMeta()) while the file keeps the
// write time and size it had when read, rather than from a parse of every meta.ini.
std::vector<QString> ModInfoRegular::getIniTweaks() const
{
  static const bool verify = qEnvironmentVariableIsSet("MO2_VERIFY_META_CACHE");

  const QString metaFileName = absolutePath() + "/meta.ini";

  std::optional<std::vector<QString>> names;
  WIN32_FILE_ATTRIBUTE_DATA attributes;
  if (GetFileAttributesExW(metaFileName.toStdWString().c_str(), GetFileExInfoStandard,
                           &attributes)) {
    MetaCache& cache = metaCache();
    QMutexLocker lock(&cache.mutex);
    const auto cached = cache.entries.find(metaFileName);
    if (cached != cache.entries.end() && cached->second.matches(attributes)) {
      names = cached->second.data.iniTweaks;
    }
  }

  if (names && verify) {
    QSettings metaFile(metaFileName, QSettings::IniFormat);
    if (readIniTweakNames(metaFile) != *names) {
      log::error("meta cache: ini tweaks of {} are stale", metaFileName);
    }
  }

  if (!names) {
    QSettings metaFile(metaFileName, QSettings::IniFormat);
    names = readIniTweakNames(metaFile);
  }

  if (!names->empty()) {
    log::debug("{} active ini tweaks in {}", names->size(),
               QDir::toNativeSeparators(metaFileName));
  }

  std::vector<QString> result;
  result.reserve(names->size());
  for (const QString& name : *names) {
    result.push_back(absolutePath().append("/INI Tweaks/").append(name));
  }
  return result;
}

void ModInfoRegular::setAuthors(const QString& author, const QString& uploader,
                                int uploaderId, const QDateTime& checked)
{
  m_Author         = author;
  m_Uploader       = uploader;
  m_UploaderId     = uploaderId;
  m_AuthorsChecked = checked;
  saveMetaSoon();
}

void ModInfoRegular::setBugReports(int count, const QDateTime& checked)
{
  m_BugReports  = count;
  m_BugsChecked = checked;
  saveMetaSoon();
}

QStringList ModInfoRegular::installationFiles() const
{
  QStringList files = m_MergedInstallationFiles;
  if (!m_InstallationFile.isEmpty() &&
      !files.contains(m_InstallationFile, Qt::CaseInsensitive)) {
    files.append(m_InstallationFile);
  }
  return files;
}

std::map<QString, QVariant>
ModInfoRegular::pluginSettings(const QString& pluginName) const
{
  auto itp = m_PluginSettings.find(pluginName);
  if (itp == std::end(m_PluginSettings)) {
    return {};
  }
  return itp->second;
}

QVariant ModInfoRegular::pluginSetting(const QString& pluginName, const QString& key,
                                       const QVariant& defaultValue) const
{
  auto itp = m_PluginSettings.find(pluginName);
  if (itp == std::end(m_PluginSettings)) {
    return defaultValue;
  }

  auto its = itp->second.find(key);
  if (its == std::end(itp->second)) {
    return defaultValue;
  }

  return its->second;
}

bool ModInfoRegular::setPluginSetting(const QString& pluginName, const QString& key,
                                      const QVariant& value)
{
  m_PluginSettings[pluginName][key] = value;
  m_MetaInfoChanged                 = true;
  saveMetaSoon();
  return true;
}

std::map<QString, QVariant>
ModInfoRegular::clearPluginSettings(const QString& pluginName)
{
  auto itp = m_PluginSettings.find(pluginName);
  if (itp == std::end(m_PluginSettings)) {
    return {};
  }
  auto settings = itp->second;
  m_PluginSettings.erase(itp);
  m_MetaInfoChanged = true;
  saveMetaSoon();
  return settings;
}
