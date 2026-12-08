#include "updatestab.h"
#include "modinfo.h"
#include "nexusinterface.h"
#include "organizercore.h"
#include <QButtonGroup>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QPushButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <limits>
#include <utility.h>

using namespace MOBase;

namespace
{

enum Column
{
  ColName = 0,
  ColInstalled,
  ColNewest,
  ColUpdated,
  ColCount
};

constexpr int SortRole = Qt::UserRole;
constexpr int DaysRole = Qt::UserRole + 1;

class UpdateItem : public QTreeWidgetItem
{
public:
  using QTreeWidgetItem::QTreeWidgetItem;

  bool operator<(const QTreeWidgetItem& other) const override
  {
    const int c = treeWidget() ? treeWidget()->sortColumn() : 0;
    if (c == ColUpdated) {
      return data(c, SortRole).toLongLong() < other.data(c, SortRole).toLongLong();
    }
    return text(c).compare(other.text(c), Qt::CaseInsensitive) < 0;
  }
};

// "3 days", "5 months", "2 years"
QString ageText(qint64 days)
{
  if (days < 0) {
    return QObject::tr("unknown");
  }
  if (days < 45) {
    return QObject::tr("%n day(s) ago", "", static_cast<int>(days));
  }
  if (days < 365) {
    return QObject::tr("%n month(s) ago", "", static_cast<int>(days / 30));
  }
  return QObject::tr("%n year(s) ago", "", static_cast<int>(days / 365));
}

}  // namespace

UpdatesTab::UpdatesTab(OrganizerCore& core, QWidget* parent)
    : QWidget(parent), m_core(core)
{
  setObjectName("updatesTab");

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(4, 4, 4, 4);
  layout->setSpacing(4);

  auto* top = new QHBoxLayout;
  m_ages    = new QButtonGroup(this);
  m_ages->setExclusive(true);
  const std::pair<int, QString> ages[] = {
      {AgeAll, tr("Every mod with a newer version on Nexus")},
      {AgeMonth, tr("Mods updated on Nexus more than a month ago")},
      {AgeHalfYear, tr("Mods updated on Nexus more than six months ago")}};
  for (const auto& [id, tip] : ages) {
    auto* b = new QPushButton;
    b->setCheckable(true);
    b->setToolTip(tip);
    m_ages->addButton(b, id);
    top->addWidget(b);
  }
  m_ages->button(AgeAll)->setChecked(true);
  top->addStretch(1);
  auto* refresh = new QPushButton(tr("Refresh"));
  refresh->setIcon(QIcon(":/MO/gui/resources/view-refresh.png"));
  top->addWidget(refresh);
  layout->addLayout(top);

  m_search = new QLineEdit;
  m_search->setPlaceholderText(tr("Filter"));
  m_search->setClearButtonEnabled(true);
  layout->addWidget(m_search);

  m_list = new QTreeWidget;
  m_list->setColumnCount(ColCount);
  m_list->setHeaderLabels({tr("Mod"), tr("Installed"), tr("Newest"), tr("Updated")});
  m_list->headerItem()->setToolTip(
      ColUpdated, tr("When the mod was last updated on Nexus: the installed version is at "
                     "least that far behind"));
  m_list->setRootIsDecorated(false);
  m_list->setUniformRowHeights(true);
  m_list->setAlternatingRowColors(true);
  m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  m_list->setContextMenuPolicy(Qt::CustomContextMenu);
  m_list->setSortingEnabled(true);
  m_list->sortByColumn(ColUpdated, Qt::AscendingOrder);
  // fixed widths: no column is measured from its rows
  auto* header = m_list->header();
  header->setStretchLastSection(false);
  header->setSectionResizeMode(QHeaderView::Interactive);
  header->setSectionResizeMode(ColName, QHeaderView::Stretch);
  const QFontMetrics fm(font());
  m_list->setColumnWidth(ColInstalled, fm.horizontalAdvance("0000.00.00") + 24);
  m_list->setColumnWidth(ColNewest, fm.horizontalAdvance("0000.00.00") + 24);
  m_list->setColumnWidth(ColUpdated, fm.horizontalAdvance("00 months ago") + 28);
  layout->addWidget(m_list, 1);

  m_note = new QLabel;
  m_note->setWordWrap(true);
  m_note->setEnabled(false);
  layout->addWidget(m_note);

  connect(m_ages, &QButtonGroup::idClicked, this, [this] {
    applyFilter();
  });
  connect(m_search, &QLineEdit::textChanged, this, [this] {
    applyFilter();
  });
  connect(refresh, &QPushButton::clicked, this, [this] {
    this->refresh();
  });
  connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
    visit(item->text(ColName));
  });
  connect(m_list, &QTreeWidget::customContextMenuRequested, this,
          [this](const QPoint& pos) {
            listMenu(pos);
          });
}

void UpdatesTab::activated()
{
  refresh();
}

void UpdatesTab::refresh()
{
  const QDateTime now = QDateTime::currentDateTime();

  m_list->setSortingEnabled(false);
  m_list->clear();

  int counts[AgeHalfYear + 1] = {};
  QDateTime lastCheck;
  for (unsigned int i = 0; i < ModInfo::getNumMods(); ++i) {
    ModInfo::Ptr mod = ModInfo::getByIndex(i);
    if (!mod || mod->isSeparator() || mod->isOverwrite() || mod->isForeign() ||
        mod->isBackup() || mod->nexusId() <= 0) {
      continue;
    }
    if (const QDateTime checked = mod->getLastNexusUpdate();
        checked.isValid() && (!lastCheck.isValid() || checked > lastCheck)) {
      lastCheck = checked;
    }
    if (!mod->updateAvailable()) {
      continue;
    }

    const QDateTime updated = mod->getNexusLastModified();
    const qint64 days       = updated.isValid() ? updated.daysTo(now) : -1;

    auto* item = new UpdateItem;
    item->setText(ColName, mod->name());
    item->setText(ColInstalled, mod->version().displayString());
    item->setText(ColNewest, mod->newestVersion().isValid()
                                 ? mod->newestVersion().displayString()
                                 : tr("newer file"));
    item->setText(ColUpdated, ageText(days));
    item->setToolTip(ColUpdated, updated.isValid()
                                     ? QLocale::system().toString(updated, QLocale::LongFormat)
                                     : QString());
    // unknown dates last when sorted from the oldest
    item->setData(ColUpdated, SortRole, updated.isValid() ? updated.toSecsSinceEpoch()
                                                          : std::numeric_limits<qint64>::max());
    item->setData(ColName, DaysRole, days);
    m_list->addTopLevelItem(item);

    ++counts[AgeAll];
    if (days > 30) {
      ++counts[AgeMonth];
    }
    if (days > 182) {
      ++counts[AgeHalfYear];
    }
  }

  const QString labels[] = {tr("All"), tr("Over a month"), tr("Over six months")};
  for (int a = AgeAll; a <= AgeHalfYear; ++a) {
    m_ages->button(a)->setText(QString("%1  %2").arg(labels[a]).arg(counts[a]));
  }

  m_note->setText(
      lastCheck.isValid()
          ? tr("From the last update check, %1. Use Check for Updates in the mod list "
               "to ask Nexus again.")
                .arg(QLocale::system().toString(lastCheck, QLocale::ShortFormat))
          : tr("No update check yet: use Check for Updates in the mod list."));

  m_list->setSortingEnabled(true);
  applyFilter();
}

void UpdatesTab::applyFilter()
{
  const int age       = m_ages->checkedId();
  const QString text  = m_search->text().trimmed();
  for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
    auto* item        = m_list->topLevelItem(i);
    const qint64 days = item->data(ColName, DaysRole).toLongLong();
    bool shown        = text.isEmpty() || item->text(ColName).contains(text, Qt::CaseInsensitive);
    if (age == AgeMonth) {
      shown = shown && days > 30;
    } else if (age == AgeHalfYear) {
      shown = shown && days > 182;
    }
    item->setHidden(!shown);
  }
}

void UpdatesTab::visit(const QString& modName)
{
  ModInfo::Ptr mod = ModInfo::getByName(modName);
  if (!mod || mod->nexusId() <= 0) {
    return;
  }
  shell::Open(QUrl(NexusInterface::instance().getModURL(mod->nexusId(), mod->gameName())));
}

void UpdatesTab::listMenu(const QPoint& pos)
{
  QStringList names;
  for (auto* item : m_list->selectedItems()) {
    names.append(item->text(ColName));
  }
  if (names.isEmpty()) {
    return;
  }

  QMenu menu(this);
  menu.addAction(tr("Visit on Nexus"), [this, names] {
    for (const QString& name : names) {
      visit(name);
    }
  });
  if (names.size() == 1) {
    menu.addAction(tr("Show in Mod List"), [this, names] {
      emit showInModList(names.first());
    });
  }
  menu.addSeparator();
  menu.addAction(tr("Ignore These Updates"), [this, names] {
    for (const QString& name : names) {
      if (ModInfo::Ptr mod = ModInfo::getByName(name)) {
        mod->ignoreUpdate(true);
      }
    }
    refresh();
  });
  menu.exec(m_list->viewport()->mapToGlobal(pos));
}
