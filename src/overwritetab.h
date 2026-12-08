#ifndef MODORGANIZER_OVERWRITETAB_INCLUDED
#define MODORGANIZER_OVERWRITETAB_INCLUDED

// Tab of the right pane sorting the files of Overwrite by what wrote them: behavior
// engines (Nemesis, Pandora), generated plugins, MCM settings, script extender plugin
// settings, scripts, interface files, generated meshes and textures, logs, the rest.
// A group, or some of its files, can be moved into a new mod (enabled, at the end of
// the list, so it keeps the priority Overwrite had) or sent to the Recycle Bin.

#include <QFutureWatcher>
#include <QWidget>
#include <vector>

class OrganizerCore;
class QLabel;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

class OverwriteTab : public QWidget
{
  Q_OBJECT

public:
  struct File
  {
    QString relative;  // with forward slashes
    qint64 size = 0;
    int group   = 0;
  };

  OverwriteTab(OrganizerCore& core, QWidget* parent = nullptr);
  ~OverwriteTab();

  // the tab was selected: Overwrite is read again
  void activated();

signals:
  // the user asked to see this mod in the mod list
  void showInModList(const QString& name);

private:
  OrganizerCore& m_core;
  QTreeWidget* m_list;
  QLabel* m_summary;
  QPushButton* m_moveButton;
  QPushButton* m_deleteButton;

  std::vector<File> m_files;
  QFutureWatcher<std::vector<File>> m_scan;
  bool m_scanAgain = false;

  void refresh();
  void onScanned();
  void updateButtons();

  // the files selected: whole groups, or single files
  std::vector<const File*> selectedFiles() const;
  int selectedGroup() const;

  void moveToNewMod();
  void deleteSelected();
};

#endif  // MODORGANIZER_OVERWRITETAB_INCLUDED
