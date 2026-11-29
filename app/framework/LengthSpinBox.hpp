// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Numbers.hpp"

namespace mitcad {

// PureCAD: a length field of a dialog (not a command panel, whose value
// fields take expressions) that shows its length in the active design's
// unit (shownLengthUnit, LengthUnits.hpp) while its value() stays in mm, so
// the code that reads and sets it is unchanged. In a design in mm it is a
// DecimalSpinBox with " mm" after the number, as before. Its range and
// value are in mm; setLengthDecimals gives the decimals in mm, and keeps
// enough for the shown unit's precision.
class LengthSpinBox : public DecimalSpinBox {
public:
  explicit LengthSpinBox(QWidget* parent = nullptr);

  // The decimals a value in mm keeps: `millimetreDecimals` in a design in
  // mm, more in another unit so that a value typed there is kept.
  void setLengthDecimals(int millimetreDecimals);

  QString textFromValue(double millimetres) const override;
  double valueFromText(const QString& text) const override;
  QValidator::State validate(QString& text, int& pos) const override;
  void stepBy(int steps) override;

private:
  QString m_unit; // the shown unit when it was made
  double m_size = 1.0; // mm per unit
  bool m_inMm = true;
};

} // namespace mitcad
