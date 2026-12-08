#ifndef MODORGANIZER_MAINTABS_INCLUDED
#define MODORGANIZER_MAINTABS_INCLUDED

// Order and visibility of the tabs of the right pane (Plugins, Archives, Data, Saves,
// Downloads, SKSE Logs, and the tabs plugins add, like the Notes of MO2 Notes), chosen
// in Settings > General. A tab a plugin inserts later is placed when it arrives.

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <vector>

class QTabWidget;
class Settings;

class MainTabs : public QObject
{
  Q_OBJECT

public:
  struct Tab
  {
    QString id;
    QString caption;
    bool visible;
  };

  MainTabs(QTabWidget* tabs, Settings& settings);
  ~MainTabs();

  // the main window's, or null before it exists
  static MainTabs* instance();

  // id of a tab: the object name of its widget, else its caption
  static QString idOf(QTabWidget* tabs, int index);

  // every tab, hidden ones included, in the order of the window
  std::vector<Tab> tabs() const;

  // places and shows the tabs as the settings say
  void apply();

  // saves the given order and hidden tabs, then applies them
  void set(const std::vector<Tab>& tabs);

protected:
  bool eventFilter(QObject* o, QEvent* e) override;

private:
  QPointer<QTabWidget> m_tabs;
  Settings& m_settings;
  bool m_applying = false;
  bool m_queued   = false;

  void queueApply();
};

#endif  // MODORGANIZER_MAINTABS_INCLUDED
