#include "skselogstab.h"
#include "organizercore.h"
#include "settings.h"
#include "shared/directoryentry.h"
#include "shared/fileentry.h"
#include "shared/filesorigin.h"
#include <QAbstractListModel>
#include <QActionGroup>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QTabWidget>
#include <QTextBrowser>
#include <QClipboard>
#include <QDirIterator>
#include <QFile>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QShortcut>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStringTokenizer>
#include <QStyleOptionSlider>
#include <QStyledItemDelegate>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <iplugingame.h>
#include <log.h>
#include <scriptextender.h>
#include <utility.h>

using namespace MOBase;
using namespace MOShared;

namespace skselogs
{
namespace
{

  constexpr qint64 MaxRead = 32ll * 1024 * 1024;
  constexpr qint64 MaxShow = 2ll * 1024 * 1024;

  enum Severity
  {
    None = 0,
    Warning,
    Error
  };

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

  Severity severity(QStringView line)
  {
    if (line.isEmpty()) {
      return None;
    }
    if (errorLine().matchView(line).hasMatch()) {
      return Error;
    }
    if (warningLine().matchView(line).hasMatch()) {
      return Warning;
    }
    return None;
  }

  bool isCrashLog(const QString& relativePath)
  {
    // Crash Logger's crash-<time>.log and freezedump-<time>.log, other loggers' crash
    // logs in a crash log folder (not CrashLogger.log, the logger's own log)
    const QFileInfo info(relativePath);
    const QString name = info.fileName();
    return name.startsWith("crash-", Qt::CaseInsensitive) ||
           name.startsWith("crash_", Qt::CaseInsensitive) ||
           name.startsWith("freezedump", Qt::CaseInsensitive) ||
           info.path().contains("crash", Qt::CaseInsensitive);
  }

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

  // "ACCESS_VIOLATION in SomePlugin.dll" from a crash log: the exception, and the first
  // module of the probable call stack that is not the game itself (Crash Logger's
  // format; other loggers give at least the exception)
  QString crashSummary(const QString& text, const QString& gameBinary, QString* module)
  {
    static const QRegularExpression exception(R"(EXCEPTION_([A-Z_]+))");
    static const QRegularExpression moduleRe(R"(([\w\-. ]+\.(?:dll|exe))\+)",
                                           QRegularExpression::CaseInsensitiveOption);

    QString what;
    if (const auto m = exception.match(text); m.hasMatch()) {
      what = m.captured(1);
    }

    QString where;
    const qsizetype stack = text.indexOf("PROBABLE CALL STACK", 0, Qt::CaseInsensitive);
    if (stack >= 0) {
      const QString part = text.mid(stack, 8192);
      QString game;
      for (const auto& m : moduleRe.globalMatch(part)) {
        const QString name = m.captured(1).trimmed();
        if (name.compare(gameBinary, Qt::CaseInsensitive) == 0) {
          if (game.isEmpty()) {
            game = name;
          }
          continue;
        }
        where = name;
        break;
      }
      if (where.isEmpty()) {
        where = game;
      }
    }

    if (!where.isEmpty() && where.compare(gameBinary, Qt::CaseInsensitive) != 0) {
      *module = where;
    }
    if (what.isEmpty() && where.isEmpty()) {
      return {};
    }
    if (where.isEmpty()) {
      return what;
    }
    return what.isEmpty() ? QObject::tr("in %1").arg(where)
                          : QObject::tr("%1 in %2").arg(what, where);
  }

  struct ToCount
  {
    QString path;
    qint64 size;
    QDateTime time;
    bool crash;
  };

  QHash<QString, SkseLogsTab::Counts> countLines(const std::vector<ToCount>& files,
                                                 const QString& gameBinary)
  {
    QHash<QString, SkseLogsTab::Counts> out;
    for (const ToCount& f : files) {
      SkseLogsTab::Counts c;
      c.size = f.size;
      c.time = f.time;
      if (f.crash) {
        // the start of a crash log says what happened
        QFile file(f.path);
        if (file.open(QIODevice::ReadOnly)) {
          c.summary = crashSummary(QString::fromUtf8(file.read(256 * 1024)), gameBinary,
                                   &c.module);
        }
      } else {
        bool cut;
        const QString text = QString::fromUtf8(readTail(f.path, MaxRead, &cut));
        for (const QStringView line : QStringTokenizer(text, u'\n')) {
          switch (severity(line)) {
          case Error:
            ++c.errors;
            break;
          case Warning:
            ++c.warnings;
            break;
          default:
            break;
          }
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

  QString timeText(const QDateTime& time)
  {
    const QDate day = time.date();
    const QDate today = QDate::currentDate();
    const QString hour = QLocale::system().toString(time.time(), QLocale::ShortFormat);
    if (day == today) {
      return hour;
    }
    if (day == today.addDays(-1)) {
      return QObject::tr("yesterday %1").arg(hour);
    }
    return QLocale::system().toString(time, QLocale::ShortFormat);
  }

  bool isDark(const QPalette& p)
  {
    return p.color(QPalette::Base).lightness() < 128;
  }

  QColor errorColor(const QPalette& p)
  {
    return isDark(p) ? QColor(0xff, 0x6b, 0x6b) : QColor(0xc6, 0x28, 0x28);
  }

  QColor warningColor(const QPalette& p)
  {
    return isDark(p) ? QColor(0xf0, 0xb4, 0x29) : QColor(0xa8, 0x62, 0x00);
  }

  QColor crashColor(const QPalette& p)
  {
    return isDark(p) ? QColor(0xc7, 0x92, 0xea) : QColor(0x8e, 0x24, 0xaa);
  }

  QColor blend(const QColor& a, const QColor& b, double t)
  {
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t,
                            a.greenF() + (b.greenF() - a.greenF()) * t,
                            a.blueF() + (b.blueF() - a.blueF()) * t);
  }

}  // namespace

struct Entry
{
  QString path;
  QString shown;
  QString mod;
  qint64 size = 0;
  QDateTime time;
  bool crash   = false;
  QString module;  // crash logs: the module of the call stack, whose mod is `mod`
  bool counted = false;
  int errors   = 0;
  int warnings = 0;
  QString summary;
};

constexpr int PathRole = Qt::UserRole;

class LogModel : public QAbstractListModel
{
public:
  using QAbstractListModel::QAbstractListModel;

  void reset(std::vector<Entry> entries, const QDateTime& session)
  {
    beginResetModel();
    m_entries = std::move(entries);
    m_session = session;
    endResetModel();
  }

  // the counts of every entry changed: one signal for all the rows
  void countsChanged()
  {
    if (!m_entries.empty()) {
      emit dataChanged(index(0), index(static_cast<int>(m_entries.size()) - 1));
    }
  }

  std::vector<Entry>& entries() { return m_entries; }
  const Entry& entry(int row) const { return m_entries[row]; }
  const QDateTime& session() const { return m_session; }

  // written before the last game session: its plugin did not write it that time
  bool stale(const Entry& e) const { return m_session.isValid() && e.time < m_session; }

  int rowCount(const QModelIndex& parent = {}) const override
  {
    return parent.isValid() ? 0 : static_cast<int>(m_entries.size());
  }

  QVariant data(const QModelIndex& index, int role) const override
  {
    if (!index.isValid() || index.row() >= rowCount()) {
      return {};
    }
    const Entry& e = m_entries[index.row()];
    switch (role) {
    case Qt::DisplayRole:
      return e.shown;
    case PathRole:
      return e.path;
    case Qt::ToolTipRole: {
      QStringList lines{QDir::toNativeSeparators(e.path)};
      if (!e.mod.isEmpty()) {
        lines << QObject::tr("Mod: %1").arg(e.mod);
      }
      lines << QObject::tr("Written: %1")
                   .arg(QLocale::system().toString(e.time, QLocale::LongFormat));
      lines << QObject::tr("Size: %1").arg(sizeText(e.size));
      if (e.crash) {
        if (!e.summary.isEmpty()) {
          lines << QObject::tr("Crash: %1").arg(e.summary);
        }
      } else if (e.counted) {
        lines << QObject::tr("%n error line(s)", "", e.errors);
        lines << QObject::tr("%n warning line(s)", "", e.warnings);
      }
      if (stale(e)) {
        lines << QObject::tr("Not written since the game was last started from MO2.");
      }
      return lines.join('\n');
    }
    default:
      return {};
    }
  }

private:
  std::vector<Entry> m_entries;
  QDateTime m_session;
};

class LogFilter : public QSortFilterProxyModel
{
public:
  enum Sort
  {
    SortNewest = 0,
    SortProblems,
    SortName
  };

  LogFilter(LogModel* model, QObject* parent)
      : QSortFilterProxyModel(parent), m_model(model)
  {
    setSourceModel(model);
    setDynamicSortFilter(false);
  }

  void setScope(int scope)
  {
    m_scope = scope;
    invalidate();
  }

  void setText(const QString& text)
  {
    m_text = text.trimmed();
    invalidate();
  }

  void setSortMode(int mode)
  {
    m_sort = mode;
    invalidate();
    sort(0);
  }

  int sortMode() const { return m_sort; }

  bool accepts(const Entry& e, int scope) const
  {
    switch (scope) {
    case SkseLogsTab::ScopeSession:
      return !m_model->stale(e);
    case SkseLogsTab::ScopeProblems:
      return !e.crash && e.errors > 0;
    case SkseLogsTab::ScopeCrashes:
      return e.crash;
    default:
      return true;
    }
  }

  void refilter() { invalidate(); }

protected:
  bool filterAcceptsRow(int row, const QModelIndex&) const override
  {
    const Entry& e = m_model->entry(row);
    if (!m_text.isEmpty() && !e.shown.contains(m_text, Qt::CaseInsensitive) &&
        !e.mod.contains(m_text, Qt::CaseInsensitive) &&
        !e.summary.contains(m_text, Qt::CaseInsensitive)) {
      return false;
    }
    return accepts(e, m_scope);
  }

  // the list is shown in ascending order: "less" means "above"
  bool lessThan(const QModelIndex& left, const QModelIndex& right) const override
  {
    const Entry& a = m_model->entry(left.row());
    const Entry& b = m_model->entry(right.row());
    switch (m_sort) {
    case SortProblems:
      if (a.errors != b.errors) {
        return a.errors > b.errors;
      }
      if (a.warnings != b.warnings) {
        return a.warnings > b.warnings;
      }
      return a.time > b.time;
    case SortName:
      return a.shown.compare(b.shown, Qt::CaseInsensitive) < 0;
    default:
      return a.time > b.time;
    }
  }

private:
  LogModel* m_model;
  int m_scope = SkseLogsTab::ScopeSession;
  int m_sort  = SortNewest;
  QString m_text;
};

// two lines per log: name and time, then the mod (or what a crash was) and the counts
class LogDelegate : public QStyledItemDelegate
{
public:
  LogDelegate(LogModel* model, LogFilter* filter, QObject* parent)
      : QStyledItemDelegate(parent), m_model(model), m_filter(filter)
  {}

  QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex&) const override
  {
    const QFontMetrics fm(option.font);
    return QSize(200, fm.height() * 2 + 14);
  }

  void paint(QPainter* p, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override
  {
    QStyleOptionViewItem o = option;
    initStyleOption(&o, index);
    const QWidget* w = o.widget;
    QStyle* style    = w ? w->style() : QApplication::style();

    // selection and hover backgrounds from the theme, without the text
    o.text.clear();
    o.icon = {};
    style->drawControl(QStyle::CE_ItemViewItem, &o, p, w);

    const Entry& e = m_model->entry(m_filter->mapToSource(index).row());
    const QPalette& pal = option.palette;
    const bool selected = option.state & QStyle::State_Selected;
    const QColor text   = pal.color(selected ? QPalette::HighlightedText : QPalette::Text);
    const QColor muted  = blend(text, pal.color(selected ? QPalette::Highlight : QPalette::Base), 0.45);

    p->save();
    if (m_model->stale(e) && !selected) {
      p->setOpacity(0.55);
    }

    const QRect r = option.rect.adjusted(10, 5, -8, -5);

    // the left edge says how bad it is
    QColor edge;
    if (e.crash) {
      edge = crashColor(pal);
    } else if (e.errors > 0) {
      edge = errorColor(pal);
    } else if (e.warnings > 0) {
      edge = warningColor(pal);
    }
    if (edge.isValid()) {
      p->fillRect(QRect(option.rect.left() + 2, option.rect.top() + 4, 3,
                        option.rect.height() - 8),
                  edge);
    }

    QFont bold = option.font;
    bold.setBold(true);
    const QFontMetrics fm(option.font);
    const QFontMetrics bfm(bold);
    const int lineH = fm.height();
    const QRect line1(r.left(), r.top(), r.width(), lineH);
    const QRect line2(r.left(), r.top() + lineH + 2, r.width(), lineH);

    // first line: name, time on the right
    const QString time = timeText(e.time);
    const int timeW    = fm.horizontalAdvance(time);
    p->setFont(option.font);
    p->setPen(muted);
    p->drawText(line1, Qt::AlignRight | Qt::AlignVCenter, time);
    p->setFont(bold);
    p->setPen(text);
    p->drawText(line1.adjusted(0, 0, -timeW - 12, 0), Qt::AlignLeft | Qt::AlignVCenter,
                bfm.elidedText(e.shown, Qt::ElideMiddle, line1.width() - timeW - 12));

    // second line: pills on the right, then the mod or the crash
    p->setFont(option.font);
    int right = line2.right();
    auto pill = [&](const QString& label, const QColor& color) {
      const int pw = fm.horizontalAdvance(label) + 12;
      const QRect pr(right - pw, line2.top(), pw, lineH);
      QPainterPath path;
      path.addRoundedRect(pr, lineH / 2.0, lineH / 2.0);
      QColor fill = color;
      fill.setAlphaF(selected ? 0.35 : 0.18);
      p->setRenderHint(QPainter::Antialiasing, true);
      p->fillPath(path, fill);
      p->setPen(selected ? text : color);
      p->drawText(pr, Qt::AlignCenter, label);
      right -= pw + 4;
    };

    if (e.crash) {
      const bool freeze = QFileInfo(e.path).fileName().startsWith("freezedump", Qt::CaseInsensitive);
      pill(freeze ? QObject::tr("freeze") : QObject::tr("crash"), crashColor(pal));
    } else if (!e.counted) {
      pill(QStringLiteral("..."), muted);
    } else {
      if (e.warnings > 0) {
        pill(QObject::tr("%1 warn").arg(e.warnings), warningColor(pal));
      }
      if (e.errors > 0) {
        pill(QObject::tr("%1 err").arg(e.errors), errorColor(pal));
      }
    }

    QString second = e.crash ? e.summary : e.mod;
    if (e.crash && !e.mod.isEmpty()) {
      second += (QStringLiteral("  ") + QChar(0x00B7) + QStringLiteral("  ")) + e.mod;
    }
    if (second.isEmpty()) {
      second = e.crash ? QObject::tr("crash log") : QObject::tr("no mod provides this plugin");
    }
    p->setPen(muted);
    const QRect secondRect(line2.left(), line2.top(), right - line2.left() - 4, lineH);
    p->drawText(secondRect, Qt::AlignLeft | Qt::AlignVCenter,
                fm.elidedText(second, Qt::ElideRight, secondRect.width()));

    p->restore();
  }

private:
  LogModel* m_model;
  LogFilter* m_filter;
};

class LogHighlighter : public QSyntaxHighlighter
{
public:
  LogHighlighter(QTextDocument* doc, const QPalette& pal) : QSyntaxHighlighter(doc)
  {
    setPalette(pal);
  }

  void setPalette(const QPalette& pal)
  {
    m_error = errorColor(pal);
    m_warning = warningColor(pal);
    rehighlight();
  }

protected:
  void highlightBlock(const QString& text) override
  {
    const Severity s = severity(text);
    if (s == None) {
      return;
    }
    QTextCharFormat f;
    const QColor c = s == Error ? m_error : m_warning;
    f.setForeground(c);
    QColor back = c;
    back.setAlphaF(0.12);
    f.setBackground(back);
    setFormat(0, text.size(), f);
  }

private:
  QColor m_error;
  QColor m_warning;
};

// a scroll bar with a tick where each problem line is
class MarkScrollBar : public QScrollBar
{
public:
  using QScrollBar::QScrollBar;

  void setMarks(std::vector<std::pair<double, QColor>> marks)
  {
    m_marks = std::move(marks);
    update();
  }

protected:
  void paintEvent(QPaintEvent* e) override
  {
    QScrollBar::paintEvent(e);
    if (m_marks.empty()) {
      return;
    }
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove =
        style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarGroove, this);
    if (groove.height() <= 0) {
      return;
    }
    QPainter p(this);
    int lastY = -10;
    for (const auto& [pos, color] : m_marks) {
      const int y = groove.top() + static_cast<int>(pos * (groove.height() - 2));
      if (y - lastY < 2) {
        continue;
      }
      p.fillRect(QRect(groove.left() + 2, y, groove.width() - 4, 2), color);
      lastY = y;
    }
  }

private:
  std::vector<std::pair<double, QColor>> m_marks;
};

class LogViewer : public QWidget
{
public:
  explicit LogViewer(QWidget* parent) : QWidget(parent)
  {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    // title, then the tools: plain buttons, drawn by the theme like the rest of MO2
    m_title = new QLabel;
    m_title->setTextFormat(Qt::RichText);
    m_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(m_title);

    auto* head = new QHBoxLayout;
    auto button = [&](const QString& text, const QString& tip, bool checkable) {
      auto* b = new QPushButton(text);
      b->setToolTip(tip);
      b->setCheckable(checkable);
      head->addWidget(b);
      return b;
    };
    m_prev = button(tr("Previous"), tr("Previous problem line (Shift+F8)"), false);
    m_prev->setIcon(style()->standardIcon(QStyle::SP_ArrowUp));
    m_next = button(tr("Next"), tr("Next problem line (F8)"), false);
    m_next->setIcon(style()->standardIcon(QStyle::SP_ArrowDown));
    m_problemsOnly = button(tr("Problems Only"), tr("Show only the error and warning lines"), true);
    m_wrap         = button(tr("Wrap"), tr("Wrap long lines"), true);
    m_follow       = button(tr("Follow"),
                            tr("Read the log again while it is being written and stay at its end"),
                            true);
    m_follow->setChecked(true);
    head->addStretch(1);
    auto* open = button(tr("Open in Editor"), tr("Open the log in the default editor"), false);
    layout->addLayout(head);

    m_text = new QPlainTextEdit;
    m_text->setReadOnly(true);
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_bar = new MarkScrollBar(Qt::Vertical, m_text);
    m_text->setVerticalScrollBar(m_bar);
    m_highlighter = new LogHighlighter(m_text->document(), m_text->palette());
    layout->addWidget(m_text, 1);

    // find bar, shown by Ctrl+F
    m_findBar      = new QWidget;
    auto* find     = new QHBoxLayout(m_findBar);
    find->setContentsMargins(0, 0, 0, 0);
    m_find = new QLineEdit;
    m_find->setPlaceholderText(tr("Find in the log (Enter: next, Shift+Enter: previous)"));
    m_find->setClearButtonEnabled(true);
    m_found = new QLabel;
    auto* close = new QToolButton;
    close->setAutoRaise(true);
    close->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton));
    close->setToolTip(tr("Close (Esc)"));
    find->addWidget(m_find, 1);
    find->addWidget(m_found);
    find->addWidget(close);
    m_findBar->hide();
    layout->addWidget(m_findBar);
    m_find->installEventFilter(this);

    m_poll = new QTimer(this);
    m_poll->setInterval(1500);

    connect(m_prev, &QPushButton::clicked, this, [this] {
      step(true);
    });
    connect(m_next, &QPushButton::clicked, this, [this] {
      step(false);
    });
    connect(m_problemsOnly, &QPushButton::toggled, this, [this] {
      load(m_path, true);
    });
    connect(m_wrap, &QPushButton::toggled, this, [this](bool on) {
      m_text->setLineWrapMode(on ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    });
    connect(m_follow, &QPushButton::toggled, this, [this] {
      updatePolling();
    });
    connect(open, &QPushButton::clicked, this, [this] {
      if (!m_path.isEmpty()) {
        shell::Open(m_path);
      }
    });
    connect(close, &QToolButton::clicked, this, [this] {
      hideFind();
    });
    connect(m_find, &QLineEdit::textChanged, this, [this] {
      countFound();
    });
    connect(m_find, &QLineEdit::returnPressed, this, [this] {
      findNext(QApplication::keyboardModifiers() & Qt::ShiftModifier);
    });
    connect(m_poll, &QTimer::timeout, this, [this] {
      const QFileInfo info(m_path);
      if (info.size() != m_size || info.lastModified() != m_time) {
        load(m_path, true);
      }
    });

    auto shortcut = [this](const QKeySequence& key, auto&& f) {
      auto* s = new QShortcut(key, this);
      s->setContext(Qt::WidgetWithChildrenShortcut);
      connect(s, &QShortcut::activated, this, f);
    };
    shortcut(QKeySequence::Find, [this] {
      m_findBar->show();
      m_find->setFocus();
      m_find->selectAll();
    });
    shortcut(QKeySequence(Qt::Key_F8), [this] {
      step(false);
    });
    shortcut(QKeySequence(Qt::SHIFT | Qt::Key_F8), [this] {
      step(true);
    });

    showTitle({}, {});
  }

  // the tab is shown or hidden: a followed log is only read again while it is shown
  void setActive(bool active)
  {
    m_active = active;
    updatePolling();
  }

  void setTitle(const QString& name, const QString& details)
  {
    showTitle(name, details);
  }

  const QString& path() const { return m_path; }

  // problem lines of the log shown, for the clipboard
  QString problemLines() const
  {
    QStringList out;
    const QTextDocument* doc = m_text->document();
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
      if (severity(b.text()) != None) {
        out.append(b.text());
      }
    }
    return out.join('\n');
  }

  void load(const QString& path, bool force)
  {
    if (path.isEmpty()) {
      m_text->clear();
      m_bar->setMarks({});
      m_path.clear();
      m_problems.clear();
      showTitle({}, {});
      updatePolling();
      return;
    }

    const QFileInfo info(path);
    if (!force && path == m_path && info.size() == m_size &&
        info.lastModified() == m_time) {
      return;
    }

    bool cut    = false;
    QString all = QString::fromUtf8(readTail(path, MaxShow, &cut));
    all.remove(u'\r');

    // problem lines, by line number
    std::vector<std::pair<int, Severity>> found;
    QString shown;
    int lines = 0;
    if (m_problemsOnly->isChecked()) {
      QStringList kept;
      int n = 0;
      for (const QStringView line : QStringTokenizer(all, u'\n')) {
        ++n;
        if (const Severity s = severity(line); s != None) {
          found.emplace_back(static_cast<int>(kept.size()), s);
          kept.append(QString("%1: %2").arg(n, 6).arg(line));
        }
      }
      shown = kept.join('\n');
      lines = static_cast<int>(kept.size());
    } else {
      for (const QStringView line : QStringTokenizer(all, u'\n')) {
        if (const Severity s = severity(line); s != None) {
          found.emplace_back(lines, s);
        }
        ++lines;
      }
      shown = std::move(all);
    }

    const bool sameFile = (path == m_path);
    const int scroll    = m_bar->value();
    const bool atEnd    = scroll >= m_bar->maximum() - 2;

    m_text->setPlainText(shown);
    m_path = path;
    m_size = info.size();
    m_time = info.lastModified();
    m_cut  = cut;

    m_problems.clear();
    std::vector<std::pair<double, QColor>> marks;
    const QPalette pal = m_text->palette();
    for (const auto& [line, s] : found) {
      m_problems.push_back(line);
      marks.emplace_back(lines > 1 ? double(line) / double(lines - 1) : 0.0,
                         s == Error ? errorColor(pal) : warningColor(pal));
    }
    m_bar->setMarks(std::move(marks));
    m_prev->setEnabled(!m_problems.empty());
    m_next->setEnabled(!m_problems.empty());

    // the same log written to since: where it was, or its end when following it
    if (sameFile && !(atEnd && m_follow->isChecked())) {
      m_bar->setValue(scroll);
    } else if (sameFile || m_follow->isChecked()) {
      m_bar->setValue(m_bar->maximum());
    }

    countFound();
    updatePolling();
  }

  // the theme changed
  void paletteChanged() { m_highlighter->setPalette(m_text->palette()); }

protected:
  bool eventFilter(QObject* o, QEvent* e) override
  {
    if (o == m_find && e->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
      hideFind();
      return true;
    }
    return QWidget::eventFilter(o, e);
  }

  void changeEvent(QEvent* e) override
  {
    if (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange) {
      paletteChanged();
    }
    QWidget::changeEvent(e);
  }

private:
  QLabel* m_title;
  QPushButton* m_prev;
  QPushButton* m_next;
  QPushButton* m_problemsOnly;
  QPushButton* m_wrap;
  QPushButton* m_follow;
  QPlainTextEdit* m_text;
  MarkScrollBar* m_bar;
  LogHighlighter* m_highlighter;
  QWidget* m_findBar;
  QLineEdit* m_find;
  QLabel* m_found;
  QTimer* m_poll;

  QString m_path;
  qint64 m_size = -1;
  QDateTime m_time;
  bool m_cut    = false;
  bool m_active = false;
  std::vector<int> m_problems;  // block numbers of the problem lines

  void showTitle(const QString& name, const QString& details)
  {
    if (name.isEmpty()) {
      m_title->setText(tr("<i>Select a log</i>"));
      return;
    }
    QString text = QString("<b>%1</b>").arg(name.toHtmlEscaped());
    if (!details.isEmpty()) {
      text += QString("&nbsp;&nbsp;<span style='opacity:0.7'>%1</span>")
                  .arg(details.toHtmlEscaped());
    }
    m_title->setText(text);
  }

  void updatePolling()
  {
    const bool on = m_active && m_follow->isChecked() && !m_path.isEmpty();
    if (on && !m_poll->isActive()) {
      m_poll->start();
    } else if (!on) {
      m_poll->stop();
    }
  }

  void step(bool back)
  {
    if (m_problems.empty()) {
      return;
    }
    const int cur = m_text->textCursor().blockNumber();
    int target;
    if (back) {
      auto it = std::lower_bound(m_problems.begin(), m_problems.end(), cur);
      target  = it == m_problems.begin() ? m_problems.back() : *(it - 1);
    } else {
      auto it = std::upper_bound(m_problems.begin(), m_problems.end(), cur);
      target  = it == m_problems.end() ? m_problems.front() : *it;
    }
    QTextCursor c(m_text->document()->findBlockByNumber(target));
    c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    m_text->setTextCursor(c);
    m_text->centerCursor();
  }

  void hideFind()
  {
    m_findBar->hide();
    m_text->setFocus();
  }

  void countFound()
  {
    const QString what = m_find->text();
    if (what.isEmpty()) {
      m_found->clear();
      return;
    }
    const auto n = m_text->document()->toPlainText().count(what, Qt::CaseInsensitive);
    m_found->setText(n == 0 ? tr("not found") : tr("%n match(es)", "", static_cast<int>(n)));
  }

  void findNext(bool backwards)
  {
    const QString what = m_find->text();
    if (what.isEmpty()) {
      return;
    }
    QTextDocument::FindFlags flags;
    if (backwards) {
      flags |= QTextDocument::FindBackward;
    }
    if (!m_text->find(what, flags)) {
      // wraps around
      m_text->moveCursor(backwards ? QTextCursor::End : QTextCursor::Start);
      m_text->find(what, flags);
    }
  }
};

}  // namespace skselogs

using namespace skselogs;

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
  layout->setSpacing(4);

  // scopes, as buttons with their counts, and the tools
  auto* top = new QHBoxLayout;
  m_scopes  = new QButtonGroup(this);
  m_scopes->setExclusive(true);
  const std::pair<int, QString> scopeTips[] = {
      {ScopeSession, tr("Logs written since the game was last started from Mod Organizer")},
      {ScopeProblems, tr("Logs with error lines")},
      {ScopeCrashes, tr("Crash and freeze logs")},
      {ScopeAll, tr("Every log of the folder")}};
  for (const auto& [id, tip] : scopeTips) {
    auto* b = new QPushButton;
    b->setCheckable(true);
    b->setToolTip(tip);
    m_scopes->addButton(b, id);
    top->addWidget(b);
  }
  top->addStretch(1);
  layout->addLayout(top);

  auto* tools = new QHBoxLayout;
  auto* sortButton = new QPushButton(tr("Sort"));
  sortButton->setToolTip(tr("Order of the logs"));
  auto* sortMenu  = new QMenu(sortButton);
  auto* sortGroup = new QActionGroup(sortMenu);
  const std::pair<int, QString> sorts[] = {{LogFilter::SortNewest, tr("Newest first")},
                                           {LogFilter::SortProblems, tr("Most problems first")},
                                           {LogFilter::SortName, tr("By name")}};
  for (const auto& [id, label] : sorts) {
    auto* a = sortMenu->addAction(label);
    a->setCheckable(true);
    a->setChecked(id == LogFilter::SortNewest);
    a->setData(id);
    sortGroup->addAction(a);
  }
  sortButton->setMenu(sortMenu);

  auto* refreshButton = new QPushButton(tr("Refresh"));
  refreshButton->setIcon(QIcon(":/MO/gui/resources/view-refresh.png"));
  refreshButton->setToolTip(tr("Read the folder again"));

  m_cleanButton = new QPushButton(tr("Clean Up..."));
  m_cleanButton->setToolTip(
      tr("Delete the logs of plugins that are no longer installed (to the Recycle Bin)"));

  m_folderButton = new QPushButton(tr("Open Folder"));

  tools->addWidget(refreshButton);
  tools->addWidget(sortButton);
  tools->addWidget(m_cleanButton);
  tools->addStretch(1);
  tools->addWidget(m_folderButton);
  layout->addLayout(tools);

  m_search = new QLineEdit;
  m_search->setPlaceholderText(tr("Search logs, mods and crashes"));
  m_search->setClearButtonEnabled(true);
  layout->addWidget(m_search);

  auto* splitter = new QSplitter(Qt::Vertical);
  layout->addWidget(splitter, 1);

  m_model  = new LogModel(this);
  m_filter = new LogFilter(m_model, this);

  m_list = new QListView;
  m_list->setModel(m_filter);
  m_list->setItemDelegate(new LogDelegate(m_model, m_filter, m_list));
  m_list->setUniformItemSizes(true);
  m_list->setSelectionMode(QAbstractItemView::SingleSelection);
  m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  m_list->setMouseTracking(true);
  m_list->setContextMenuPolicy(Qt::CustomContextMenu);
  splitter->addWidget(m_list);

  m_viewer = new LogViewer(this);
  splitter->addWidget(m_viewer);
  splitter->setStretchFactor(0, 3);
  splitter->setStretchFactor(1, 2);

  int scope = m_core.settings().interface().skseLogsScope();
  if (m_scopes->button(scope) == nullptr) {
    scope = ScopeSession;
  }
  m_scopes->button(scope)->setChecked(true);
  m_filter->setScope(scope);
  m_filter->sort(0);
  updateScopeCounts();

  connect(m_scopes, &QButtonGroup::idClicked, this, [this](int id) {
    m_filter->setScope(id);
    m_core.settings().interface().setSkseLogsScope(id);
  });
  connect(sortGroup, &QActionGroup::triggered, this, [this](QAction* a) {
    m_filter->setSortMode(a->data().toInt());
  });
  connect(m_search, &QLineEdit::textChanged, this, [this](const QString& text) {
    m_filter->setText(text);
  });
  connect(refreshButton, &QPushButton::clicked, this, [this] {
    refresh();
  });
  connect(m_cleanButton, &QPushButton::clicked, this, [this] {
    cleanUp();
  });
  connect(m_folderButton, &QPushButton::clicked, this, [this] {
    const QStringList dirs = folders();
    if (!dirs.isEmpty() && QFileInfo(dirs.first()).isDir()) {
      shell::Explore(dirs.first());
    }
  });
  connect(m_list->selectionModel(), &QItemSelectionModel::currentChanged, this, [this] {
    showCurrent();
  });
  connect(m_list, &QListView::doubleClicked, this, [this] {
    const QString path = currentPath();
    if (!path.isEmpty()) {
      shell::Open(path);
    }
  });
  connect(m_list, &QListView::customContextMenuRequested, this,
          [this](const QPoint& pos) {
            listMenu(pos);
          });
  connect(&m_counting, &QFutureWatcher<QHash<QString, Counts>>::finished, this,
          [this] {
            onCounted();
          });

  // when the game starts from MO2: logs older than that are from earlier sessions
  m_launchHook = m_core.onAboutToRun([this](const QString& binary, const QDir&,
                                            const QString&) {
    if (isGameBinary(binary)) {
      m_core.settings().interface().setLastGameLaunch(
          QDateTime::currentDateTime().toMSecsSinceEpoch());
    }
    return true;
  });

  // when the game exits: the logs are read again and reported on, once the crash
  // logger had a few seconds to finish writing
  m_finishHook = m_core.onFinishedRun([this](const QString& binary, unsigned int) {
    if (!isGameBinary(binary) || !m_core.settings().interface().gameSessionReport()) {
      return;
    }
    QTimer::singleShot(4000, this, [this] {
      m_reportPending = true;
      refresh();
    });
  });
}

bool SkseLogsTab::isGameBinary(const QString& binary) const
{
  const QString name = QFileInfo(binary).fileName();
  auto extender      = m_core.gameFeatures().gameFeature<ScriptExtender>();
  return (m_core.managedGame() &&
          name.compare(m_core.managedGame()->binaryName(), Qt::CaseInsensitive) == 0) ||
         (extender && name.compare(extender->loaderName(), Qt::CaseInsensitive) == 0);
}

void SkseLogsTab::cleanUp()
{
  // the extender's own logs (skse64.log, skse64_loader.log) have no plugin
  const QString own = m_extender.toLower();
  QStringList paths;
  QStringList names;
  for (const Entry& e : m_model->entries()) {
    const QString file = QFileInfo(e.path).fileName();
    if (e.crash || !e.mod.isEmpty() || !m_model->stale(e) ||
        file.startsWith(own, Qt::CaseInsensitive)) {
      continue;
    }
    paths.append(e.path);
    names.append(e.shown);
  }

  if (paths.isEmpty()) {
    QMessageBox::information(
        this, tr("Clean Up"),
        tr("Every log was written by an installed plugin, or by the last game session."));
    return;
  }

  QMessageBox box(
      QMessageBox::Question, tr("Clean Up"),
      tr("%n log(s) come from plugins that are no longer installed and were not written "
         "since the game was last started.\n\nMove them to the Recycle Bin?",
         "", static_cast<int>(paths.size())),
      QMessageBox::Yes | QMessageBox::No, this);
  box.setDetailedText(names.join('\n'));
  if (box.exec() != QMessageBox::Yes) {
    return;
  }

  if (!shellDelete(paths, true, this)) {
    log::warn("could not move {} old logs to the recycle bin: {}", paths.size(),
              formatSystemMessage(GetLastError()));
  } else {
    log::info("moved {} logs of plugins no longer installed to the recycle bin",
              paths.size());
  }
  refresh();
}

void SkseLogsTab::showInTab(int scope)
{
  for (QWidget* w = parentWidget(); w != nullptr; w = w->parentWidget()) {
    if (auto* tabs = qobject_cast<QTabWidget*>(w)) {
      tabs->setCurrentWidget(this);
      break;
    }
  }
  if (auto* b = m_scopes->button(scope)) {
    b->click();
  }
  window()->activateWindow();
}

void SkseLogsTab::showSessionReport()
{
  m_reportPending = false;
  const QDateTime since = m_model->session();
  if (!since.isValid()) {
    return;
  }

  std::vector<const Entry*> crashes, freezes, errors, silent;
  int written = 0;
  for (const Entry& e : m_model->entries()) {
    const bool fresh = e.time >= since;
    written += fresh ? 1 : 0;
    if (e.crash) {
      if (fresh) {
        const bool freeze =
            QFileInfo(e.path).fileName().startsWith("freezedump", Qt::CaseInsensitive);
        (freeze ? freezes : crashes).push_back(&e);
      }
    } else if (fresh && e.errors > 0) {
      errors.push_back(&e);
    } else if (!fresh && !e.mod.isEmpty()) {
      silent.push_back(&e);
    }
  }
  std::sort(errors.begin(), errors.end(), [](const Entry* a, const Entry* b) {
    return a->errors > b->errors;
  });

  log::info("game session report: {} logs written, {} crash logs, {} freeze dumps, {} "
            "logs with errors, {} installed plugins did not write their log",
            written, crashes.size(), freezes.size(), errors.size(), silent.size());

  // nothing out of the ordinary: no window
  if (crashes.empty() && freezes.empty() && silent.empty()) {
    return;
  }

  const QPalette pal = palette();
  auto section = [](const QString& title, const QColor& color) {
    return QString("<h3 style='color:%1'>%2</h3>").arg(color.name(), title.toHtmlEscaped());
  };
  auto item = [](const QString& main, const QString& detail) {
    return QString("<li><b>%1</b>%2</li>")
        .arg(main.toHtmlEscaped(),
             detail.isEmpty() ? QString() : QString(" &nbsp;%1").arg(detail.toHtmlEscaped()));
  };
  const int shownMax = 15;

  QString html = tr("<p>The game started at %1 and wrote %n log(s).</p>", "", written)
                     .arg(QLocale::system().toString(since.time(), QLocale::ShortFormat));

  if (!crashes.empty() || !freezes.empty()) {
    html += section(tr("Crashes and freezes"), crashColor(pal)) + "<ul>";
    for (const auto* list : {&crashes, &freezes}) {
      for (const Entry* e : *list) {
        QString detail = e->summary;
        if (!e->mod.isEmpty()) {
          detail += (detail.isEmpty() ? QString() : QString(", ")) + e->mod;
        }
        html += item(e->shown, detail);
      }
    }
    html += "</ul>";
  }

  if (!silent.empty()) {
    html += section(tr("Plugins that did not write their log this time"), warningColor(pal));
    html += tr("<p>Their DLL is installed and they logged in an earlier session: they may "
               "not have loaded (wrong game version, missing requirement).</p>");
    html += "<ul>";
    for (size_t i = 0; i < silent.size() && i < shownMax; ++i) {
      html += item(silent[i]->mod, silent[i]->shown + ", " + timeText(silent[i]->time));
    }
    if (silent.size() > shownMax) {
      html += "<li>" + tr("and %n more", "", static_cast<int>(silent.size() - shownMax)) +
              "</li>";
    }
    html += "</ul>";
  }

  if (!errors.empty()) {
    html += section(tr("Logs with errors"), errorColor(pal)) + "<ul>";
    for (size_t i = 0; i < errors.size() && i < 10; ++i) {
      html += item(errors[i]->shown,
                   tr("%n error line(s)", "", errors[i]->errors) +
                       (errors[i]->mod.isEmpty() ? QString() : ", " + errors[i]->mod));
    }
    if (errors.size() > 10) {
      html +=
          "<li>" + tr("and %n more", "", static_cast<int>(errors.size() - 10)) + "</li>";
    }
    html += "</ul>";
  }

  auto* dialog = new QDialog(window());
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowTitle(tr("Game Session Report"));
  dialog->resize(560, 480);
  auto* layout  = new QVBoxLayout(dialog);
  auto* browser = new QTextBrowser;
  browser->setHtml(html);
  layout->addWidget(browser, 1);
  auto* again = new QCheckBox(tr("Show this report when the game exits"));
  again->setChecked(true);
  layout->addWidget(again);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  auto* open    = buttons->addButton(tr("Open %1 Logs").arg(m_extender),
                                     QDialogButtonBox::ActionRole);
  layout->addWidget(buttons);

  connect(again, &QCheckBox::toggled, this, [this](bool on) {
    m_core.settings().interface().setGameSessionReport(on);
  });
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
  const int scope = crashes.empty() && freezes.empty() ? ScopeAll : ScopeCrashes;
  connect(open, &QPushButton::clicked, this, [this, dialog, scope] {
    showInTab(scope);
    dialog->close();
  });
  dialog->show();
}

SkseLogsTab::~SkseLogsTab()
{
  m_counting.waitForFinished();
}

void SkseLogsTab::showEvent(QShowEvent* e)
{
  m_viewer->setActive(true);
  QWidget::showEvent(e);
}

void SkseLogsTab::hideEvent(QHideEvent* e)
{
  m_viewer->setActive(false);
  QWidget::hideEvent(e);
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

QDateTime SkseLogsTab::sessionStart() const
{
  const qint64 launch = m_core.settings().interface().lastGameLaunch();
  if (launch > 0) {
    return QDateTime::fromMSecsSinceEpoch(launch);
  }

  // never started from this MO2 yet: the extender's own log is written at each start
  const QStringList dirs = folders();
  if (dirs.isEmpty()) {
    return {};
  }
  const QString lower = m_extender.toLower();
  for (const QString& name : {lower + "64.log", lower + ".log"}) {
    const QFileInfo info(QDir(dirs.first()).absoluteFilePath(name));
    if (info.isFile()) {
      return info.lastModified().addSecs(-120);
    }
  }
  return {};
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
  const QString selected = currentPath();
  const QStringList dirs = folders();

  m_folderButton->setToolTip(
      dirs.isEmpty() ? tr("Open the folder")
                     : tr("Open %1").arg(QDir::toNativeSeparators(dirs.first())));

  std::vector<Entry> entries;
  for (int d = 0; d < dirs.size(); ++d) {
    const QDir dir(dirs[d]);
    QDirIterator it(dirs[d], {"*.log"}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
      it.next();
      const QFileInfo info = it.fileInfo();

      Entry e;
      e.path  = info.absoluteFilePath();
      e.shown = QDir::toNativeSeparators(dir.relativeFilePath(e.path));
      if (d > 0) {
        e.shown = QDir(dirs[d]).dirName() + " (" + tr("misplaced") + ")\\" + e.shown;
      }
      e.crash = isCrashLog(e.shown);
      if (!e.crash) {
        e.mod = modOf(info.fileName());
      }
      e.size = info.size();
      e.time = info.lastModified();

      const auto c = m_counts.constFind(e.path);
      if (c != m_counts.constEnd() && c->size == e.size && c->time == e.time) {
        e.counted  = true;
        e.errors   = c->errors;
        e.warnings = c->warnings;
        e.summary  = c->summary;
        e.module   = c->module;
        if (e.crash && !e.module.isEmpty()) {
          e.mod = modOf(e.module);
        }
      }
      entries.push_back(std::move(e));
    }
  }

  m_model->reset(std::move(entries), sessionStart());
  m_filter->sort(0);
  updateScopeCounts();

  if (!selected.isEmpty()) {
    for (int row = 0; row < m_filter->rowCount(); ++row) {
      const QModelIndex i = m_filter->index(row, 0);
      if (i.data(PathRole).toString() == selected) {
        m_list->setCurrentIndex(i);
        break;
      }
    }
  }
  showCurrent();
  countFiles();

  // everything was counted already
  if (m_reportPending && !m_counting.isRunning()) {
    showSessionReport();
  }
}

void SkseLogsTab::countFiles()
{
  if (m_counting.isRunning()) {
    m_countAgain = true;
    return;
  }

  std::vector<ToCount> files;
  for (const Entry& e : m_model->entries()) {
    if (!e.counted) {
      files.push_back({e.path, e.size, e.time, e.crash});
    }
  }
  if (files.empty()) {
    return;
  }

  const QString game = m_core.managedGame() ? m_core.managedGame()->binaryName() : QString();
  m_counting.setFuture(QtConcurrent::run([files, game] {
    return countLines(files, game);
  }));
}

void SkseLogsTab::onCounted()
{
  const auto counted = m_counting.result();
  for (auto it = counted.begin(); it != counted.end(); ++it) {
    m_counts.insert(it.key(), it.value());
  }

  for (Entry& e : m_model->entries()) {
    const auto c = counted.constFind(e.path);
    if (c == counted.constEnd() || c->size != e.size) {
      continue;
    }
    e.counted  = true;
    e.errors   = c->errors;
    e.warnings = c->warnings;
    e.summary  = c->summary;
    e.module   = c->module;
    if (e.crash && !e.module.isEmpty()) {
      e.mod = modOf(e.module);
    }
  }

  // keeps the current log selected across the new order
  const QString current = currentPath();
  m_model->countsChanged();
  m_filter->refilter();
  m_filter->sort(0);
  if (!current.isEmpty()) {
    for (int row = 0; row < m_filter->rowCount(); ++row) {
      const QModelIndex i = m_filter->index(row, 0);
      if (i.data(PathRole).toString() == current) {
        m_list->setCurrentIndex(i);
        break;
      }
    }
  }
  updateScopeCounts();

  if (m_countAgain) {
    m_countAgain = false;
    countFiles();
  } else if (m_reportPending) {
    showSessionReport();
  }
}

void SkseLogsTab::updateScopeCounts()
{
  int counts[ScopeAll + 1] = {};
  for (const Entry& e : m_model->entries()) {
    for (int s = ScopeSession; s <= ScopeAll; ++s) {
      if (m_filter->accepts(e, s)) {
        ++counts[s];
      }
    }
  }
  const QString labels[] = {tr("Last session"), tr("Problems"), tr("Crashes"), tr("All")};
  for (int s = ScopeSession; s <= ScopeAll; ++s) {
    m_scopes->button(s)->setText(QString("%1  %2").arg(labels[s]).arg(counts[s]));
  }
}

QString SkseLogsTab::currentPath() const
{
  return m_list->currentIndex().data(PathRole).toString();
}

void SkseLogsTab::showCurrent()
{
  const QModelIndex i = m_list->currentIndex();
  if (!i.isValid()) {
    m_viewer->load({}, false);
    return;
  }
  const Entry& e = m_model->entry(m_filter->mapToSource(i).row());
  QStringList details;
  if (!e.summary.isEmpty()) {
    details << e.summary;
  }
  if (!e.mod.isEmpty()) {
    details << e.mod;
  }
  details << sizeText(e.size) << timeText(e.time);
  m_viewer->load(e.path, false);
  m_viewer->setTitle(QFileInfo(e.path).fileName(), details.join((QStringLiteral("  ") + QChar(0x00B7) + QStringLiteral("  "))));
}

void SkseLogsTab::listMenu(const QPoint& pos)
{
  const QModelIndex i = m_list->indexAt(pos);
  if (!i.isValid()) {
    return;
  }
  m_list->setCurrentIndex(i);
  const QString path = currentPath();

  QMenu menu(this);
  menu.addAction(tr("Open in Editor"), [path] {
    shell::Open(path);
  });
  menu.addAction(tr("Show in Explorer"), [path] {
    shell::Explore(path);
  });
  menu.addSeparator();
  menu.addAction(tr("Copy Path"), [path] {
    QApplication::clipboard()->setText(QDir::toNativeSeparators(path));
  });
  menu.addAction(tr("Copy Problem Lines"), [this, path] {
    QString text = QFileInfo(path).fileName() + ":\n" + m_viewer->problemLines();
    QApplication::clipboard()->setText(text);
  });
  menu.exec(m_list->viewport()->mapToGlobal(pos));
}
