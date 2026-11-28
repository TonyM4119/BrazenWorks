// SPDX-License-Identifier: AGPL-3.0-or-later
#include "BrandLogo.hpp"

#include <QColor>
#include <QFile>
#include <QPainter>
#include <QSettings>
#include <QSvgRenderer>

namespace mitcad {

namespace {

// The accent's swatches (Preferences › Appearance › Accent), as WindowStyle
// has them.
QColor accentColor() {
  static const QColor swatches[8] = {QColor(0x1f, 0x4f, 0xb8), QColor(0x2e, 0x96, 0x34), QColor(0x1f, 0x8c, 0x7a),
                                     QColor(0x6a, 0x35, 0xc8), QColor(0xc8, 0x3a, 0x8a), QColor(0xc8, 0x3a, 0x2e),
                                     QColor(0xe0, 0x6c, 0x1a), QColor(0xd8, 0xa8, 0x22)};
  const int accent = QSettings().value(QStringLiteral("appearance/accent"), -1).toInt();
  return accent >= 0 && accent < 8 ? swatches[accent] : QColor(0x1f, 0x4f, 0xb8);
}

} // namespace

QPixmap brandLogo(int pixels, qreal ratio) {
  QFile file(QStringLiteral(":/brand/icon-small.svg"));
  if (!file.open(QIODevice::ReadOnly)) {
    return QPixmap();
  }
  QByteArray svg = file.readAll();
  if (QSettings().value(QStringLiteral("appearance/logoAccent"), false).toBool()) {
    // The cube's top, left and right faces in the accent's light, middle
    // and dark shades; the tile and the chamfer kept.
    const QColor accent = accentColor();
    svg.replace("#d8f6fa", accent.lighter(185).name().toLatin1());
    svg.replace("#3cc4d1", accent.lighter(125).name().toLatin1());
    svg.replace("#168797", accent.darker(120).name().toLatin1());
  }
  QSvgRenderer renderer(svg);
  const int side = qRound(pixels * ratio);
  QPixmap logo(side, side);
  logo.fill(Qt::transparent);
  QPainter painter(&logo);
  painter.setRenderHint(QPainter::Antialiasing);
  renderer.render(&painter);
  painter.end();
  logo.setDevicePixelRatio(ratio);
  return logo;
}

} // namespace mitcad
