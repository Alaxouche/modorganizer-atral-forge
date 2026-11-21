#include "nexusauthors.h"

#include "modinfo.h"
#include "modlist.h"
#include "nexusinterface.h"
#include "organizercore.h"
#include "settings.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <log.h>
#include <map>

using namespace MOBase;

namespace
{
// what Nexus takes in one query
constexpr int batchSize = 80;

// a mod Nexus gave nothing for is asked again after this long
constexpr qint64 retryAfterDays = 30;

const char* authorsQuery = "query($ids:[CompositeDomainWithIdInput!]!,$count:Int){"
                    " legacyModsByDomain(ids:$ids, count:$count){"
                    " nodes{ modId game{ domainName } author uploader{ name memberId } }"
                    " } }";
}  // namespace

NexusAuthors::NexusAuthors(OrganizerCore& core) : m_Core(core)
{
  m_Changed.setSingleShot(true);
  m_Changed.setInterval(500);
  connect(&m_Changed, &QTimer::timeout, this, [this] {
    if (m_Core.modList() != nullptr) {
      m_Core.modList()->notifyChange(0, static_cast<int>(ModInfo::getNumMods()) - 1);
    }
  });
}

bool NexusAuthors::isWanted(unsigned int modIndex, bool force, Pending& pending) const
{
  if (modIndex >= ModInfo::getNumMods()) {
    return false;
  }
  const ModInfo::Ptr mod = ModInfo::getByIndex(modIndex);
  if (mod->nexusId() <= 0 || mod->isSeparator() || mod->isForeign() ||
      mod->isOverwrite() || mod->isBackup()) {
    return false;
  }
  if (!force) {
    const QDateTime checked = mod->authorsChecked();
    if (checked.isValid() &&
        (!mod->author().isEmpty() || !mod->uploader().isEmpty() ||
         checked.daysTo(QDateTime::currentDateTimeUtc()) < retryAfterDays)) {
      return false;
    }
  }

  // "https://www.nexusmods.com/<domain>"
  const QString gameUrl = NexusInterface::instance().getGameURL(mod->gameName());
  const QString domain  = gameUrl.section('/', -1).toLower();
  if (domain.isEmpty() || !gameUrl.startsWith("https://www.nexusmods.com/")) {
    return false;
  }

  pending = {mod->name(), domain, mod->nexusId()};
  return true;
}

void NexusAuthors::queryMissing()
{
  std::vector<unsigned int> all;
  all.reserve(ModInfo::getNumMods());
  for (unsigned int i = 0; i < ModInfo::getNumMods(); ++i) {
    all.push_back(i);
  }
  query(all, false);
}

void NexusAuthors::query(const std::vector<unsigned int>& modIndexes, bool force)
{
  if (!m_Core.settings().nexus().authorQueries()) {
    return;
  }

  QSet<QString> queued;
  for (const Pending& p : m_Queue) {
    queued.insert(p.modName);
  }
  for (const Pending& p : m_InFlight) {
    queued.insert(p.modName);
  }

  size_t added = 0;
  for (const unsigned int index : modIndexes) {
    Pending pending;
    if (isWanted(index, force, pending) && !queued.contains(pending.modName)) {
      queued.insert(pending.modName);
      m_Queue.push_back(std::move(pending));
      ++added;
    }
  }

  if (added > 0) {
    log::info("asking Nexus for the authors of {} mods", added);
  }
  if (m_InFlight.empty()) {
    sendNext();
  }
}

void NexusAuthors::sendNext()
{
  if (m_Queue.empty()) {
    return;
  }

  QJsonArray ids;
  m_InFlight.clear();
  while (!m_Queue.empty() && static_cast<int>(m_InFlight.size()) < batchSize) {
    Pending p = std::move(m_Queue.front());
    m_Queue.pop_front();
    ids.append(QJsonObject{{"gameDomain", p.domain}, {"modId", p.modId}});
    m_InFlight.push_back(std::move(p));
  }

  const QJsonObject body{
      {"query", QString::fromLatin1(authorsQuery)},
      {"variables", QJsonObject{{"ids", ids}, {"count", batchSize}}}};

  QNetworkRequest request(QUrl("https://api.nexusmods.com/v2/graphql"));
  request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  request.setHeader(QNetworkRequest::UserAgentHeader, "ModOrganizer2/2.5.2");
  request.setTransferTimeout(30000);

  QNetworkReply* reply =
      m_Network.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
  connect(reply, &QNetworkReply::finished, this, [this, reply] {
    onReply(reply);
  });
}

void NexusAuthors::onReply(QNetworkReply* reply)
{
  reply->deleteLater();

  if (reply->error() != QNetworkReply::NoError) {
    // left unanswered: asked again at the next start
    log::warn("Nexus did not answer the authors query: {}", reply->errorString());
    m_InFlight.clear();
    m_Queue.clear();
    return;
  }

  const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
  const QJsonObject root  = doc.object();
  const QJsonValue nodes  = root["data"]["legacyModsByDomain"]["nodes"];
  if (!nodes.isArray()) {
    log::warn("unexpected answer to the authors query: {}",
              QString::fromUtf8(doc.toJson(QJsonDocument::Compact)).left(300));
    m_InFlight.clear();
    m_Queue.clear();
    return;
  }

  struct Answer
  {
    QString author;
    QString uploader;
    int uploaderId;
  };
  std::map<std::pair<QString, int>, Answer> answers;
  for (const QJsonValue& node : nodes.toArray()) {
    const QJsonObject o = node.toObject();
    answers[{o["game"]["domainName"].toString().toLower(), o["modId"].toInt()}] = {
        o["author"].toString(), o["uploader"]["name"].toString(),
        o["uploader"]["memberId"].toInt()};
  }

  // the mods Nexus did not return (hidden, removed) are marked asked, without authors
  const QDateTime now = QDateTime::currentDateTimeUtc();
  for (const Pending& p : m_InFlight) {
    const unsigned int index = ModInfo::getIndex(p.modName);
    if (index == UINT_MAX) {
      continue;
    }
    const ModInfo::Ptr mod = ModInfo::getByIndex(index);
    if (mod->nexusId() != p.modId) {
      continue;
    }
    const auto found = answers.find({p.domain, p.modId});
    if (found != answers.end()) {
      mod->setAuthors(found->second.author, found->second.uploader,
                      found->second.uploaderId, now);
    } else {
      mod->setAuthors({}, {}, 0, now);
    }
  }
  m_InFlight.clear();
  m_Changed.start();

  if (!m_Queue.empty()) {
    QTimer::singleShot(300, this, [this] {
      if (m_InFlight.empty()) {
        sendNext();
      }
    });
  }
}
