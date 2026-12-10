#ifndef MODLISTVERSIONDELEGATE_H
#define MODLISTVERSIONDELEGATE_H

#include <QIcon>
#include <QStyledItemDelegate>

class ModListView;
class Settings;

class ModListVersionDelegate : public QItemDelegate
{
public:
  ModListVersionDelegate(ModListView* view, Settings& settings);

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override;

private:
  ModListView* m_view;
  Settings& m_settings;

  // loaded once instead of for every painted row (from
  // ModOrganizer2/modorganizer#2417)
  QIcon m_upgradeIcon;
  QIcon m_downgradeIcon;
};

#endif
