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

// Reads the count of bug reports of mods from their Nexus pages, for the Bugs column of
// the mod list. No Nexus API gives it: the count is the badge of the page's Bugs tab,
// which anyone can see. A page is loaded in a private profile of the built-in Chromium
// (the first one waits for Cloudflare's check, a few seconds), one at a time, a page
// every 2 s for the mods asked for, every 3 s for the background check, which is off by
// default (Settings > Nexus) and then reads the mods not read for a week. The counts
// are kept in each mod's meta.ini (bugReports, bugsChecked); -1 means the author turned
// bug reports off, -2 that Nexus showed no page of the mod (removed, hidden, adult
// content). After 3 pages in a row that do not come, the reading stops until the next
// start, as Nexus may be refusing them. The page is let go after a minute with nothing
// to read, and the background check looks again for mods to read every hour.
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

private:
  struct Pending
  {
    QString modName;
    QString url;
    int modId;
  };

  OrganizerCore& m_Core;
  QWebEngineProfile* m_Profile = nullptr;
  QWebEnginePage* m_Page       = nullptr;
  std::deque<Pending> m_Asked;       // read first, 2 s apart
  std::deque<Pending> m_Background;  // then these, 3 s apart
  bool m_Busy = false;
  Pending m_Current;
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
  void next();
  void poll();
  void done(const QString& result);
};

#endif  // MODORGANIZER_NEXUSBUGS_INCLUDED
