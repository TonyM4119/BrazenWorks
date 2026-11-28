// SPDX-License-Identifier: AGPL-3.0-or-later
// PureCAD: SolidCraft's Sketch Report (Inspect) and Sketch Constrainer
// (Constrain), and the Polygon constraint. The report lists what the
// sketch holds and what may be wrong with it (open ends, curves lying on
// one another, curves of no length, redundant and conflicting constraints)
// and selects the places it names; the constrainer shows the degrees of
// freedom and what is still free, with the commands that take it away.

#include "SketchReport.hpp"

#include <algorithm>
#include <cmath>
#include <map>

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGuiApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QtLogging>

#include "SketchController.hpp"
#include "SketchModel.hpp"
#include "ToolSupport.hpp"

namespace mitcad::sketch {

namespace {

struct Findings {
  QStringList openEnds;     // points only one curve ends at, on nothing else
  QStringList overlapping;  // curves lying on an earlier one
  QStringList zeroLength;   // curves of no length
  QStringList free;         // curves and points not fully constrained
};

bool coincidentCurves(const Curve2& a, const Curve2& b, double tol) {
  if (a.type != b.type) return false;
  switch (a.type) {
  case Curve2::Type::Line:
    return (dist(a.a, b.a) < tol && dist(a.b, b.b) < tol) || (dist(a.a, b.b) < tol && dist(a.b, b.a) < tol);
  case Curve2::Type::Circle: return dist(a.center, b.center) < tol && std::abs(a.radius - b.radius) < tol;
  case Curve2::Type::Arc:
    return dist(a.center, b.center) < tol && std::abs(a.radius - b.radius) < tol &&
           dist(a.startPoint(), b.startPoint()) < tol && dist(a.endPoint(), b.endPoint()) < tol;
  default: {
    const std::vector<V2> pa = a.sample(std::max(tol, 0.5));
    for (const V2& p : pa) {
      if (b.distanceTo(p) > tol) return false;
    }
    return !pa.empty();
  }
  }
}

Findings examine(const SketchModel& model) {
  Findings out;
  const double tol = 1e-6;
  std::map<QString, int> ends;
  for (const CurveData& curve : model.curves) {
    if (curve.reference || !curve.axis.isEmpty()) continue;
    for (const QString& end : {curve.start, curve.end}) {
      if (!end.isEmpty()) ++ends[end];
    }
    if (curve.curve.isOpen() && dist(curve.curve.startPoint(), curve.curve.endPoint()) < tol &&
        curve.curve.type == Curve2::Type::Line) {
      out.zeroLength << curve.id;
    }
    if (!curve.constrained) out.free << curve.id;
  }
  // A point on another curve (a constraint holds it there) is no open end.
  std::map<QString, bool> held;
  for (const ConstraintData& constraint : model.constraints) {
    if (constraint.type == QStringLiteral("coincident") || constraint.type == QStringLiteral("midpoint")) {
      for (const QString& ref : constraint.refs) held[ref] = true;
    }
  }
  for (const auto& [point, count] : ends) {
    if (count == 1 && !held.count(point)) {
      const PointData* data = model.point(point);
      if (data != nullptr && !data->construction) out.openEnds << point;
    }
  }
  for (std::size_t i = 0; i < model.curves.size(); ++i) {
    for (std::size_t j = 0; j < i; ++j) {
      const CurveData& a = model.curves[i];
      const CurveData& b = model.curves[j];
      if (a.reference || b.reference || !a.axis.isEmpty() || !b.axis.isEmpty()) continue;
      if (coincidentCurves(a.curve, b.curve, 1e-4)) {
        out.overlapping << a.id;
        break;
      }
    }
  }
  for (const PointData& point : model.points) {
    if (!point.constrained && !point.reference && point.axis.isEmpty()) out.free << point.id;
  }
  return out;
}

QString row(const QString& label, const QString& value) {
  return QStringLiteral("<tr><td style='padding-right:16px'>%1</td><td><b>%2</b></td></tr>")
      .arg(label.toHtmlEscaped(), value.toHtmlEscaped());
}

QString listed(const QStringList& ids) {
  if (ids.isEmpty()) return QObject::tr("none");
  QStringList shown = ids.mid(0, 12);
  QString text = shown.join(QStringLiteral(", "));
  if (ids.size() > shown.size()) text += QObject::tr(" and %n more", nullptr, static_cast<int>(ids.size() - shown.size()));
  return text;
}

QString reportHtml(const SketchModel& model, const Findings& f, bool constrainer) {
  std::map<QString, int> constraintTypes;
  int inactive = 0;
  for (const ConstraintData& constraint : model.constraints) {
    ++constraintTypes[constraint.type];
    if (!constraint.active) ++inactive;
  }
  int driving = 0, driven = 0;
  for (const DimensionData& dimension : model.dimensions) {
    (dimension.driven ? driven : driving)++;
  }
  int construction = 0;
  for (const CurveData& curve : model.curves) {
    if (curve.construction) ++construction;
  }
  QString html = QStringLiteral("<h3>%1</h3><table>").arg(model.name.toHtmlEscaped());
  html += row(QObject::tr("State"), !model.solved ? QObject::tr("does not solve: %1").arg(model.error)
                                    : model.dof == 0 ? QObject::tr("fully constrained")
                                                     : QObject::tr("%n degree(s) of freedom", nullptr, model.dof));
  if (!constrainer) {
    html += row(QObject::tr("Curves"), QObject::tr("%1 (%2 construction)").arg(model.curves.size()).arg(construction));
    html += row(QObject::tr("Points"), QString::number(model.points.size()));
    html += row(QObject::tr("Texts"), QString::number(model.texts.size()));
    html += row(QObject::tr("Constraints"), QObject::tr("%1 (%2 inactive)").arg(model.constraints.size()).arg(inactive));
    QStringList types;
    for (const auto& [type, count] : constraintTypes) types << QStringLiteral("%1 %2").arg(type).arg(count);
    if (!types.isEmpty()) html += row(QString(), types.join(QStringLiteral(", ")));
    html += row(QObject::tr("Dimensions"), QObject::tr("%1 driving, %2 driven").arg(driving).arg(driven));
    html += row(QObject::tr("Projected"), QString::number(model.projections.size()));
    html += row(QObject::tr("Open ends"), listed(f.openEnds));
    html += row(QObject::tr("Curves on one another"), listed(f.overlapping));
    html += row(QObject::tr("Curves of no length"), listed(f.zeroLength));
  }
  html += row(QObject::tr("Redundant"), listed(model.redundant));
  QStringList conflicts;
  for (const QStringList& conflict : model.conflicts) conflicts << conflict.join(QStringLiteral("+"));
  html += row(QObject::tr("In conflict"), listed(conflicts));
  html += row(QObject::tr("Not fully constrained"), listed(f.free));
  if (!model.warnings.isEmpty()) html += row(QObject::tr("Warnings"), model.warnings.join(QStringLiteral("; ")));
  html += QStringLiteral("</table>");
  return html;
}

} // namespace

void showSketchReport(SketchController& c, bool constrainer) {
  const SketchModel& model = c.model();
  const Findings findings = examine(model);
  auto* dialog = new QDialog(QApplication::activeWindow());
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setObjectName(constrainer ? QStringLiteral("sketchConstrainer") : QStringLiteral("sketchReport"));
  dialog->setWindowTitle(constrainer ? QObject::tr("Sketch Constrainer") : QObject::tr("Sketch Report"));
  auto* column = new QVBoxLayout(dialog);
  auto* text = new QTextBrowser;
  text->setHtml(reportHtml(model, findings, constrainer));
  text->setMinimumSize(420, constrainer ? 200 : 320);
  column->addWidget(text);
  auto* actions = new QHBoxLayout;
  const QString uid = c.uid();
  // The window outlives this call: it holds the controller by pointer.
  SketchController* controller = &c;
  // Selects these sketch items in the view (and the browser).
  const auto selectButton = [controller, actions, dialog, uid](const QString& label, const QStringList& ids,
                                                                SelectKind kind) {
    auto* button = new QPushButton(label);
    button->setEnabled(!ids.isEmpty());
    QObject::connect(button, &QPushButton::clicked, dialog, [controller, ids, kind, uid] {
      Selection items;
      for (const QString& id : ids) {
        SelectionItem item;
        item.kind = id.startsWith(QLatin1Char('p')) ? SelectKind::SketchPoint : kind;
        item.owner = uid;
        item.name = id;
        items.append(item);
      }
      controller->host().setSelection(items);
    });
    actions->addWidget(button);
  };
  if (constrainer) {
    selectButton(QObject::tr("Select Free Geometry"), findings.free, SelectKind::SketchCurve);
    for (const auto& [id, label] : {std::pair{QStringLiteral("sketch.auto_constrain"), QObject::tr("Auto Constrain")},
                                    std::pair{QStringLiteral("sketch.auto_constrain_datum"),
                                              QObject::tr("AutoConstrain from Datum")},
                                    std::pair{QStringLiteral("sketch.show_unconstrained"),
                                              QObject::tr("Show Unconstrained")}}) {
      auto* button = new QPushButton(label);
      QObject::connect(button, &QPushButton::clicked, dialog, [controller, dialog, commandId = id] {
        dialog->close();
        controller->host().trigger(commandId);
      });
      actions->addWidget(button);
    }
  } else {
    selectButton(QObject::tr("Select Open Ends"), findings.openEnds, SelectKind::SketchPoint);
    selectButton(QObject::tr("Select Overlapping"), findings.overlapping, SelectKind::SketchCurve);
    auto* copy = new QPushButton(QObject::tr("Copy"));
    QObject::connect(copy, &QPushButton::clicked, dialog,
                     [text] { QGuiApplication::clipboard()->setText(text->toPlainText()); });
    actions->addWidget(copy);
  }
  actions->addStretch(1);
  column->addLayout(actions);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
  column->addWidget(buttons);
  qDebug().noquote() << QStringLiteral("%1 of %2: dof %3, open ends %4, overlapping %5, free %6")
                            .arg(constrainer ? QStringLiteral("Sketch Constrainer") : QStringLiteral("Sketch Report"),
                                 model.name)
                            .arg(model.dof)
                            .arg(findings.openEnds.join(QStringLiteral(",")), findings.overlapping.join(QStringLiteral(",")),
                                 findings.free.join(QStringLiteral(",")));
  dialog->show();
}

bool polygonConstraint(SketchController& c) {
  const SketchModel& model = c.model();
  QStringList lines;
  QStringList vertices;
  for (const SelectionItem& item : c.host().selection()) {
    const CurveData* curve = item.owner == c.uid() ? model.curve(item.name) : nullptr;
    if (curve == nullptr || curve->curve.type != Curve2::Type::Line) continue;
    lines << curve->id;
    for (const QString& end : {curve->start, curve->end}) {
      if (!end.isEmpty() && !vertices.contains(end)) vertices << end;
    }
  }
  // A closed chain: as many corners as sides, at least three.
  if (lines.size() < 3 || vertices.size() != lines.size()) {
    c.error(QObject::tr("Polygon: select the lines of one closed outline (three or more)."));
    return false;
  }
  V2 middle{0, 0};
  for (const QString& id : vertices) middle = middle + *model.pointAt(id);
  middle = middle / static_cast<double>(vertices.size());
  double radius = 0.0;
  for (const QString& id : vertices) radius += dist(*model.pointAt(id), middle);
  radius /= static_cast<double>(vertices.size());
  SketchOp op(c);
  QJsonObject circle = op.command(QStringLiteral("sketch.circle"));
  circle.insert(QStringLiteral("mode"), QStringLiteral("center"));
  circle.insert(QStringLiteral("center"), xy(middle));
  circle.insert(QStringLiteral("radius"), radius);
  circle.insert(QStringLiteral("construction"), true);
  QJsonObject result;
  if (!op.run(circle, &result)) {
    const QString reason = op.error();
    op.rollback();
    c.error(QObject::tr("Polygon not added: %1").arg(reason));
    return false;
  }
  const QString ring = made(result).value(0);
  // Every corner on the circle and every side as long as the first: a
  // regular polygon.
  for (const QString& vertex : vertices) {
    op.addConstraint({{QStringLiteral("type"), QStringLiteral("coincident")},
                      {QStringLiteral("point"), vertex},
                      {QStringLiteral("entity"), ring}});
  }
  for (int i = 1; i < lines.size(); ++i) {
    op.addConstraint({{QStringLiteral("type"), QStringLiteral("equal")},
                      {QStringLiteral("a"), lines.first()},
                      {QStringLiteral("b"), lines[i]}});
  }
  if (!op.error().isEmpty()) {
    const QString reason = op.error();
    op.rollback();
    c.error(QObject::tr("Polygon not added: %1").arg(reason));
    return false;
  }
  op.commit();
  qDebug().noquote() << QStringLiteral("Polygon constraint on %1 with circle %2")
                            .arg(lines.join(QStringLiteral(", ")), ring);
  return true;
}

} // namespace mitcad::sketch
