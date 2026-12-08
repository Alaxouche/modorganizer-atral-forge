#ifndef MODORGANIZER_UPDATESTAB_INCLUDED
#define MODORGANIZER_UPDATESTAB_INCLUDED

// Tab of the right pane listing the mods with a newer version on Nexus, from what MO2
// already knows (the last update check): the version installed and the newest, and
// how long ago the mod was updated on Nexus, which is at least how far behind the
// installed version is. No request is sent; "Check for Updates" in the mod list
// refreshes what it shows.

#include <QWidget>

class OrganizerCore;
class QButtonGroup;
class QLabel;
class QLineEdit;
class QTreeWidget;

class UpdatesTab : public QWidget
{
  Q_OBJECT

public:
  enum Age
  {
    AgeAll = 0,
    AgeMonth,
    AgeHalfYear
  };

  UpdatesTab(OrganizerCore& core, QWidget* parent = nullptr);

  // the tab was selected: the list is built again
  void activated();

signals:
  // the user asked to see this mod in the mod list
  void showInModList(const QString& name);

private:
  OrganizerCore& m_core;
  QButtonGroup* m_ages;
  QLineEdit* m_search;
  QTreeWidget* m_list;
  QLabel* m_note;

  void refresh();
  void applyFilter();
  void listMenu(const QPoint& pos);
  void visit(const QString& modName);
};

#endif  // MODORGANIZER_UPDATESTAB_INCLUDED
