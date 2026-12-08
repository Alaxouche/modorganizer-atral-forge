#ifndef MODORGANIZER_SKSELOGSTAB_INCLUDED
#define MODORGANIZER_SKSELOGSTAB_INCLUDED

// Tab of the right pane for the logs of the script extender and its plugins
// (Documents\My Games\<game>\SKSE for Skyrim) and the crash logs written there.
//
// The list shows one card per log: its name, the mod its plugin comes from (or, for a
// crash log, the exception and the first module of the probable call stack), when it
// was written and how many error and warning lines it has. Scopes narrow it to the logs
// of the last game session (written since the game was last started from MO2), the logs
// with problems, or the crash logs; logs older than the last session are dimmed, as
// their plugin did not write them that time.
//
// The viewer colours problem lines, marks them on its scroll bar, steps from one to the
// next (F8, Shift+F8), finds text (Ctrl+F), and follows a log that is being written.

#include <QDateTime>
#include <QFutureWatcher>
#include <QHash>
#include <QWidget>
#include <boost/signals2.hpp>

class OrganizerCore;
class QButtonGroup;
class QLabel;
class QLineEdit;
class QListView;
class QPushButton;
class QTimer;

namespace skselogs
{
class LogModel;
class LogFilter;
class LogViewer;
}  // namespace skselogs

class SkseLogsTab : public QWidget
{
  Q_OBJECT

public:
  // the folder name of the game's script extender ("SKSE"), empty when it has none
  static QString extenderName(OrganizerCore& core);

  enum Scope
  {
    ScopeSession = 0,
    ScopeProblems,
    ScopeCrashes,
    ScopeAll
  };

  SkseLogsTab(OrganizerCore& core, const QString& extender, QWidget* parent = nullptr);
  ~SkseLogsTab();

  // the tab was selected: the list is read again
  void activated();

  // what the background pass reads from a log
  struct Counts
  {
    qint64 size = -1;
    QDateTime time;
    int errors   = 0;
    int warnings = 0;
    QString summary;  // crash logs: exception and first module of the call stack
    QString module;   // crash logs: that module, when it is not the game
  };

protected:
  void showEvent(QShowEvent* e) override;
  void hideEvent(QHideEvent* e) override;

private:
  OrganizerCore& m_core;
  QString m_extender;
  boost::signals2::scoped_connection m_launchHook;
  boost::signals2::scoped_connection m_finishHook;

  // the game exited: a report is shown once the logs are counted
  bool m_reportPending = false;

  skselogs::LogModel* m_model;
  skselogs::LogFilter* m_filter;
  QListView* m_list;
  QButtonGroup* m_scopes;
  QLineEdit* m_search;
  QPushButton* m_folderButton;
  QPushButton* m_cleanButton;
  skselogs::LogViewer* m_viewer;

  // counts of the files already read, by path
  QHash<QString, Counts> m_counts;
  QFutureWatcher<QHash<QString, Counts>> m_counting;
  bool m_countAgain = false;

  QStringList folders() const;
  QDateTime sessionStart() const;
  void refresh();
  void countFiles();
  void onCounted();
  void updateScopeCounts();
  void showCurrent();
  void listMenu(const QPoint& pos);
  QString currentPath() const;
  QString modOf(const QString& logName) const;
  bool isGameBinary(const QString& binary) const;

  // moves the logs of plugins no longer installed, not written by the last game
  // session, to the Recycle Bin, once confirmed
  void cleanUp();

  // what the logs say about the game session that just ended: crashes, freezes,
  // plugins whose log was not written this time, logs with errors
  void showSessionReport();
  void showInTab(int scope);
};

#endif  // MODORGANIZER_SKSELOGSTAB_INCLUDED
