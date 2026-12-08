#include "skselogstab.h"
#include "organizercore.h"
#include "shared/directoryentry.h"
#include "shared/fileentry.h"
#include "shared/filesorigin.h"
#include <QApplication>
#include <QCheckBox>
#include <QDirIterator>
#include <QFile>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStringTokenizer>
#include <QSplitter>
#include <QSyntaxHighlighter>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <iplugingame.h>
#include <log.h>
#include <scriptextender.h>
#include <utility.h>

using namespace MOBase;
using namespace MOShared;

namespace
{

// what a log line reporting a problem looks like: spdlog levels ("[error]",
// "[critical]", "[warning]", "[E]", "[W]") or the words
const QRegularExpression& errorLine()
{
  static const QRegularExpression re(
      R"((?:\[(?:e|err|error|critical|fatal)\])|\b(?:error|failed|failure|fatal|exception|crash(?:ed)?)\b)",
      QRegularExpression::CaseInsensitiveOption);
  return re;
}

const QRegularExpression& warningLine()
{
  static const QRegularExpression re(R"((?:\[(?:w|warn|warning)\])|\bwarn(?:ing)?\b)",
                                     QRegularExpression::CaseInsensitiveOption);
  return re;
}

enum Column
{
  ColName = 0,
  ColErrors,
  ColWarnings,
  ColTime,
  ColMod,
  ColSize,
  ColCount
};

constexpr int PathRole  = Qt::UserRole;
constexpr int SortRole  = Qt::UserRole + 1;
constexpr qint64 MaxRead = 32ll * 1024 * 1024;
constexpr qint64 MaxShow = 2ll * 1024 * 1024;

class LogItem : public QTreeWidgetItem
{
public:
  using QTreeWidgetItem::QTreeWidgetItem;

  bool operator<(const QTreeWidgetItem& other) const override
  {
    const int c = treeWidget() ? treeWidget()->sortColumn() : 0;
    if (c == ColTime || c == ColSize || c == ColErrors || c == ColWarnings) {
      return data(c, SortRole).toLongLong() < other.data(c, SortRole).toLongLong();
    }
    return text(c).compare(other.text(c), Qt::CaseInsensitive) < 0;
  }
};

class LogHighlighter : public QSyntaxHighlighter
{
public:
  using QSyntaxHighlighter::QSyntaxHighlighter;

protected:
  void highlightBlock(const QString& text) override
  {
    if (text.isEmpty()) {
      return;
    }
    if (errorLine().match(text).hasMatch()) {
      setFormat(0, text.size(), QColor(0xe0, 0x5a, 0x5a));
    } else if (warningLine().match(text).hasMatch()) {
      setFormat(0, text.size(), QColor(0xd0, 0x9a, 0x2a));
    }
  }
};

QByteArray readTail(const QString& path, qint64 max, bool* cut)
{
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) {
    return {};
  }
  const qint64 size = f.size();
  *cut              = size > max;
  if (*cut) {
    f.seek(size - max);
  }
  QByteArray data = f.read(max);
  if (*cut) {
    // starts at a whole line
    const auto nl = data.indexOf('\n');
    if (nl >= 0) {
      data.remove(0, nl + 1);
    }
  }
  return data;
}

struct ToCount
{
  QString path;
  qint64 size;
  QDateTime time;
};

QHash<QString, SkseLogsTab::Counts> countLines(const std::vector<ToCount>& files)
{
  QHash<QString, SkseLogsTab::Counts> out;
  for (const ToCount& f : files) {
    SkseLogsTab::Counts c;
    c.size = f.size;
    c.time = f.time;
    bool cut;
    const QString text = QString::fromUtf8(readTail(f.path, MaxRead, &cut));
    for (const QStringView line : QStringTokenizer(text, u'\n')) {
      if (errorLine().matchView(line).hasMatch()) {
        ++c.errors;
      } else if (warningLine().matchView(line).hasMatch()) {
        ++c.warnings;
      }
    }
    out.insert(f.path, c);
  }
  return out;
}

QString sizeText(qint64 size)
{
  return QLocale::system().formattedDataSize(size, 1, QLocale::DataSizeTraditionalFormat);
}

}  // namespace

QString SkseLogsTab::extenderName(OrganizerCore& core)
{
  auto extender = core.gameFeatures().gameFeature<ScriptExtender>();
  if (!extender) {
    return {};
  }
  const QString first = QDir::fromNativeSeparators(extender->PluginPath())
                            .section('/', 0, 0, QString::SectionSkipEmpty);
  return first.toUpper();
}

SkseLogsTab::SkseLogsTab(OrganizerCore& core, const QString& extender, QWidget* parent)
    : QWidget(parent), m_core(core), m_extender(extender)
{
  setObjectName("skseLogsTab");

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(4, 4, 4, 4);

  // list of the logs
  auto* top = new QHBoxLayout;
  m_filter  = new QLineEdit;
  m_filter->setPlaceholderText(tr("Filter"));
  m_filter->setClearButtonEnabled(true);
  m_problemsOnly = new QCheckBox(tr("With errors only"));
  m_problemsOnly->setToolTip(tr("Show only the logs that have error lines."));
  auto* refreshBtn = new QPushButton(tr("Refresh"));
  auto* folderBtn  = new QPushButton(tr("Open Folder"));
  top->addWidget(m_filter, 1);
  top->addWidget(m_problemsOnly);
  top->addWidget(refreshBtn);
  top->addWidget(folderBtn);
  layout->addLayout(top);

  // the folder is said in the tooltip of its button
  m_folderButton = folderBtn;

  auto* splitter = new QSplitter(Qt::Vertical);
  layout->addWidget(splitter, 1);

  m_list = new QTreeWidget;
  m_list->setColumnCount(ColCount);
  m_list->setHeaderLabels(
      {tr("Log"), tr("Errors"), tr("Warnings"), tr("Modified"), tr("Mod"), tr("Size")});
  m_list->headerItem()->setToolTip(ColErrors, tr("Lines reporting an error"));
  m_list->headerItem()->setToolTip(ColWarnings, tr("Lines reporting a warning"));
  m_list->headerItem()->setToolTip(ColMod, tr("Mod the plugin of the same name comes from"));
  m_list->setRootIsDecorated(false);
  m_list->setUniformRowHeights(true);
  m_list->setAlternatingRowColors(true);
  m_list->setSortingEnabled(true);
  m_list->sortByColumn(ColTime, Qt::DescendingOrder);
  m_list->header()->setStretchLastSection(false);
  m_list->header()->setSectionResizeMode(QHeaderView::Interactive);
  m_list->header()->setSectionResizeMode(ColErrors, QHeaderView::ResizeToContents);
  m_list->header()->setSectionResizeMode(ColWarnings, QHeaderView::ResizeToContents);
  m_list->header()->setSectionResizeMode(ColTime, QHeaderView::ResizeToContents);
  m_list->header()->setSectionResizeMode(ColSize, QHeaderView::ResizeToContents);
  m_list->setColumnWidth(ColName, 220);
  m_list->setColumnWidth(ColMod, 180);
  splitter->addWidget(m_list);

  // the selected log
  auto* viewer       = new QWidget;
  auto* viewerLayout = new QVBoxLayout(viewer);
  viewerLayout->setContentsMargins(0, 0, 0, 0);
  auto* viewerTop = new QHBoxLayout;
  m_find          = new QLineEdit;
  m_find->setPlaceholderText(tr("Find (Enter: next, Shift+Enter: previous)"));
  m_find->setClearButtonEnabled(true);
  m_linesOnly = new QCheckBox(tr("Problem lines only"));
  m_linesOnly->setToolTip(tr("Show only the error and warning lines of the log."));
  auto* openBtn = new QPushButton(tr("Open in Editor"));
  m_viewLabel = new QLabel;
  viewerTop->addWidget(m_find, 1);
  viewerTop->addWidget(m_viewLabel);
  viewerTop->addWidget(m_linesOnly);
  viewerTop->addWidget(openBtn);
  viewerLayout->addLayout(viewerTop);
  m_view = new QPlainTextEdit;
  m_view->setReadOnly(true);
  m_view->setLineWrapMode(QPlainTextEdit::NoWrap);
  m_view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  new LogHighlighter(m_view->document());
  viewerLayout->addWidget(m_view, 1);
  splitter->addWidget(viewer);
  splitter->setStretchFactor(0, 1);
  splitter->setStretchFactor(1, 1);

  connect(m_filter, &QLineEdit::textChanged, this, [this] {
    applyFilter();
  });
  connect(m_problemsOnly, &QCheckBox::toggled, this, [this] {
    applyFilter();
  });
  connect(refreshBtn, &QPushButton::clicked, this, [this] {
    refresh();
  });
  connect(folderBtn, &QPushButton::clicked, this, [this] {
    openFolder();
  });
  connect(openBtn, &QPushButton::clicked, this, [this] {
    openSelected();
  });
  connect(m_list, &QTreeWidget::itemSelectionChanged, this, [this] {
    showSelected(false);
  });
  connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this] {
    openSelected();
  });
  connect(m_linesOnly, &QCheckBox::toggled, this, [this] {
    showSelected(true);
  });
  connect(m_find, &QLineEdit::returnPressed, this, [this] {
    findNext(QApplication::keyboardModifiers() & Qt::ShiftModifier);
  });
  connect(&m_counting, &QFutureWatcher<QHash<QString, Counts>>::finished, this,
          [this] {
            onCounted();
          });
}

SkseLogsTab::~SkseLogsTab()
{
  m_counting.waitForFinished();
}

QStringList SkseLogsTab::folders() const
{
  QStringList out;
  if (m_extender.isEmpty() || !m_core.managedGame()) {
    return out;
  }

  const QDir docs = m_core.managedGame()->documentsDirectory();
  out.append(docs.absoluteFilePath(m_extender));

  // some plugins build the folder from the name of the game's ini (My Games\Skyrim.INI)
  const QString misplaced =
      QDir::cleanPath(docs.absoluteFilePath("../Skyrim.INI/" + m_extender));
  if (QFileInfo(misplaced).isDir()) {
    out.append(misplaced);
  }
  return out;
}

void SkseLogsTab::activated()
{
  refresh();
}

QString SkseLogsTab::modOf(const QString& logName) const
{
  auto extender = m_core.gameFeatures().gameFeature<ScriptExtender>();
  DirectoryEntry* data = m_core.directoryStructure();
  if (!extender || data == nullptr) {
    return {};
  }

  const QString base = QFileInfo(logName).completeBaseName();
  const QString dll =
      QDir::toNativeSeparators(extender->PluginPath() + "/" + base + ".dll");
  const FileEntryPtr file = data->searchFile(dll.toStdWString());
  if (!file) {
    return {};
  }
  const FilesOrigin& origin = data->getOriginByID(file->getOrigin());
  return QString::fromStdWString(origin.getName());
}

void SkseLogsTab::refresh()
{
  const QString selected = selectedPath();
  const QStringList dirs = folders();

  m_folderButton->setToolTip(dirs.isEmpty() ? QString()
                                            : QDir::toNativeSeparators(dirs.first()));

  m_list->setSortingEnabled(false);
  m_list->clear();

  QTreeWidgetItem* toSelect = nullptr;
  for (int d = 0; d < dirs.size(); ++d) {
    const QDir dir(dirs[d]);
    QDirIterator it(dirs[d], {"*.log"}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
      it.next();
      const QFileInfo info = it.fileInfo();
      const QString path   = info.absoluteFilePath();

      QString shown = dir.relativeFilePath(path);
      if (d > 0) {
        shown = QDir(dirs[d]).dirName() + " (" + tr("misplaced") + ")/" + shown;
      }

      auto* item = new LogItem;
      item->setText(ColName, QDir::toNativeSeparators(shown));
      item->setToolTip(ColName, QDir::toNativeSeparators(path));
      item->setData(ColName, PathRole, path);
      item->setText(ColMod, modOf(info.fileName()));

      const QDateTime time = info.lastModified();
      item->setText(ColTime, time.date() == QDate::currentDate()
                                 ? QLocale::system().toString(time.time(),
                                                              QLocale::ShortFormat)
                                 : QLocale::system().toString(time, QLocale::ShortFormat));
      item->setToolTip(ColTime, QLocale::system().toString(time, QLocale::LongFormat));
      item->setData(ColTime, SortRole, time.toMSecsSinceEpoch());
      item->setData(ColTime, PathRole, time);
      item->setText(ColSize, sizeText(info.size()));
      item->setData(ColSize, SortRole, info.size());
      item->setTextAlignment(ColSize, Qt::AlignRight | Qt::AlignVCenter);
      item->setTextAlignment(ColErrors, Qt::AlignRight | Qt::AlignVCenter);
      item->setTextAlignment(ColWarnings, Qt::AlignRight | Qt::AlignVCenter);

      const auto c = m_counts.constFind(path);
      if (c != m_counts.constEnd() && c->size == info.size() && c->time == time) {
        item->setText(ColErrors, c->errors ? QString::number(c->errors) : QString());
        item->setData(ColErrors, SortRole, c->errors);
        item->setText(ColWarnings,
                      c->warnings ? QString::number(c->warnings) : QString());
        item->setData(ColWarnings, SortRole, c->warnings);
      } else {
        item->setText(ColErrors, "...");
        item->setData(ColErrors, SortRole, -1);
        item->setData(ColWarnings, SortRole, -1);
      }

      m_list->addTopLevelItem(item);
      if (path == selected) {
        toSelect = item;
      }
    }
  }

  m_list->setSortingEnabled(true);
  applyFilter();

  if (toSelect != nullptr) {
    m_list->setCurrentItem(toSelect);
    showSelected(false);
  }

  countFiles();
}

void SkseLogsTab::countFiles()
{
  if (m_counting.isRunning()) {
    m_countAgain = true;
    return;
  }

  std::vector<ToCount> files;
  for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
    const auto* item = m_list->topLevelItem(i);
    if (item->data(ColErrors, SortRole).toInt() < 0) {
      files.push_back({item->data(ColName, PathRole).toString(),
                       item->data(ColSize, SortRole).toLongLong(),
                       item->data(ColTime, PathRole).toDateTime()});
    }
  }
  if (files.empty()) {
    return;
  }

  m_counting.setFuture(QtConcurrent::run([files] {
    return countLines(files);
  }));
}

void SkseLogsTab::onCounted()
{
  const auto counted = m_counting.result();
  for (auto it = counted.begin(); it != counted.end(); ++it) {
    m_counts.insert(it.key(), it.value());
  }

  m_list->setSortingEnabled(false);
  for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
    auto* item = m_list->topLevelItem(i);
    const auto c =
        counted.constFind(item->data(ColName, PathRole).toString());
    if (c == counted.constEnd() ||
        c->size != item->data(ColSize, SortRole).toLongLong()) {
      continue;
    }
    item->setText(ColErrors, c->errors ? QString::number(c->errors) : QString());
    item->setData(ColErrors, SortRole, c->errors);
    item->setText(ColWarnings, c->warnings ? QString::number(c->warnings) : QString());
    item->setData(ColWarnings, SortRole, c->warnings);
  }
  m_list->setSortingEnabled(true);
  applyFilter();

  if (m_countAgain) {
    m_countAgain = false;
    countFiles();
  }
}

void SkseLogsTab::applyFilter()
{
  const QString text = m_filter->text().trimmed();
  const bool problems = m_problemsOnly->isChecked();

  for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
    auto* item = m_list->topLevelItem(i);
    bool shown = text.isEmpty() || item->text(ColName).contains(text, Qt::CaseInsensitive) ||
                 item->text(ColMod).contains(text, Qt::CaseInsensitive);
    if (shown && problems) {
      shown = item->data(ColErrors, SortRole).toInt() > 0;
    }
    item->setHidden(!shown);
  }
}

QString SkseLogsTab::selectedPath() const
{
  const auto* item = m_list->currentItem();
  return item ? item->data(ColName, PathRole).toString() : QString();
}

void SkseLogsTab::showSelected(bool force)
{
  const QString path = selectedPath();
  if (path.isEmpty()) {
    m_view->clear();
    m_viewLabel->clear();
    m_shownPath.clear();
    return;
  }

  const QFileInfo info(path);
  if (!force && path == m_shownPath && info.size() == m_shownSize &&
      info.lastModified() == m_shownTime) {
    return;
  }

  bool cut          = false;
  const QString all = QString::fromUtf8(readTail(path, MaxShow, &cut));

  QString shown;
  if (m_linesOnly->isChecked()) {
    int n = 0;
    QStringList lines;
    for (const QStringView line : QStringTokenizer(all, u'\n')) {
      ++n;
      if (errorLine().matchView(line).hasMatch() ||
          warningLine().matchView(line).hasMatch()) {
        lines.append(QString("%1: %2").arg(n).arg(line));
      }
    }
    shown = lines.join('\n');
  } else {
    shown = all;
  }

  const bool sameFile   = (path == m_shownPath);
  const int scroll      = m_view->verticalScrollBar()->value();
  const bool atBottom   = scroll == m_view->verticalScrollBar()->maximum();

  m_view->setPlainText(shown);
  m_shownPath = path;
  m_shownSize = info.size();
  m_shownTime = info.lastModified();

  m_viewLabel->setText(cut ? tr("%1, last %2 shown")
                                 .arg(sizeText(info.size()))
                                 .arg(sizeText(MaxShow))
                           : sizeText(info.size()));

  // the same log written to since: where it was, or its end
  if (sameFile && !atBottom) {
    m_view->verticalScrollBar()->setValue(scroll);
  } else if (sameFile) {
    m_view->verticalScrollBar()->setValue(m_view->verticalScrollBar()->maximum());
  }

  if (!m_find->text().isEmpty()) {
    m_view->moveCursor(QTextCursor::Start);
    findNext(false);
  }
}

void SkseLogsTab::findNext(bool backwards)
{
  const QString text = m_find->text();
  if (text.isEmpty()) {
    return;
  }
  QTextDocument::FindFlags flags;
  if (backwards) {
    flags |= QTextDocument::FindBackward;
  }
  if (!m_view->find(text, flags)) {
    // wraps around
    m_view->moveCursor(backwards ? QTextCursor::End : QTextCursor::Start);
    m_view->find(text, flags);
  }
}

void SkseLogsTab::openSelected()
{
  const QString path = selectedPath();
  if (!path.isEmpty()) {
    shell::Open(path);
  }
}

void SkseLogsTab::openFolder()
{
  const QStringList dirs = folders();
  if (!dirs.isEmpty() && QFileInfo(dirs.first()).isDir()) {
    shell::Explore(dirs.first());
  }
}
