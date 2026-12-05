#ifndef KARTEND_CORE_ITEMPOSITIONLABEL_H
#define KARTEND_CORE_ITEMPOSITIONLABEL_H

class QLabel;

namespace ItemPositionLabel {

/// Render the supplied total and zero-based selection. A negative index means no selection.
void update(QLabel &label, int total, int selectedIndex);

} // namespace ItemPositionLabel

#endif // KARTEND_CORE_ITEMPOSITIONLABEL_H
