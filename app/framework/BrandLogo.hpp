// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <QPixmap>

namespace mitcad {

// PureCAD: the application's logo (the brand's icon-small.svg) drawn in the
// app, `pixels` square at the screen's ratio. With Preferences › Appearance
// › Logo: Accent, its cube is drawn in the accent's colours; with Theme's
// colors, as the brand draws it.
QPixmap brandLogo(int pixels, qreal ratio);

} // namespace mitcad
