#ifndef MODORGANIZER_SKSELOGSTAB_INCLUDED
#define MODORGANIZER_SKSELOGSTAB_INCLUDED

// Tab of the right pane listing the logs of the script extender and its plugins
// (Documents\My Games\<game>\SKSE for Skyrim): when each was written, the mod its
// plugin comes from, how many error and warning lines it has, and the log itself.

#include <QDateTime>
#include <QFutureWatcher>
#include <QHash>
#include <QWidget>

class OrganizerCore;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

class SkseLogsTab : public QWidget
{
  Q_OBJECT

public:
  // the folder name of the game's script extender ("SKSE"), empty when it has none
  static QString extenderName(OrganizerCore& core);

  SkseLogsTab(OrganizerCore& core, const QString& extender, QWidget* parent = nullptr);
  ~SkseLogsTab();

  // the tab was selected: the list is read again
  void activated();

  struct Counts
  {
    qint64 size = -1;
    QDateTime time;
    int errors   = 0;
    int warnings = 0;
  };

private:
  OrganizerCore& m_core;
  QString m_extender;

  QLineEdit* m_filter;
  QCheckBox* m_problemsOnly;
  QPushButton* m_folderButton;
  QTreeWidget* m_list;
  QLineEdit* m_find;
  QCheckBox* m_linesOnly;
  QPlainTextEdit* m_view;
  QLabel* m_viewLabel;

  // counts of the files already read, by path
  QHash<QString, Counts> m_counts;
  QFutureWatcher<QHash<QString, Counts>> m_counting;
  bool m_countAgain = false;

  QString m_shownPath;
  qint64 m_shownSize = -1;
  QDateTime m_shownTime;

  QStringList folders() const;
  void refresh();
  void countFiles();
  void onCounted();
  void applyFilter();
  void showSelected(bool force);
  void findNext(bool backwards);
  void openSelected();
  void openFolder();
  QString selectedPath() const;
  QString modOf(const QString& logName) const;
};

#endif  // MODORGANIZER_SKSELOGSTAB_INCLUDED
