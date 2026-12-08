#include "viewmarkingscrollbar.h"
#include "modelutils.h"
#include <QPainter>
#include <QStyle>
#include <QStyleOptionSlider>

using namespace MOShared;

ViewMarkingScrollBar::ViewMarkingScrollBar(QTreeView* view, int role)
    : QScrollBar(view), m_view(view), m_role(role)
{
  // not implemented for horizontal sliders
  Q_ASSERT(this->orientation() == Qt::Vertical);

  connect(view, &QTreeView::expanded, this, [this] {
    invalidateMarks();
  });
  connect(view, &QTreeView::collapsed, this, [this] {
    invalidateMarks();
  });
}

void ViewMarkingScrollBar::invalidateMarks()
{
  m_valid = false;
  update();
}

void ViewMarkingScrollBar::hookModel()
{
  for (auto& c : m_connections) {
    disconnect(c);
  }
  m_connections.clear();

  m_model = m_view->model();
  m_valid = false;
  if (!m_model) {
    return;
  }

  auto invalidate = [this] {
    invalidateMarks();
  };
  m_connections = {
      connect(m_model, &QAbstractItemModel::dataChanged, this, invalidate),
      connect(m_model, &QAbstractItemModel::layoutChanged, this, invalidate),
      connect(m_model, &QAbstractItemModel::modelReset, this, invalidate),
      connect(m_model, &QAbstractItemModel::rowsInserted, this, invalidate),
      connect(m_model, &QAbstractItemModel::rowsRemoved, this, invalidate),
      connect(m_model, &QAbstractItemModel::rowsMoved, this, invalidate)};
}

QColor ViewMarkingScrollBar::color(const QModelIndex& index) const
{
  auto data = index.data(m_role);
  if (data.canConvert<QColor>()) {
    return data.value<QColor>();
  }
  return QColor();
}

void ViewMarkingScrollBar::paintEvent(QPaintEvent* event)
{
  if (m_view->model() == nullptr) {
    return;
  }
  QScrollBar::paintEvent(event);

  QStyleOptionSlider styleOption;
  initStyleOption(&styleOption);

  QPainter painter(this);

  QRect handleRect = style()->subControlRect(QStyle::CC_ScrollBar, &styleOption,
                                             QStyle::SC_ScrollBarSlider, this);
  QRect innerRect  = style()->subControlRect(QStyle::CC_ScrollBar, &styleOption,
                                             QStyle::SC_ScrollBarGroove, this);

  if (m_view->model() != m_model.data()) {
    hookModel();
  }
  if (!m_valid) {
    const auto indices = visibleIndex(m_view, 0);
    m_colors.clear();
    m_colors.reserve(indices.size());
    for (const auto& index : indices) {
      m_colors.push_back(this->color(index));
    }
    m_valid = true;
  }

  painter.translate(innerRect.topLeft() + QPoint(0, 3));
  qreal scale =
      static_cast<qreal>(innerRect.height() - 3) / static_cast<qreal>(m_colors.size());

  for (int i = 0; i < static_cast<int>(m_colors.size()); ++i) {
    const QColor& color = m_colors[i];
    if (color.isValid()) {
      painter.setPen(color);
      painter.setBrush(color);
      painter.drawRect(QRect(2, i * scale - 2, handleRect.width() - 5, 3));
    }
  }
}
