#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# PureCAD: no new text the app shows writes a length with "mm" after it
# ("%1 mm" in a tr() text): such a text puts the length through
# shownLength & co. (app/framework/LengthUnits.hpp) so that a design in
# inches shows inches. Texts kept in mm on purpose (3D printing's nozzle
# and purge volumes, slicer settings, test drivers' and logs' lines) are
# in the allow list below; a file with a new one either converts it or
# adds itself here with the reason.
set -euo pipefail
cd "$(dirname "$0")/.."
allow='app/tests/|TestDriver|CommandSessionProxy|ModelMessageTemplates|app/print/(SlicerPresetsDialog|PurgeVolumesDialog|MaterialVariantsPage|ProfilePickerRows)\.cpp'
found=$(grep -rnE '(tr|TRANSLATE_NOOP)\([^)]*"[^"]*%[0-9]+ ?mm' app --include='*.cpp' | grep -vE "$allow" || true)
if [ -n "$found" ]; then
  echo "Lengths written in mm in shown text (use shownLength, app/framework/LengthUnits.hpp):"
  echo "$found"
  exit 1
fi
echo "check-shown-units: ok"
