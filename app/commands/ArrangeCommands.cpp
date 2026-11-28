// SPDX-License-Identifier: AGPL-3.0-or-later
// PureCAD: Arrange (Fusion's Modify › Arrange): bodies laid side by side on a
// plane, a face or inside a sketch's profiles for manufacturing. The panel
// has Fusion's two tabs as two sections: Objects (the solver, the
// objects with their quantity, turns, priority and filler, a face of each
// laid down, the turns, copies, a quantity for all and part-in-part) and
// Envelopes (where they go: a sketch or a face, or a plane with a width and
// height; partial arrangement, flip, grain, the frame and the spacing). The
// feature is `arrange` (core/model/src/features/arrange.rs); its layout
// shows as the preview, the status says how many went in and how much of
// the area they use.

#include <algorithm>
#include <cmath>

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

#include "../framework/Command.hpp"
#include "CommandFactories.hpp"
#include "CommandSupport.hpp"

namespace mitcad::cmd {

namespace {

const QString kObjects = QStringLiteral("objects");

// PureCAD: Fusion's two tabs are two sections of the one panel, Objects
// above Envelopes, so nothing hides behind a page switch.
bool onPage(const CommandState&, const char*) { return true; }

const QVector<QPair<QString, QString>>& rotations(bool withDefault) {
  static const QVector<QPair<QString, QString>> own = {
      {QStringLiteral("default"), QObject::tr("As Global")},
      {QStringLiteral("all"), QObject::tr("All Rotations")},
      {QStringLiteral("quarter"), QObject::tr("90° Steps")},
      {QStringLiteral("half"), QObject::tr("180° Only")},
      {QStringLiteral("none"), QObject::tr("No Rotation")}};
  static const QVector<QPair<QString, QString>> global(own.begin() + 1, own.end());
  return withDefault ? own : global;
}

} // namespace

CommandDef arrangeCommand(const CommandContext& context) {
  CommandDef def;
  def.id = QStringLiteral("solid.arrange");
  def.name = QObject::tr("Arrange");
  def.icon = QStringLiteral("cell-grid");
  def.tooltip = QObject::tr("Quickly arrange bodies on a plane, a face or a sketch for manufacturing");
  def.keywords = {QStringLiteral("nest"),  QStringLiteral("nesting"), QStringLiteral("layout"),
                  QStringLiteral("pack"),  QStringLiteral("laser"),   QStringLiteral("cnc"),
                  QStringLiteral("sheet"), QStringLiteral("plate")};
  def.featureType = QStringLiteral("arrange");
  const auto objectsPage = [](const CommandState& s) { return onPage(s, "objects"); };
  const auto envelopesPage = [](const CommandState& s) { return onPage(s, "envelopes"); };
  const auto onPlane = [](const CommandState& s) {
    return onPage(s, "envelopes") && s.choice(QStringLiteral("arrange_on")) == QStringLiteral("plane");
  };
  const auto onSketch = [](const CommandState& s) {
    return onPage(s, "envelopes") && s.choice(QStringLiteral("arrange_on")) != QStringLiteral("plane");
  };
  def.inputs = {
      // --- Objects
      choiceInput(QStringLiteral("solver"), QObject::tr("Solver Type"),
                  {{QStringLiteral("true_shape"), QObject::tr("2D True Shape")},
                   {QStringLiteral("bounding_box"), QObject::tr("Bounding Box")}},
                  QStringLiteral("true_shape"))
          .withTooltip(QObject::tr("2D True Shape nests the outlines, holes and notches included; Bounding Box "
                                   "places each object's box"))
          .withVisible(objectsPage),
      listInput(kObjects, QObject::tr("Components"),
                {selectionInput(QStringLiteral("body"), QObject::tr("Body"), SelectKind::Body | SelectKind::Component, 1,
                                1)
                     .withTooltip(QObject::tr("A body, or a component placed in the active component (moved as it "
                                              "is: one of it)")),
                 valueInput(QStringLiteral("quantity"), QObject::tr("Quantity"), ValueKind::Unitless,
                            QStringLiteral("1"))
                     .withStepMinimum(1.0)
                     .withTooltip(QObject::tr("How many copies of it")),
                 choiceInput(QStringLiteral("rotation"), QObject::tr("Rotation"), rotations(true),
                             QStringLiteral("default")),
                 valueInput(QStringLiteral("priority"), QObject::tr("Priority"), ValueKind::Unitless,
                            QStringLiteral("1"))
                     .withStepMinimum(1.0)
                     .withTooltip(QObject::tr("1 is placed first")),
                 checkInput(QStringLiteral("filler"), QObject::tr("Filler"), false)
                     .withTooltip(QObject::tr("Fills the space left with as many copies as fit, after the others")),
                 selectionInput(QStringLiteral("face"), QObject::tr("Face Down"), SelectKind::Face, 0, 1)
                     .withAccepts(isPlanar)
                     .withTooltip(QObject::tr("Objects Selected by Face: a planar face of the body laid on the "
                                              "plane; none: the body as it lies"))},
                QObject::tr("Add Component"), QObject::tr("Component"))
          .withVisible(objectsPage),
      choiceInput(QStringLiteral("rotation"), QObject::tr("Global Rotation"), rotations(false), QStringLiteral("all"))
          .withVisible(objectsPage),
      checkInput(QStringLiteral("copies"), QObject::tr("Create Copies"), false)
          .withTooltip(QObject::tr("Every placement a new body; the bodies stay where they are"))
          .withVisible(objectsPage),
      valueInput(QStringLiteral("global_quantity"), QObject::tr("Global Quantity"), ValueKind::Unitless,
                 QStringLiteral("0"))
          .withStepMinimum(0.0)
          .withTooltip(QObject::tr("The quantity of every component; 0: each its own"))
          .withVisible(objectsPage),
      checkInput(QStringLiteral("part_in_part"), QObject::tr("Allow Part-in-Part"), false)
          .withTooltip(QObject::tr("Smaller objects may go in the holes of larger ones"))
          .withVisible(objectsPage),
      // --- Envelopes
      choiceInput(QStringLiteral("arrange_on"), QObject::tr("Arrange On"),
                  {{QStringLiteral("sketch_face"), QObject::tr("Sketch/Face")},
                   {QStringLiteral("plane"), QObject::tr("Plane")}},
                  QStringLiteral("sketch_face"))
          .withVisible(envelopesPage),
      selectionInput(QStringLiteral("envelopes"), QObject::tr("Sketch/Face"),
                     SelectKind::Profile | SelectKind::Sketch | SelectKind::Face, 1, 0)
          .withAccepts([](const SelectionItem& item) { return item.kind != SelectKind::Face || isPlanar(item); })
          .withTooltip(QObject::tr("Sketch profiles or planar faces to arrange in; one after another when the "
                                   "first is full"))
          .withVisible(onSketch),
      selectionInput(QStringLiteral("plane"), QObject::tr("Plane"), SelectKind::Plane | SelectKind::Face, 1, 1)
          .withAccepts([](const SelectionItem& item) { return item.kind == SelectKind::Plane || isPlanar(item); })
          .withTooltip(QObject::tr("The plane: the area runs from its origin along its x and y axes"))
          .withVisible(onPlane),
      valueInput(QStringLiteral("width"), QObject::tr("Width"), ValueKind::Length, QStringLiteral("600 mm"))
          .withStepMinimum(0.0, true)
          .withVisible(onPlane),
      valueInput(QStringLiteral("height"), QObject::tr("Height"), ValueKind::Length, QStringLiteral("400 mm"))
          .withStepMinimum(0.0, true)
          .withVisible(onPlane),
      checkInput(QStringLiteral("partial"), QObject::tr("Allow Partial Arrange"), true)
          .withTooltip(QObject::tr("Places what fits and leaves the rest out; off, the arrangement fails"))
          .withVisible(envelopesPage),
      checkInput(QStringLiteral("flip"), QObject::tr("Flip Envelope(s)"), false)
          .withTooltip(QObject::tr("Puts the objects on the other side of the envelopes"))
          .withVisible(envelopesPage),
      choiceInput(QStringLiteral("grain"), QObject::tr("Grain Direction"),
                  {{QStringLiteral("none"), QObject::tr("None")},
                   {QStringLiteral("x"), QObject::tr("Along X")},
                   {QStringLiteral("y"), QObject::tr("Along Y")}},
                  QStringLiteral("none"))
          .withTooltip(QObject::tr("The objects keep their own x axis along the grain"))
          .withVisible(envelopesPage),
      valueInput(QStringLiteral("frame"), QObject::tr("Frame Width"), ValueKind::Length, QStringLiteral("5 mm"))
          .withStepMinimum(0.0)
          .withTooltip(QObject::tr("Kept clear inside the envelopes' edges"))
          .withVisible(envelopesPage),
      valueInput(QStringLiteral("spacing"), QObject::tr("Object Spacing"), ValueKind::Length, QStringLiteral("3 mm"))
          .withStepMinimum(0.0)
          .withTooltip(QObject::tr("Between the objects"))
          .withVisible(envelopesPage),
  };
  // Fusion's sections.
  for (InputDef& input : def.inputs) {
    if (input.id == QStringLiteral("rotation")) {
      input.heading = QObject::tr("Global");
    } else if (input.id == QStringLiteral("solver")) {
      input.heading = QObject::tr("Objects");
    } else if (input.id == QStringLiteral("arrange_on")) {
      input.heading = QObject::tr("Envelopes");
    } else if (input.id == QStringLiteral("frame")) {
      input.heading = QObject::tr("Spacing");
    }
  }
  def.enabled = [&context] { return hasBodies(context); };

  def.build = [](const CommandState& state, const CommandContext&) -> Built {
    Built result;
    QJsonArray objects;
    const double global = state.value(QStringLiteral("global_quantity"));
    for (int i = 0; i < state.rows(kObjects); ++i) {
      const CommandState row = state.row(kObjects, i);
      const Selection& body = row.items(QStringLiteral("body"));
      if (body.isEmpty()) {
        continue;
      }
      QJsonObject object;
      const bool component = body.first().kind == SelectKind::Component;
      if (component) {
        // An occurrence by its uid, the last step of its path (as Move/Copy).
        object.insert(QStringLiteral("occurrence"), body.first().occurrence.section(QLatin1Char('/'), -1));
      } else {
        object.insert(QStringLiteral("body"), body.first().owner);
      }
      const double quantity = component ? 1.0 : global >= 1.0 ? global : row.value(QStringLiteral("quantity"));
      if (!(quantity >= 1.0) && !row.checked(QStringLiteral("filler"))) {
        return Built::failure(QObject::tr("A quantity must be at least 1."), kObjects);
      }
      object.insert(QStringLiteral("quantity"), static_cast<int>(std::lround(std::max(1.0, quantity))));
      const QString rotation = row.choice(QStringLiteral("rotation"));
      if (!rotation.isEmpty() && rotation != QStringLiteral("default")) {
        object.insert(QStringLiteral("rotation"), rotation);
      }
      const int priority = static_cast<int>(std::lround(row.value(QStringLiteral("priority"))));
      if (priority != 1) {
        object.insert(QStringLiteral("priority"), priority);
      }
      if (row.checked(QStringLiteral("filler"))) {
        object.insert(QStringLiteral("filler"), true);
      }
      const Selection& face = row.items(QStringLiteral("face"));
      if (!face.isEmpty()) {
        if (face.first().owner != body.first().owner) {
          return Built::failure(QObject::tr("The face laid down must be a face of the component's own body."),
                                kObjects);
        }
        object.insert(QStringLiteral("face"), face.first().name);
      }
      objects.append(object);
    }
    if (objects.isEmpty()) {
      return Built::asking(QObject::tr("Pick a body for each component."), kObjects);
    }
    QJsonArray envelopes;
    if (state.choice(QStringLiteral("arrange_on")) == QStringLiteral("plane")) {
      const Selection& plane = state.items(QStringLiteral("plane"));
      if (plane.isEmpty()) {
        return Built::asking(QObject::tr("Pick the plane to arrange on under Envelopes."), QStringLiteral("plane"));
      }
      envelopes.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("plane")},
                                   {QStringLiteral("plane"), plane.first().reference()},
                                   {QStringLiteral("width"), state.value(QStringLiteral("width"))},
                                   {QStringLiteral("height"), state.value(QStringLiteral("height"))}});
    } else {
      QStringList sketches;
      for (const SelectionItem& item : state.items(QStringLiteral("envelopes"))) {
        if (item.kind == SelectKind::Face) {
          envelopes.append(
              QJsonObject{{QStringLiteral("type"), QStringLiteral("face")}, {QStringLiteral("face"), item.reference()}});
        } else if (!sketches.contains(item.owner)) {
          // A sketch once, whichever of its profiles were picked: all its
          // profiles are the area.
          sketches << item.owner;
          envelopes.append(
              QJsonObject{{QStringLiteral("type"), QStringLiteral("sketch")}, {QStringLiteral("sketch"), item.owner}});
        }
      }
      if (envelopes.isEmpty()) {
        return Built::asking(QObject::tr("Pick a sketch profile or a planar face to arrange on under Envelopes."),
                             QStringLiteral("envelopes"));
      }
    }
    QJsonObject def{{QStringLiteral("type"), QStringLiteral("arrange")},
                    {QStringLiteral("objects"), objects},
                    {QStringLiteral("envelopes"), envelopes},
                    {QStringLiteral("solver"), state.choice(QStringLiteral("solver"))},
                    {QStringLiteral("rotation"), state.choice(QStringLiteral("rotation"))},
                    {QStringLiteral("spacing"), state.value(QStringLiteral("spacing"))},
                    {QStringLiteral("frame"), state.value(QStringLiteral("frame"))}};
    for (const char* flag : {"copies", "partial", "part_in_part", "flip"}) {
      if (state.checked(QString::fromLatin1(flag))) {
        def.insert(QString::fromLatin1(flag), true);
      }
    }
    const QString grain = state.choice(QStringLiteral("grain"));
    if (grain == QStringLiteral("x") || grain == QStringLiteral("y")) {
      def.insert(QStringLiteral("grain"), grain);
    }
    result.def = def;
    return result;
  };

  def.load = [](const QJsonObject& feature, CommandState& state, const CommandContext& context) {
    // A number as a value field shows it.
    // A length in the design's units (an inch design shows 0.25 in, not
    // 6.35 mm); a count as it is.
    const auto number = [&state, &context](const QString& key, double value, const char* unit) {
      const bool length = QLatin1String(unit) == QLatin1String(" mm");
      state.setText(key, length ? lengthText(value, context) : QString::number(value));
      state.setValue(key, value);
    };
    const auto rowKey = [](int i, const char* id) { return CommandState::rowKey(kObjects, i, QString::fromLatin1(id)); };
    const QJsonArray objects = feature.value(QStringLiteral("objects")).toArray();
    state.setRows(kObjects, static_cast<int>(objects.size()));
    for (int i = 0; i < objects.size(); ++i) {
      const QJsonObject object = objects[i].toObject();
      const QJsonValue body = object.value(QStringLiteral("body"));
      if (object.contains(QStringLiteral("occurrence"))) {
        SelectionItem item{SelectKind::Component, QString(), QString(), QString()};
        item.occurrence = object.value(QStringLiteral("occurrence")).toString();
        state.setItems(rowKey(i, "body"), {item});
      } else if (const SelectionItem item = itemOf(QJsonObject{{QStringLiteral("body"), body}}, context);
                 item.isValid()) {
        state.setItems(rowKey(i, "body"), {item});
      }
      number(rowKey(i, "quantity"), object.value(QStringLiteral("quantity")).toDouble(1), "");
      state.setChoice(rowKey(i, "rotation"), object.value(QStringLiteral("rotation")).toString(QStringLiteral("default")));
      number(rowKey(i, "priority"), object.value(QStringLiteral("priority")).toDouble(1), "");
      state.setChecked(rowKey(i, "filler"), object.value(QStringLiteral("filler")).toBool());
      if (object.contains(QStringLiteral("face"))) {
        const SelectionItem face =
            itemOf(QJsonObject{{QStringLiteral("body"), body}, {QStringLiteral("face"), object.value(QStringLiteral("face"))}},
                   context);
        if (face.isValid()) {
          state.setItems(rowKey(i, "face"), {face});
        }
      }
    }
    Selection envelopes;
    for (const QJsonValue& value : feature.value(QStringLiteral("envelopes")).toArray()) {
      const QJsonObject envelope = value.toObject();
      const QString type = envelope.value(QStringLiteral("type")).toString();
      if (type == QStringLiteral("plane")) {
        state.setChoice(QStringLiteral("arrange_on"), QStringLiteral("plane"));
        const SelectionItem plane = itemOf(envelope.value(QStringLiteral("plane")), context);
        if (plane.isValid()) {
          state.setItems(QStringLiteral("plane"), {plane});
        }
        number(QStringLiteral("width"), envelope.value(QStringLiteral("width")).toDouble(), " mm");
        number(QStringLiteral("height"), envelope.value(QStringLiteral("height")).toDouble(), " mm");
      } else if (type == QStringLiteral("face")) {
        const SelectionItem face = itemOf(envelope.value(QStringLiteral("face")), context);
        if (face.isValid()) {
          envelopes.append(face);
        }
      } else if (type == QStringLiteral("sketch")) {
        SelectionItem sketch;
        sketch.kind = SelectKind::Sketch;
        sketch.owner = envelope.value(QStringLiteral("sketch")).toVariant().toString();
        sketch.name = sketch.owner;
        envelopes.append(sketch);
      }
    }
    state.setItems(QStringLiteral("envelopes"), envelopes);
    state.setChoice(QStringLiteral("solver"), feature.value(QStringLiteral("solver")).toString(QStringLiteral("true_shape")));
    state.setChoice(QStringLiteral("rotation"), feature.value(QStringLiteral("rotation")).toString(QStringLiteral("all")));
    number(QStringLiteral("spacing"), feature.value(QStringLiteral("spacing")).toDouble(), " mm");
    number(QStringLiteral("frame"), feature.value(QStringLiteral("frame")).toDouble(), " mm");
    for (const char* flag : {"copies", "partial", "part_in_part", "flip"}) {
      state.setChecked(QString::fromLatin1(flag), feature.value(QString::fromLatin1(flag)).toBool());
    }
    state.setChoice(QStringLiteral("grain"), feature.value(QStringLiteral("grain")).toString(QStringLiteral("none")));
  };

  def.describe = [](const CommandState& state, const CommandContext&) {
    return QStringLiteral("Arranged %1 component(s)").arg(state.rows(kObjects));
  };
  return def;
}

} // namespace mitcad::cmd
