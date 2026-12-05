#include "itempositionlabel.h"

#include <QCoreApplication>
#include <QLabel>

void ItemPositionLabel::update(QLabel &label, int total, int selectedIndex) {
  if (total <= 0) {
    label.clear();
    label.setVisible(false);
    return;
  }

  if (selectedIndex < 0) {
    label.setText(QString::number(total));
  } else {
    label.setText(QCoreApplication::translate("ItemPositionLabel", "%1 / %2")
                      .arg(selectedIndex + 1)
                      .arg(total));
  }
  label.setVisible(true);
}
