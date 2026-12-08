#include "maintabs.h"
#include "settings.h"
#include <QEvent>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <algorithm>

namespace
{
MainTabs* g_instance = nullptr;
}

MainTabs::MainTabs(QTabWidget* tabs, Settings& settings)
    : QObject(tabs), m_tabs(tabs), m_settings(settings)
{
  g_instance = this;

  // a tab inserted by a plugin puts its widget in the stack: it is placed and hidden
  // as the settings say once it is in the tab bar
  if (auto* stack = tabs->findChild<QStackedWidget*>(QString(),
                                                     Qt::FindDirectChildrenOnly)) {
    stack->installEventFilter(this);
  }
}

MainTabs::~MainTabs()
{
  if (g_instance == this) {
    g_instance = nullptr;
  }
}

MainTabs* MainTabs::instance()
{
  return g_instance;
}

QString MainTabs::idOf(QTabWidget* tabs, int index)
{
  const QWidget* w = tabs->widget(index);
  if (w != nullptr && !w->objectName().isEmpty()) {
    return w->objectName();
  }
  QString caption = tabs->tabText(index);
  caption.remove('&');
  return "tab:" + caption;
}

std::vector<MainTabs::Tab> MainTabs::tabs() const
{
  std::vector<Tab> out;
  if (!m_tabs) {
    return out;
  }
  for (int i = 0; i < m_tabs->count(); ++i) {
    QString caption = m_tabs->tabText(i);
    caption.remove('&');
    out.push_back({idOf(m_tabs, i), caption, m_tabs->isTabVisible(i)});
  }
  return out;
}

bool MainTabs::eventFilter(QObject* o, QEvent* e)
{
  if (e->type() == QEvent::ChildAdded && !m_applying) {
    queueApply();
  }
  return QObject::eventFilter(o, e);
}

void MainTabs::queueApply()
{
  if (m_queued) {
    return;
  }
  m_queued = true;
  QTimer::singleShot(0, this, [this] {
    m_queued = false;
    apply();
  });
}

void MainTabs::apply()
{
  if (!m_tabs) {
    return;
  }

  m_applying = true;

  const QStringList order  = m_settings.interface().mainTabsOrder();
  const QStringList hidden = m_settings.interface().mainTabsHidden();
  QWidget* current         = m_tabs->currentWidget();

  // the tabs named in the order come first, in that order; the others (a plugin tab
  // never seen before) keep their place after them
  int next = 0;
  for (const QString& id : order) {
    for (int i = next; i < m_tabs->count(); ++i) {
      if (idOf(m_tabs, i) == id) {
        if (i != next) {
          m_tabs->tabBar()->moveTab(i, next);
        }
        ++next;
        break;
      }
    }
  }

  int firstVisible = -1;
  for (int i = 0; i < m_tabs->count(); ++i) {
    const bool visible = !hidden.contains(idOf(m_tabs, i));
    m_tabs->setTabVisible(i, visible);
    if (visible && firstVisible < 0) {
      firstVisible = i;
    }
  }

  // never all of them hidden
  if (firstVisible < 0 && m_tabs->count() > 0) {
    firstVisible = 0;
    m_tabs->setTabVisible(0, true);
  }

  const int currentIndex = m_tabs->indexOf(current);
  if (currentIndex < 0 || !m_tabs->isTabVisible(currentIndex)) {
    if (firstVisible >= 0) {
      m_tabs->setCurrentIndex(firstVisible);
    }
  } else if (m_tabs->currentIndex() != currentIndex) {
    m_tabs->setCurrentIndex(currentIndex);
  }

  m_applying = false;
}

void MainTabs::set(const std::vector<Tab>& tabs)
{
  QStringList order, hidden;
  for (const Tab& t : tabs) {
    order.append(t.id);
    if (!t.visible) {
      hidden.append(t.id);
    }
  }

  // ids of tabs not there now (a plugin disabled for a while) keep their place
  QStringList saved = m_settings.interface().mainTabsOrder();
  for (const QString& id : saved) {
    if (!order.contains(id)) {
      order.append(id);
    }
  }
  for (const QString& id : m_settings.interface().mainTabsHidden()) {
    if (!hidden.contains(id) && !std::any_of(tabs.begin(), tabs.end(), [&](auto&& t) {
          return t.id == id;
        })) {
      hidden.append(id);
    }
  }

  m_settings.interface().setMainTabsOrder(order);
  m_settings.interface().setMainTabsHidden(hidden);
  apply();
}
