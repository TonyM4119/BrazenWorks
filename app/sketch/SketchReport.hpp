// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

namespace mitcad::sketch {

class SketchController;

// PureCAD: SolidCraft's Sketch Report (`constrainer` false) and Sketch
// Constrainer (true) as a window over the sketch being edited.
void showSketchReport(SketchController& c, bool constrainer);
// PureCAD: SolidCraft's Polygon constraint on the selected closed outline of
// lines: its corners on a construction circle and its sides equal. False
// (and an error shown) when the selection is no such outline.
bool polygonConstraint(SketchController& c);

} // namespace mitcad::sketch
