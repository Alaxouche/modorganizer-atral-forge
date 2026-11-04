#ifndef DELETECHOICE_H
#define DELETECHOICE_H

#include <QMessageBox>
#include <QPushButton>
#include <optional>

// asks whether files should go to the Recycle Bin, as MO2 always did, or be deleted
// permanently, which is much faster for large mods and cannot be undone
//
// returns true for the Recycle Bin, false for a permanent deletion and nothing when
// the user cancels; the Recycle Bin is the default button, Escape cancels
//
inline std::optional<bool> askRecycleOrDelete(QWidget* parent, const QString& title,
                                              const QString& text,
                                              QMessageBox::Icon icon = QMessageBox::Question)
{
  QMessageBox box(icon, title, text, QMessageBox::NoButton, parent);
  QPushButton* recycle =
      box.addButton(QObject::tr("Move to the Recycle Bin"), QMessageBox::AcceptRole);
  QPushButton* permanent =
      box.addButton(QObject::tr("Delete permanently"), QMessageBox::DestructiveRole);
  QPushButton* cancel = box.addButton(QMessageBox::Cancel);
  box.setDefaultButton(recycle);
  box.setEscapeButton(cancel);
  box.exec();

  if (box.clickedButton() == recycle) {
    return true;
  }
  if (box.clickedButton() == permanent) {
    return false;
  }
  return std::nullopt;
}

#endif  // DELETECHOICE_H
