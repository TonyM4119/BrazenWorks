// SPDX-License-Identifier: AGPL-3.0-or-later
#include "LengthSpinBox.hpp"

#include <algorithm>
#include <cmath>

#include <QRegularExpression>

#include "LengthUnits.hpp"

namespace mitcad {

namespace {
// The decimals a value of the unit is shown with: three for an inch (a
// thousandth), more for larger units.
int shownDecimals(double size) { return size <= 1.0 ? 3 : static_cast<int>(std::ceil(std::log10(size))) + 2; }
} // namespace

LengthSpinBox::LengthSpinBox(QWidget* parent) : DecimalSpinBox(parent) {
  m_unit = shownLengthUnitName();
  m_size = lengthUnitSize(m_unit);
  m_inMm = m_unit == QLatin1String("mm") || m_size == 1.0;
  setSuffix(QLatin1Char(' ') + (m_inMm ? QStringLiteral("mm") : m_unit));
}

void LengthSpinBox::setLengthDecimals(int millimetreDecimals) {
  setDecimals(m_inMm ? millimetreDecimals : std::max(millimetreDecimals, shownDecimals(m_size) + 2));
}

QString LengthSpinBox::textFromValue(double millimetres) const {
  if (m_inMm) {
    return DecimalSpinBox::textFromValue(millimetres);
  }
  return plainDecimal(millimetres / m_size, shownDecimals(m_size));
}

double LengthSpinBox::valueFromText(const QString& text) const {
  if (m_inMm) {
    return DecimalSpinBox::valueFromText(text);
  }
  QString number = text;
  number.remove(suffix());
  number.replace(QLatin1Char(','), QLatin1Char('.'));
  return number.trimmed().toDouble() * m_size;
}

QValidator::State LengthSpinBox::validate(QString& text, int& pos) const {
  if (m_inMm) {
    return DecimalSpinBox::validate(text, pos);
  }
  QString number = text;
  number.remove(suffix());
  number.replace(QLatin1Char(','), QLatin1Char('.'));
  number = number.trimmed();
  static const QRegularExpression partial(QStringLiteral(R"(^[+-]?\d*\.?\d*$)"));
  if (!partial.match(number).hasMatch()) {
    return QValidator::Invalid;
  }
  bool ok = false;
  const double millimetres = number.toDouble(&ok) * m_size;
  if (!ok) {
    return QValidator::Intermediate;
  }
  return millimetres >= minimum() - 1e-9 && millimetres <= maximum() + 1e-9 ? QValidator::Acceptable
                                                                            : QValidator::Intermediate;
}

void LengthSpinBox::stepBy(int steps) {
  if (m_inMm) {
    DecimalSpinBox::stepBy(steps);
    return;
  }
  // A step of the shown unit's own size: a hundredth of an inch.
  setValue(value() + steps * m_size * std::pow(10.0, -shownDecimals(m_size) + 1));
}

} // namespace mitcad
