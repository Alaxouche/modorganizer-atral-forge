#include "nexusbugs.h"

#include "modinfo.h"
#include "modlist.h"
#include "nexusinterface.h"
#include "organizercore.h"
#include "settings.h"

#include <QSet>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <log.h>

using namespace MOBase;

namespace
{
constexpr int askedPause      = 2000;
constexpr int backgroundPause = 3000;
constexpr int pageTimeout     = 30000;
constexpr qint64 staleDays    = 7;
constexpr int idleRelease     = 60 * 1000;
constexpr int recheckEvery    = 60 * 60 * 1000;
}  // namespace

NexusBugs::NexusBugs(OrganizerCore& core) : m_Core(core)
{
  m_Poll.setInterval(250);
  connect(&m_Poll, &QTimer::timeout, this, [this] {
    poll();
  });
  m_Changed.setSingleShot(true);
  m_Changed.setInterval(1000);
  connect(&m_Changed, &QTimer::timeout, this, [this] {
    if (m_Core.modList() != nullptr && ModInfo::getNumMods() > 0) {
      m_Core.modList()->notifyChange(0, static_cast<int>(ModInfo::getNumMods()) - 1);
    }
  });
  m_Idle.setSingleShot(true);
  m_Idle.setInterval(idleRelease);
  connect(&m_Idle, &QTimer::timeout, this, [this] {
    releasePage();
  });
  m_Recheck.setSingleShot(true);
  m_Recheck.setInterval(recheckEvery);
  connect(&m_Recheck, &QTimer::timeout, this, [this] {
    checkStale();
  });
}

NexusBugs::~NexusBugs()
{
  releasePage();
}

void NexusBugs::releasePage()
{
  // the page before its profile
  delete m_Page;
  m_Page = nullptr;
  delete m_Profile;
  m_Profile = nullptr;
}

bool NexusBugs::pendingFor(unsigned int modIndex, Pending& pending) const
{
  if (modIndex >= ModInfo::getNumMods()) {
    return false;
  }
  const ModInfo::Ptr mod = ModInfo::getByIndex(modIndex);
  if (mod->nexusId() <= 0 || mod->isSeparator() || mod->isForeign() ||
      mod->isOverwrite() || mod->isBackup()) {
    return false;
  }
  const QString url = NexusInterface::instance().getModURL(mod->nexusId(), mod->gameName());
  if (!url.startsWith("https://www.nexusmods.com/")) {
    return false;
  }
  pending = {mod->name(), url, mod->nexusId()};
  return true;
}

void NexusBugs::check(const std::vector<unsigned int>& modIndexes)
{
  QSet<QString> queued;
  for (const Pending& p : m_Asked) {
    queued.insert(p.modName);
  }
  for (const unsigned int index : modIndexes) {
    Pending pending;
    if (pendingFor(index, pending) && !queued.contains(pending.modName)) {
      queued.insert(pending.modName);
      m_Asked.push_back(std::move(pending));
    }
  }
  if (m_Stopped && !m_Asked.empty()) {
    // asked for by the user: try again
    m_Stopped  = false;
    m_Failures = 0;
  }
  if (!m_Busy) {
    next();
  }
}

void NexusBugs::checkStale()
{
  if (!m_Core.settings().nexus().bugChecks()) {
    return;
  }
  QSet<QString> queued;
  for (const Pending& p : m_Background) {
    queued.insert(p.modName);
  }
  const QDateTime now = QDateTime::currentDateTimeUtc();
  size_t added        = 0;
  for (unsigned int i = 0; i < ModInfo::getNumMods(); ++i) {
    const ModInfo::Ptr mod  = ModInfo::getByIndex(i);
    const QDateTime checked = mod->bugsChecked();
    if (checked.isValid() && checked.daysTo(now) < staleDays) {
      continue;
    }
    Pending pending;
    if (pendingFor(i, pending) && !queued.contains(pending.modName)) {
      queued.insert(pending.modName);
      m_Background.push_back(std::move(pending));
      ++added;
    }
  }
  if (added > 0) {
    log::info("reading the bug reports of {} mods on Nexus, a page every {} s", added,
              backgroundPause / 1000);
  }
  if (!m_Busy) {
    next();
  }
}

void NexusBugs::ensurePage()
{
  if (m_Page != nullptr) {
    return;
  }
  // a private profile: no cookie or cache of it is written, and the user's Nexus login
  // in the integrated browser is not used
  m_Profile = new QWebEngineProfile();
  m_Page    = new QWebEnginePage(m_Profile);
  m_Page->setAudioMuted(true);
}

void NexusBugs::next()
{
  if (m_Stopped) {
    m_Busy = false;
    return;
  }
  // the background ones only while the setting is on
  if (!m_Core.settings().nexus().bugChecks()) {
    m_Background.clear();
  }
  if (m_Asked.empty() && m_Background.empty()) {
    m_Busy = false;
    m_Idle.start();
    if (m_Core.settings().nexus().bugChecks()) {
      m_Recheck.start();
    }
    return;
  }
  m_Busy = true;
  m_Idle.stop();
  if (!m_Asked.empty()) {
    m_Current = std::move(m_Asked.front());
    m_Asked.pop_front();
  } else {
    m_Current = std::move(m_Background.front());
    m_Background.pop_front();
  }
  ensurePage();
  m_Since.start();
  m_Page->load(QUrl(m_Current.url));
  m_Poll.start();
}

void NexusBugs::poll()
{
  if (m_Since.elapsed() > pageTimeout) {
    done(QString());
    return;
  }
  // the badge of the Bugs tab once this mod's page is there: its count, "-" when the
  // page has no Bugs tab, "none" for a page without the tabs of a mod (hidden, removed)
  const QString script =
      QString("(() => { if (!location.pathname.endsWith('/mods/%1')) return 'wait';"
              " if (document.readyState === 'loading') return 'wait';"
              " if (document.title.startsWith('Just a moment')) return 'wait';"
              " if (!document.querySelector('#mod-page-tab-description'))"
              "   return document.readyState === 'complete' ? 'none' : 'wait';"
              " const a = document.querySelector('#mod-page-tab-bugs .alert');"
              " if (a) return a.textContent.replace(/[^0-9]/g, '') || '0';"
              " return document.querySelector('#mod-page-tab-bugs') ? '0' : '-'; })()")
          .arg(m_Current.modId);
  const QString asked = m_Current.modName;
  m_Page->runJavaScript(script, [this, asked](const QVariant& v) {
    // an answer for a page already done is dropped
    if (!m_Poll.isActive() || asked != m_Current.modName) {
      return;
    }
    const QString result = v.toString();
    if (result != "wait") {
      done(result);
    }
  });
}

void NexusBugs::done(const QString& result)
{
  m_Poll.stop();
  // the pause before the next page: the one of the page that comes
  const bool background = m_Asked.empty();

  if (result.isEmpty()) {
    log::warn("could not read the bug reports of '{}' on Nexus, the page did not come",
              m_Current.modName);
    if (++m_Failures >= 3) {
      log::warn("Nexus pages did not come 3 times in a row, the bug reports are not read "
                "any more until MO2 starts again");
      m_Stopped = true;
      m_Asked.clear();
      m_Background.clear();
    }
  } else {
    m_Failures              = 0;
    const unsigned int index = ModInfo::getIndex(m_Current.modName);
    if (index != UINT_MAX) {
      const ModInfo::Ptr mod = ModInfo::getByIndex(index);
      if (mod->nexusId() == m_Current.modId) {
        // "none": a page without the tabs of a mod (removed, hidden, adult content
        // without a login), kept too so that it is read again only a week later
        const int count = result == "-" ? -1 : result == "none" ? -2 : result.toInt();
        mod->setBugReports(count, QDateTime::currentDateTimeUtc());
        m_Changed.start();
      }
    }
  }

  QTimer::singleShot(background ? backgroundPause : askedPause, this, [this] {
    next();
  });
}
