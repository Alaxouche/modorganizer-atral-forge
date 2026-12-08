#ifndef VIEWMARKINGSCROLLBAR_H
#define VIEWMARKINGSCROLLBAR_H

#include <QPointer>
#include <QScrollBar>
#include <QTreeView>
#include <vector>

class ViewMarkingScrollBar : public QScrollBar
{
public:
  ViewMarkingScrollBar(QTreeView* view, int role);

  // the colors of the marks are computed again at the next paint; called on any
  // change of the model or of the expanded rows, and by views whose marks depend on
  // more than the model (the overwrite markers of the mod list)
  //
  void invalidateMarks();

protected:
  void paintEvent(QPaintEvent* event) override;

  // retrieve the color of the marker for the given index
  //
  virtual QColor color(const QModelIndex& index) const;

private:
  QTreeView* m_view;
  int m_role;

  // the color of each visible row, computed once instead of at each paint (a scroll
  // step paints the bar: 3,600 rows of the mod list each time)
  std::vector<QColor> m_colors;
  bool m_valid = false;
  QPointer<QAbstractItemModel> m_model;
  std::vector<QMetaObject::Connection> m_connections;

  void hookModel();
};

#endif  // VIEWMARKINGSCROLLBAR_H
