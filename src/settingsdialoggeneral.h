#ifndef SETTINGSDIALOGGENERAL_H
#define SETTINGSDIALOGGENERAL_H

#include "plugincontainer.h"
#include "settings.h"
#include "settingsdialog.h"

class QCheckBox;
class QListWidget;
class QPlainTextEdit;

class GeneralSettingsTab : public SettingsTab
{
public:
  GeneralSettingsTab(Settings& settings, SettingsDialog& dialog);

  void update();

private:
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
