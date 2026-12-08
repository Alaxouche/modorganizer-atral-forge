#include "nexusbugs.h"

#include "modinfo.h"
#include "modlist.h"
#include "nexusinterface.h"
#include "organizercore.h"
#include "settings.h"

#include <QSet>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <iplugingame.h>
#include <log.h>

using namespace MOBase;

namespace
{
constexpr int askedPause      = 250;
constexpr int backgroundPause = 1000;
constexpr int failurePause    = 2000;
constexpr int loadTimeout     = 45000;
constexpr int countTimeout    = 60000;
constexpr qint64 staleDays    = 7;
constexpr int idleRelease     = 60 * 1000;
constexpr int recheckEvery    = 60 * 60 * 1000;

// the lightest page of Nexus that passes Cloudflare's check for the site: about half the
// time of a mod page
const char* const warmUpUrl = "https://www.nexusmods.com/robots.txt";

// once the page of Nexus is there, past Cloudflare's check
const QString readyScript =
    "(() => location.href.startsWith('https://www.nexusmods.com/') &&"
    " document.readyState === 'complete' &&"
    " !document.title.startsWith('Just a moment') ? 'ok' : null)()";

// counts the open reports of a mod from the lists of its Bugs tab and puts the answer in
// window.__mo2bugs: the count, "-" when bug reports are off, "none" when Nexus has no
// such mod, "challenge" when Cloudflare asks again, "error: ..." otherwise
const QString countScript = QString::fromUtf8(R"js(
window.__mo2bugs = null;
(async () => {
  const game = %GAME%, mod = %MOD%;
  const closed = ['fixed', 'duplicate', 'not a bug', "won't fix"];
  const get = async (status, page) => {
    let url = '/Core/Libs/Common/Widgets/ModBugsTab?game_id=' + game + '&id=' + mod;
    if (status !== null) url += '&status=' + status;
    if (page > 1) url += '&page=' + page;
    const r = await fetch(url, {credentials: 'include',
                                headers: {'X-Requested-With': 'XMLHttpRequest'}});
    const text = await r.text();
    if (r.status === 403 || r.status === 429 || text.includes('<title>Just a moment')) {
      throw 'challenge';
    }
    if (!r.ok) throw 'error: HTTP ' + r.status;
    const doc = new DOMParser().parseFromString(text, 'text/html');
    const pages = Math.max(1, ...[...text.matchAll(/\{id: '(\d+)'/g)].map(m => +m[1]));
    const size = +((text.match(/page_size\\?":(\d+)/) || [])[1] || 10);
    const statuses = [...doc.querySelectorAll('td.table-bug-status')]
                         .map(e => e.textContent.trim().toLowerCase());
    return {text, pages, size, statuses, table: !!doc.querySelector('table.forum-bugs')};
  };
  const open = list => list.filter(s => !closed.some(c => s.startsWith(c))).length;
  const first = await get(null, 1);
  if (!first.table) {
    if (/Bug reporting (?:is )?(?:disabled|private)/i.test(first.text)) return '-';
    if (first.text.includes('not allowed') || first.text.includes('Mod not found')) {
      return 'none';
    }
    if (first.text.includes('No issues reported')) return '0';
    return 'error: ' + first.text.replace(/<script[\s\S]*?<\/script>/g, ' ')
                                 .replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ')
                                 .trim().slice(0, 120);
  }
  if (first.pages <= 3) {
    let count = open(first.statuses);
    for (let p = 2; p <= first.pages; ++p) count += open((await get(null, p)).statuses);
    return String(count);
  }
  // many reports: those of each open status (new, known, being looked at, need more
  // info), from the count of pages and the last one
  let count = 0;
  for (const status of [0, 1, 2, 7]) {
    const a = await get(status, 1);
    if (!a.table || a.statuses.length === 0) continue;
    count += a.pages === 1 ? a.statuses.length
                           : (a.pages - 1) * a.size + (await get(status, a.pages)).statuses.length;
  }
  return String(count);
})().then(r => window.__mo2bugs = {t: %TOKEN%, r: r},
          e => window.__mo2bugs = {t: %TOKEN%, r: e === 'challenge' ? e : 'error: ' + e});
)js");

const QString answerScript =
    "(() => { const a = window.__mo2bugs; return a && a.t === %1 ? a.r : null; })()";
}  // namespace

NexusBugs::NexusBugs(OrganizerCore& core) : m_Core(core)
{
  m_Poll.setInterval(100);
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
    if (m_State == State::Idle && !m_Scheduled) {
      releasePage();
    }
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

double NexusBugs::secondsPerAskedMod()
{
  // a request or two and the pause
  return 0.2 + askedPause / 1000.0;
}

void NexusBugs::releasePage()
{
  m_Poll.stop();
  m_Ready = false;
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
  const IPluginGame* game = m_Core.getGame(mod->gameName());
  if (game == nullptr || game->nexusGameID() <= 0) {
    return false;
  }
  pending = {mod->name(), mod->nexusId(), game->nexusGameID()};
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
  if (m_State == State::Idle && !m_Scheduled) {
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
    // a mod Nexus did not have is read again a day later: the first version of the
    // column took adult mods, whose page shows no tabs to a visitor, for such mods
    const qint64 days = mod->bugReports() == -2 ? 1 : staleDays;
    if (checked.isValid() && checked.daysTo(now) < days) {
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
    log::info("reading the bug reports of {} mods on Nexus, a mod every {} s", added,
              backgroundPause / 1000.0);
  }
  if (m_State == State::Idle && !m_Scheduled) {
    next();
  }
}

void NexusBugs::ensurePage()
{
  if (m_Page != nullptr) {
    return;
  }
  // a private profile: no cookie or cache of it is written, and the user's Nexus login
  // in the integrated browser is not used. Images stay on: Cloudflare's check does not
  // pass without them.
  m_Profile = new QWebEngineProfile();
  m_Page    = new QWebEnginePage(m_Profile);
  m_Page->setAudioMuted(true);
}

void NexusBugs::schedule(int ms)
{
  m_Scheduled = true;
  QTimer::singleShot(ms, this, [this] {
    m_Scheduled = false;
    next();
  });
}

void NexusBugs::next()
{
  if (m_State != State::Idle || m_Stopped) {
    return;
  }
  // the background ones only while the setting is on
  if (!m_Core.settings().nexus().bugChecks()) {
    m_Background.clear();
  }
  if (m_Asked.empty() && m_Background.empty()) {
    m_Idle.start();
    if (m_Core.settings().nexus().bugChecks()) {
      m_Recheck.start();
    }
    return;
  }
  m_Idle.stop();
  m_CurrentAsked = !m_Asked.empty();
  auto& queue    = m_CurrentAsked ? m_Asked : m_Background;
  m_Current      = std::move(queue.front());
  queue.pop_front();

  if (m_Ready) {
    startCount();
    return;
  }
  ensurePage();
  m_State = State::Loading;
  m_Since.start();
  m_Page->load(QUrl(warmUpUrl));
  m_Poll.start();
}

void NexusBugs::startCount()
{
  m_State = State::Counting;
  ++m_Token;
  QString script = countScript;
  script.replace("%GAME%", QString::number(m_Current.gameId))
      .replace("%MOD%", QString::number(m_Current.modId))
      .replace("%TOKEN%", QString::number(m_Token));
  m_Page->runJavaScript(script);
  m_Since.start();
  m_Poll.start();
}

void NexusBugs::poll()
{
  if (m_Page == nullptr) {
    m_Poll.stop();
    return;
  }
  if (m_State == State::Loading) {
    if (m_Since.elapsed() > loadTimeout) {
      failed("the page of Nexus did not load", true);
      return;
    }
    m_Page->runJavaScript(readyScript, [this](const QVariant& v) {
      if (m_State == State::Loading && v.toString() == "ok") {
        m_Ready = true;
        startCount();
      }
    });
  } else if (m_State == State::Counting) {
    if (m_Since.elapsed() > countTimeout) {
      failed("Nexus did not answer", true);
      return;
    }
    const int token = m_Token;
    m_Page->runJavaScript(answerScript.arg(token), [this, token](const QVariant& v) {
      // an answer for a count already done is dropped
      if (m_State != State::Counting || token != m_Token || v.isNull()) {
        return;
      }
      done(v.toString());
    });
  } else {
    m_Poll.stop();
  }
}

void NexusBugs::done(const QString& result)
{
  if (result == "challenge") {
    failed("Cloudflare asked to check the browser again", true);
    return;
  }
  if (result.startsWith("error")) {
    // a page of this mod Nexus answered with something unknown: the next mod
    failed(result, false, false);
    return;
  }
  m_Poll.stop();
  m_State    = State::Idle;
  m_Failures = 0;

  const unsigned int index = ModInfo::getIndex(m_Current.modName);
  if (index != UINT_MAX) {
    const ModInfo::Ptr mod = ModInfo::getByIndex(index);
    if (mod->nexusId() == m_Current.modId) {
      // "none" is kept too, so that it is read again only a week later
      const int count = result == "-" ? -1 : result == "none" ? -2 : result.toInt();
      mod->setBugReports(count, QDateTime::currentDateTimeUtc());
      m_Changed.start();
    }
  }
  schedule(m_Asked.empty() ? backgroundPause : askedPause);
}

void NexusBugs::failed(const QString& why, bool retry, bool counts)
{
  m_Poll.stop();
  m_State = State::Idle;
  log::warn("could not read the bug reports of '{}' on Nexus: {}", m_Current.modName,
            why);
  if (counts && ++m_Failures >= 3) {
    log::warn("reading bug reports on Nexus failed 3 times in a row, it stops until MO2 "
              "starts again");
    m_Stopped = true;
    m_Asked.clear();
    m_Background.clear();
    releasePage();
    return;
  }
  if (retry) {
    // the page again, and this mod
    m_Ready = false;
    (m_CurrentAsked ? m_Asked : m_Background).push_front(m_Current);
  }
  schedule(failurePause);
}
