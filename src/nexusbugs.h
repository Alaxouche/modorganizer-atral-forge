#ifndef MODORGANIZER_NEXUSBUGS_INCLUDED
#define MODORGANIZER_NEXUSBUGS_INCLUDED

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <deque>
#include <vector>

class OrganizerCore;
class QWebEnginePage;
class QWebEngineProfile;

// Reads the count of bug reports of mods on Nexus, for the Bugs column of the mod list.
// No Nexus API gives it. It is the badge of the Bugs tab of a mod page: the reports
// whose status is not closed (fixed, duplicate, not a bug, won't fix). The mod page
// shows no tabs to a visitor for an adult mod, so the count comes from the list of
// reports the Bugs tab loads (ModBugsTab, 10 a page), which anyone can read, adult
// mods too.
//
// A page of Nexus (robots.txt) is loaded once in a private profile of the built-in
// Chromium, for Cloudflare's check (about 7 s), then the lists are fetched from it, one mod at a
// time: a mod with up to 3 pages of reports takes 1 to 3 requests of about 0.15 s,
// one with more, the open statuses only (up to 8 requests). The mods asked for are
// 0.25 s apart, the background check (off by default, Settings > Nexus) 1 s apart, and
// it then reads the mods not read for a week, looking for them every hour.
//
// The counts are kept in each mod's meta.ini (bugReports, bugsChecked); -1 means the
// author turned bug reports off, -2 that Nexus has no such mod (removed, hidden). When
// Cloudflare asks again, the page is loaded again; after 3 failures in a row, the
// reading stops until the next start, as Nexus may be refusing it. The page is let go
// after a minute with nothing to read.
class NexusBugs : public QObject
{
  Q_OBJECT

public:
  explicit NexusBugs(OrganizerCore& core);
  ~NexusBugs() override;

  // reads these mods (indexes of ModInfo) first
  void check(const std::vector<unsigned int>& modIndexes);

  // with the background check on, reads the mods not read for a week
  void checkStale();

  // seconds a mod takes when asked for, for an estimate
  static double secondsPerAskedMod();

private:
  struct Pending
  {
    QString modName;
    int modId;
    int gameId;
  };

  enum class State
  {
    Idle,
    Loading,   // the page for Cloudflare
    Counting,  // the lists of a mod
  };

  OrganizerCore& m_Core;
  QWebEngineProfile* m_Profile = nullptr;
  QWebEnginePage* m_Page       = nullptr;
  bool m_Ready                 = false;  // the page passed Cloudflare's check
  std::deque<Pending> m_Asked;           // read first
  std::deque<Pending> m_Background;      // then these
  State m_State = State::Idle;
  bool m_Scheduled = false;  // next() is coming
  Pending m_Current;
  bool m_CurrentAsked = false;
  int m_Token         = 0;  // tells the answer of this count from older ones
  QElapsedTimer m_Since;
  QTimer m_Poll;
  QTimer m_Changed;
  QTimer m_Idle;     // lets the page go
  QTimer m_Recheck;  // the next background check
  int m_Failures = 0;
  bool m_Stopped = false;

  bool pendingFor(unsigned int modIndex, Pending& pending) const;
  void ensurePage();
  void releasePage();
  void schedule(int ms);
  void next();
  void startCount();
  void poll();
  void done(const QString& result);
  // counts: whether it is one of the 3 failures in a row that stop the reading
  void failed(const QString& why, bool retry, bool counts = true);
};

#endif  // MODORGANIZER_NEXUSBUGS_INCLUDED
