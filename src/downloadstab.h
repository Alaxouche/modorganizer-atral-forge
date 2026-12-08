#ifndef MODORGANIZER_DOWNLOADTAB_INCLUDED
#define MODORGANIZER_DOWNLOADTAB_INCLUDED

#include <filterwidget.h>

namespace Ui
{
class MainWindow;
}
class OrganizerCore;
class DownloadListView;
class QComboBox;
class QLabel;
class QSortFilterProxyModel;
class QTimer;
class ModListView;

class DownloadsTab : public QObject
{
  Q_OBJECT;

public:
  DownloadsTab(OrganizerCore& core, Ui::MainWindow* ui);

  void update();

private:
  struct DownloadsTabUi
  {
    QPushButton* refresh;
    DownloadListView* list;
    QCheckBox* showHidden;
    QLineEdit* filter;
    ModListView* modList;
  };

  OrganizerCore& m_core;
  DownloadsTabUi ui;
  MOBase::FilterWidget m_filter;

  // the status shown (all, not installed, installed, uninstalled, unfinished),
  // between the list and the filter of the text
  QSortFilterProxyModel* m_statusProxy = nullptr;
  QComboBox* m_status                  = nullptr;

  // how many downloads, their size, how many are not installed
  QLabel* m_summary     = nullptr;
  QTimer* m_summaryTimer = nullptr;

  void updateSummary();
  void installDownloads(const QStringList& fileNames);
  void showInModList(int index);

  void refresh();
  void resumeDownload(int downloadIndex);

  // the downloads marked installed that nothing installed comes from any more
  // (unuseddownloads.h), marked uninstalled once confirmed
  void markUnusedDownloads();
};

#endif  // MODORGANIZER_DOWNLOADTAB_INCLUDED
