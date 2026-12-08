#ifndef SETTINGSDIALOGGENERAL_H
#define SETTINGSDIALOGGENERAL_H

#include "plugincontainer.h"
#include "settings.h"
#include "settingsdialog.h"

class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;

class GeneralSettingsTab : public SettingsTab
{
public:
  GeneralSettingsTab(Settings& settings, SettingsDialog& dialog);

  void update();

  // gives every window, and those opened later, the icon of the settings (the icon of
  // the exe when there is none or it cannot be read)
  static void applyWindowIcon(const Settings& settings);

private:
  // icon of the windows: the file chosen, copied into the instance folder on Ok; empty
  // with m_iconChanged for the icon of the exe
  QLabel* m_iconPreview = nullptr;
  QLabel* m_iconName    = nullptr;
  QString m_iconSource;
  bool m_iconChanged = false;

  void addIconGroup();
  void showIcon(const QString& path);
  void saveIcon();

  // tabs of the right pane (maintabs.h), null without a main window
  QListWidget* m_tabsList = nullptr;

  // files no game reads (pointlessfiles.h)
  QCheckBox* m_skipPointless      = nullptr;
  QCheckBox* m_ignorePointless    = nullptr;
  QPlainTextEdit* m_pointlessList = nullptr;

  void addTabsGroup();
  void addPointlessGroup();
  void saveTabs();
  void savePointless();

  void addLanguages();
  void selectLanguage();

  void resetDialogs();

  void onEditCategories();
  void onResetDialogs();
};

#endif  // SETTINGSDIALOGGENERAL_H
