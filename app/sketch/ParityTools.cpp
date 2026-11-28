// SPDX-License-Identifier: AGPL-3.0-or-later
// PureCAD: sketch tools from SolidCraft's Create and Modify menus that build
// on the model's existing commands: Edge Center Rectangle, Divide Curve,
// Fit Spline Within Tolerance, Merge Lines and Transform.

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

#include <QJsonArray>
#include <QObject>
#include <QRegularExpression>
#include <QtLogging>

#include "SketchController.hpp"
#include "SketchTool.hpp"
#include "ToolSupport.hpp"

namespace mitcad::sketch {

namespace {

using Style = ToolPreview::Style;

void refuseOp(SketchController& c, SketchOp& op, const QString& what) {
  const QString reason = op.error();
  op.rollback();
  c.error(QObject::tr("%1 not done: %2").arg(what, reason));
}

// ---------------------------------------------------------------------------
// Edge Center Rectangle: the middle of one side, then a corner. The side
// runs level through the first click; a point there is held at its middle.

class EdgeCenterRectangleTool : public SketchTool {
public:
  using SketchTool::SketchTool;

  QString name() const override { return QObject::tr("Edge Center Rectangle"); }

  void start() override {
    m_first.reset();
    m_c.hint(QObject::tr("%1: click the middle of a side.").arg(name()));
  }

  void move(const Snap& snap) override { m_snap = snap; }

  void press(const Snap& snap) override {
    if (!m_first) {
      m_first = snap;
      m_c.hint(QObject::tr("%1: click a corner.").arg(name()));
      return;
    }
    commit(snap);
  }

  bool cancel() override {
    if (!m_first) return false;
    start();
    return true;
  }

  void paint(ToolPreview& preview) const override {
    if (!m_first) return;
    const auto corners = cornersTo(m_snap.at);
    preview.add({corners[0], corners[1], corners[2], corners[3]}, Style::Draw, true);
    preview.points = {m_first->at};
  }

private:
  std::array<V2, 4> cornersTo(const V2& corner) const {
    const V2 m = m_first->at;
    const double half = std::abs(corner.x - m.x);
    return {V2{m.x - half, m.y}, V2{m.x + half, m.y}, V2{m.x + half, corner.y}, V2{m.x - half, corner.y}};
  }

  void commit(const Snap& snap) {
    const auto corners = cornersTo(snap.at);
    if (dist(corners[0], corners[1]) < 1e-9 || std::abs(corners[2].y - corners[1].y) < 1e-9) {
      m_c.hint(QObject::tr("%1: the corner must be off the side's line and to one side.").arg(name()));
      return;
    }
    SketchOp op(m_c);
    QJsonObject cmd = op.command(QStringLiteral("sketch.rectangle"));
    cmd.insert(QStringLiteral("mode"), QStringLiteral("two_point"));
    Snap a;
    a.at = corners[0];
    cmd.insert(QStringLiteral("a"), op.pointInput(a));
    cmd.insert(QStringLiteral("b"), op.pointInput(snap));
    cmd.insert(QStringLiteral("construction"), m_c.construction());
    QJsonObject result;
    if (!op.run(cmd, &result)) {
      refuseOp(m_c, op, name());
      start();
      return;
    }
    // The side through the first click: the line whose middle is there.
    QString side;
    double best = 1e300;
    QStringList sides = made(result);
    for (const QJsonValue& id : result.value(QStringLiteral("curves")).toArray()) {
      sides << id.toString();
    }
    for (const QString& id : sides) {
      if (const CurveData* curve = op.model().curve(id)) {
        const double d = dist(curve->curve.middle(), m_first->at);
        if (curve->curve.type == Curve2::Type::Line && d < best) {
          best = d;
          side = curve->id;
        }
      }
    }
    if (!side.isEmpty()) {
      QJsonObject point = op.command(QStringLiteral("sketch.add_point"));
      const QJsonValue at = op.pointInput(*m_first);
      QString middle = at.isString() ? at.toString() : QString();
      if (middle.isEmpty()) {
        point.insert(QStringLiteral("at"), xy(m_first->at));
        QJsonObject added;
        if (op.run(point, &added)) {
          middle = pointNear(op.model(), added, m_first->at);
        }
      }
      if (!middle.isEmpty()) {
        op.addConstraint({{QStringLiteral("type"), QStringLiteral("midpoint")},
                          {QStringLiteral("point"), middle},
                          {QStringLiteral("curve"), side}});
      }
    }
    op.commit();
    qDebug().noquote() << QStringLiteral("%1 from %2 to %3").arg(name(), text(m_first->at), text(snap.at));
    start();
  }

  std::optional<Snap> m_first;
  Snap m_snap;
};

// ---------------------------------------------------------------------------
// Divide Curve: an open curve split into equal lengths (Count field).

class DivideCurveTool : public SketchTool {
public:
  using SketchTool::SketchTool;

  QString name() const override { return QObject::tr("Divide Curve"); }

  void start() override {
    m_c.setFields({{QStringLiteral("count"), QObject::tr("Pieces"), FieldSpec::Kind::Count, 2.0}});
    m_c.setLive(QStringLiteral("count"), 2);
    m_c.hint(QObject::tr("%1: type the number of pieces and click an open curve.").arg(name()));
  }

  bool snaps() const override { return false; }

  void move(const Snap& snap) override { m_hover = m_c.entityAt(snap.screen, PickCurves); m_c.setHover(m_hover); }

  void press(const Snap& snap) override {
    const CurveData* curve = m_c.model().curve(m_c.entityAt(snap.screen, PickCurves));
    if (curve == nullptr) return;
    if (curve->curve.isClosed() || curve->closed) {
      m_c.hint(QObject::tr("%1: a closed curve has no ends; break it first.").arg(name()));
      return;
    }
    const int count = std::max(2, static_cast<int>(m_c.fieldValue(QStringLiteral("count")).value_or(2)));
    const std::vector<V2> cuts = divisions(curve->curve, count);
    SketchOp op(m_c);
    // From the far end back: the curve keeps the first piece each time
    // (`made` lists it first), so it is split again at the next cut.
    for (auto it = cuts.rbegin(); it != cuts.rend(); ++it) {
      QJsonObject cmd = op.command(QStringLiteral("sketch.break"));
      cmd.insert(QStringLiteral("curve"), curve->id);
      cmd.insert(QStringLiteral("at"), xy(*it));
      cmd.insert(QStringLiteral("mode"), QStringLiteral("point"));
      if (!op.run(cmd)) {
        refuseOp(m_c, op, name());
        return;
      }
    }
    op.commit();
    qDebug().noquote() << QStringLiteral("%1 %2 into %3").arg(name(), curve->id).arg(count);
  }

  void paint(ToolPreview& preview) const override {
    const CurveData* curve = m_c.model().curve(m_hover);
    if (curve == nullptr || curve->curve.isClosed()) return;
    preview.curve(curve->curve, 2.0 * m_c.pixel(), Style::Highlight);
    const int count = std::max(2, static_cast<int>(m_c.fieldValue(QStringLiteral("count")).value_or(2)));
    preview.points = divisions(curve->curve, count);
  }

private:
  // The points that cut the curve into `count` pieces of equal length.
  static std::vector<V2> divisions(const Curve2& curve, int count) {
    const int samples = 400;
    std::vector<double> ts(samples + 1);
    std::vector<double> lengths(samples + 1, 0.0);
    for (int i = 0; i <= samples; ++i) {
      ts[i] = curve.t0() + (curve.t1() - curve.t0()) * i / samples;
      if (i > 0) lengths[i] = lengths[i - 1] + dist(curve.at(ts[i - 1]), curve.at(ts[i]));
    }
    std::vector<V2> out;
    for (int k = 1; k < count; ++k) {
      const double want = lengths.back() * k / count;
      const auto it = std::lower_bound(lengths.begin(), lengths.end(), want);
      const auto i = static_cast<std::size_t>(std::max<std::ptrdiff_t>(1, it - lengths.begin()));
      const double span = lengths[i] - lengths[i - 1];
      const double f = span > 0 ? (want - lengths[i - 1]) / span : 0.0;
      out.push_back(curve.at(ts[i - 1] + (ts[i] - ts[i - 1]) * f));
    }
    return out;
  }

  QString m_hover;
};

// ---------------------------------------------------------------------------
// Fit Spline Within Tolerance: one fit point spline along picked curves,
// with as few fit points as keep it within the tolerance of them.

class FitSplineTool : public SketchTool {
public:
  using SketchTool::SketchTool;

  QString name() const override { return QObject::tr("Fit Spline Within Tolerance"); }

  void start() override {
    m_curves.clear();
    m_c.setFields({{QStringLiteral("tolerance"), QObject::tr("Tolerance"), FieldSpec::Kind::Length, 0.0, true}});
    m_c.setLive(QStringLiteral("tolerance"), 0.1);
    m_c.hint(QObject::tr("%1: click the curves in order (Tab: tolerance), then press Enter.").arg(name()));
  }

  bool snaps() const override { return false; }

  void move(const Snap& snap) override { m_c.setHover(m_c.entityAt(snap.screen, PickCurves)); }

  void press(const Snap& snap) override {
    const QString id = m_c.entityAt(snap.screen, PickCurves);
    if (id.isEmpty()) return;
    if (m_curves.contains(id)) m_curves.removeAll(id);
    else m_curves << id;
    m_c.setPicked(m_curves);
  }

  bool cancel() override {
    if (m_curves.isEmpty()) return false;
    m_curves.removeLast();
    m_c.setPicked(m_curves);
    return true;
  }

  bool confirm() override {
    if (m_curves.isEmpty()) return false;
    const std::vector<V2> fit = fitPoints();
    if (fit.size() < 2) {
      m_c.hint(QObject::tr("%1: the curves give no spline.").arg(name()));
      return true;
    }
    SketchOp op(m_c);
    QJsonObject cmd = op.command(QStringLiteral("sketch.spline"));
    QJsonArray points;
    for (const V2& p : fit) {
      Snap s;
      s.at = p;
      points.append(op.pointInput(s));
    }
    cmd.insert(QStringLiteral("points"), points);
    cmd.insert(QStringLiteral("construction"), m_c.construction());
    QJsonObject result;
    if (!op.run(cmd, &result)) {
      refuseOp(m_c, op, name());
      return true;
    }
    op.commit();
    qDebug().noquote() << QStringLiteral("%1 %2 through %3 points along %4")
                              .arg(name(), made(result).value(0))
                              .arg(fit.size())
                              .arg(m_curves.join(QStringLiteral(", ")));
    m_curves.clear();
    m_c.setPicked({});
    return true;
  }

  void paint(ToolPreview& preview) const override {
    if (m_curves.isEmpty()) return;
    const std::vector<V2> fit = fitPoints();
    preview.add(fit, Style::Draw);
    preview.points = fit;
  }

private:
  // The picked curves sampled end to end (each turned to follow on from
  // the one before), then thinned to the points that keep every sample
  // within the tolerance (Douglas-Peucker).
  std::vector<V2> fitPoints() const {
    std::vector<V2> chain;
    for (const QString& id : m_curves) {
      const CurveData* curve = m_c.model().curve(id);
      if (curve == nullptr) continue;
      std::vector<V2> part = curve->curve.sample(std::max(0.05, 2.0 * m_c.pixel()));
      if (!chain.empty() && !part.empty() && dist(chain.back(), part.back()) < dist(chain.back(), part.front())) {
        std::reverse(part.begin(), part.end());
      }
      if (!chain.empty() && !part.empty() && dist(chain.back(), part.front()) < 1e-6) part.erase(part.begin());
      chain.insert(chain.end(), part.begin(), part.end());
    }
    if (chain.size() < 2) return chain;
    const double tolerance = std::max(1e-4, m_c.fieldValue(QStringLiteral("tolerance")).value_or(0.1));
    std::vector<bool> keep(chain.size(), false);
    keep.front() = keep.back() = true;
    std::vector<std::pair<std::size_t, std::size_t>> spans{{0, chain.size() - 1}};
    while (!spans.empty()) {
      const auto [a, b] = spans.back();
      spans.pop_back();
      double worst = 0.0;
      std::size_t at = a;
      const Curve2 chord = Curve2::line(chain[a], chain[b]);
      for (std::size_t i = a + 1; i < b; ++i) {
        const double d = chord.distanceTo(chain[i]);
        if (d > worst) {
          worst = d;
          at = i;
        }
      }
      // A spline bends between its points: a quarter of the tolerance for
      // the chords keeps the curve itself within it.
      if (worst > tolerance / 4.0 && at > a) {
        keep[at] = true;
        spans.push_back({a, at});
        spans.push_back({at, b});
      }
    }
    std::vector<V2> out;
    for (std::size_t i = 0; i < chain.size(); ++i) {
      if (keep[i]) out.push_back(chain[i]);
    }
    return out;
  }

  QStringList m_curves;
};

// ---------------------------------------------------------------------------
// Merge Lines: two lines that meet end to end along one direction become
// one line from the far end of the first to the far end of the second.

class MergeLinesTool : public SketchTool {
public:
  using SketchTool::SketchTool;

  QString name() const override { return QObject::tr("Merge Lines"); }

  void start() override {
    m_first.clear();
    m_c.hint(QObject::tr("%1: click the first line.").arg(name()));
  }

  bool snaps() const override { return false; }

  void move(const Snap& snap) override { m_c.setHover(line(m_c.entityAt(snap.screen, PickCurves))); }

  void press(const Snap& snap) override {
    const QString id = line(m_c.entityAt(snap.screen, PickCurves));
    if (id.isEmpty() || id == m_first) return;
    if (m_first.isEmpty()) {
      m_first = id;
      m_c.setPicked({id});
      m_c.hint(QObject::tr("%1: click the line that continues it.").arg(name()));
      return;
    }
    merge(m_first, id);
    m_c.setPicked({});
    start();
  }

  bool cancel() override {
    if (m_first.isEmpty()) return false;
    m_c.setPicked({});
    start();
    return true;
  }

private:
  QString line(const QString& id) const {
    const CurveData* curve = m_c.model().curve(id);
    return curve != nullptr && curve->curve.type == Curve2::Type::Line && !curve->reference ? id : QString();
  }

  void merge(const QString& a, const QString& b) {
    const CurveData* first = m_c.model().curve(a);
    const CurveData* second = m_c.model().curve(b);
    if (first == nullptr || second == nullptr) return;
    // The shared end, and the far ends.
    QString shared, farA, farB;
    for (const auto& [x, y] : {std::pair{first->start, second->start}, std::pair{first->start, second->end},
                               std::pair{first->end, second->start}, std::pair{first->end, second->end}}) {
      if (!x.isEmpty() && x == y) shared = x;
    }
    if (shared.isEmpty()) {
      m_c.hint(QObject::tr("%1: the lines must share an end.").arg(name()));
      return;
    }
    farA = first->start == shared ? first->end : first->start;
    farB = second->start == shared ? second->end : second->start;
    const V2 da = unit(first->curve.b - first->curve.a);
    const V2 db = unit(second->curve.b - second->curve.a);
    if (std::abs(cross(da, db)) > 1e-6) {
      m_c.hint(QObject::tr("%1: the lines must run along one direction.").arg(name()));
      return;
    }
    SketchOp op(m_c);
    QJsonObject cmd = op.command(QStringLiteral("sketch.add_line"));
    cmd.insert(QStringLiteral("start"), farA);
    cmd.insert(QStringLiteral("end"), farB);
    cmd.insert(QStringLiteral("construction"), first->construction && second->construction);
    QJsonObject result;
    if (!op.run(cmd, &result)) {
      refuseOp(m_c, op, name());
      return;
    }
    QJsonObject remove = op.command(QStringLiteral("sketch.remove"));
    remove.insert(QStringLiteral("items"), QJsonArray{a, b});
    if (!op.run(remove)) {
      refuseOp(m_c, op, name());
      return;
    }
    op.commit();
    qDebug().noquote() << QStringLiteral("%1 %2 and %3 into %4").arg(name(), a, b, made(result).value(0));
  }

  QString m_first;
};

// ---------------------------------------------------------------------------
// Transform (G): the selected geometry moved from a base point to a target,
// turned by the Angle and scaled by the Scale about the target, in one
// step.

class TransformTool : public SketchTool {
public:
  using SketchTool::SketchTool;

  QString name() const override { return QObject::tr("Transform"); }

  void start() override {
    m_entities.clear();
    for (const SelectionItem& item : m_c.host().selection()) {
      if (item.owner == m_c.uid() && (m_c.model().curve(item.name) != nullptr || m_c.model().point(item.name))) {
        m_entities << item.name;
      }
    }
    m_base.reset();
    m_c.setFields({{QStringLiteral("angle"), QObject::tr("Angle"), FieldSpec::Kind::Angle},
                   {QStringLiteral("scale"), QObject::tr("Scale"), FieldSpec::Kind::Ratio, 0.0, true}});
    m_c.setLive(QStringLiteral("angle"), 0.0);
    m_c.setLive(QStringLiteral("scale"), 1.0);
    m_c.hint(m_entities.isEmpty() ? QObject::tr("%1: select the geometry first, then start Transform.").arg(name())
                                  : QObject::tr("%1: click the base point (Tab: angle, scale).").arg(name()));
  }

  void move(const Snap& snap) override { m_snap = snap; }

  void press(const Snap& snap) override {
    if (m_entities.isEmpty()) return;
    if (!m_base) {
      m_base = snap.at;
      m_c.hint(QObject::tr("%1: click where the base point goes, or press Enter to keep it.").arg(name()));
      return;
    }
    apply(snap.at);
  }

  bool confirm() override {
    if (!m_base) return false;
    apply(*m_base);
    return true;
  }

  bool cancel() override {
    if (!m_base) return false;
    m_base.reset();
    m_c.hint(QObject::tr("%1: click the base point (Tab: angle, scale).").arg(name()));
    return true;
  }

  void paint(ToolPreview& preview) const override {
    if (!m_base) return;
    const V2 to = m_snap.at;
    preview.line(*m_base, to, Style::Guide);
    const double angle = m_c.fieldValue(QStringLiteral("angle")).value_or(0.0);
    const double scale = m_c.fieldValue(QStringLiteral("scale")).value_or(1.0);
    for (const QString& id : m_entities) {
      const CurveData* curve = m_c.model().curve(id);
      if (curve == nullptr) continue;
      std::vector<V2> path = curve->curve.sample(2.0 * m_c.pixel());
      for (V2& p : path) {
        const V2 moved = p + (to - *m_base) - to;
        p = to + V2{moved.x * std::cos(angle) - moved.y * std::sin(angle),
                    moved.x * std::sin(angle) + moved.y * std::cos(angle)} * scale;
      }
      preview.add(path, Style::Draw, curve->curve.isClosed());
    }
  }

private:
  void apply(const V2& to) {
    const double angle = m_c.fieldValue(QStringLiteral("angle")).value_or(0.0);
    const double scale = m_c.fieldValue(QStringLiteral("scale")).value_or(1.0);
    if (scale <= 0.0) {
      m_c.hint(QObject::tr("%1: the scale must be greater than zero.").arg(name()));
      return;
    }
    SketchOp op(m_c);
    const QJsonArray entities = QJsonArray::fromStringList(m_entities);
    if (dist(to, *m_base) > 1e-9) {
      QJsonObject move = op.command(QStringLiteral("sketch.move"));
      move.insert(QStringLiteral("entities"), entities);
      move.insert(QStringLiteral("by"), xy(to - *m_base));
      if (!op.run(move)) return refuseOp(m_c, op, name());
    }
    if (std::abs(angle) > 1e-12) {
      QJsonObject turn = op.command(QStringLiteral("sketch.move"));
      turn.insert(QStringLiteral("entities"), entities);
      turn.insert(QStringLiteral("rotate"),
                  QJsonObject{{QStringLiteral("center"), xy(to)}, {QStringLiteral("angle"), angle}});
      if (!op.run(turn)) return refuseOp(m_c, op, name());
    }
    if (std::abs(scale - 1.0) > 1e-12) {
      QJsonObject grow = op.command(QStringLiteral("sketch.scale"));
      grow.insert(QStringLiteral("entities"), entities);
      grow.insert(QStringLiteral("factor"), scale);
      grow.insert(QStringLiteral("center"), xy(to));
      if (!op.run(grow)) return refuseOp(m_c, op, name());
    }
    op.commit();
    qDebug().noquote() << QStringLiteral("%1 %2 by %3, %4 rad, x%5")
                              .arg(name(), m_entities.join(QStringLiteral(", ")), text(to - *m_base))
                              .arg(angle)
                              .arg(scale);
    m_base.reset();
    m_c.hint(QObject::tr("%1: click the base point for another step, or Esc.").arg(name()));
  }

  QStringList m_entities;
  std::optional<V2> m_base;
  Snap m_snap;
};

// ---------------------------------------------------------------------------
// Insert Airfoil: a NACA four-digit section (its code typed, 2412 by
// default) with its leading edge where you click, its chord along the x
// axis as long as typed: a fit point spline from the trailing edge over the
// top round the nose and back under it, closed by a line at the trailing
// edge.

class AirfoilTool : public SketchTool {
public:
  using SketchTool::SketchTool;

  QString name() const override { return QObject::tr("Insert Airfoil"); }

  void start() override {
    m_c.setFields({{QStringLiteral("code"), QObject::tr("NACA"), FieldSpec::Kind::Text},
                   {QStringLiteral("chord"), QObject::tr("Chord"), FieldSpec::Kind::Length, 0.0, true},
                   {QStringLiteral("angle"), QObject::tr("Angle"), FieldSpec::Kind::Angle}});
    m_c.setLive(QStringLiteral("chord"), 100.0);
    m_c.setLive(QStringLiteral("angle"), 0.0);
    m_c.hint(QObject::tr("%1: type the four-digit NACA code and the chord (Tab), then click the leading edge.")
                 .arg(name()));
  }

  void move(const Snap& snap) override { m_snap = snap; }

  void press(const Snap& snap) override {
    QString why;
    const std::vector<V2> outline = points(snap.at, &why);
    if (outline.empty()) {
      m_c.hint(QObject::tr("%1: %2.").arg(name(), why));
      return;
    }
    SketchOp op(m_c);
    QJsonObject cmd = op.command(QStringLiteral("sketch.spline"));
    QJsonArray fit;
    for (std::size_t i = 0; i < outline.size(); ++i) {
      Snap at;
      at.at = outline[i];
      fit.append(i == outline.size() / 2 ? op.pointInput(snap) : op.pointInput(at));
    }
    cmd.insert(QStringLiteral("points"), fit);
    cmd.insert(QStringLiteral("construction"), m_c.construction());
    QJsonObject result;
    if (!op.run(cmd, &result)) return refuseOp(m_c, op, name());
    const CurveData* spline = op.model().curve(made(result).value(0));
    if (spline != nullptr && !spline->start.isEmpty() && !spline->end.isEmpty()) {
      QJsonObject edge = op.command(QStringLiteral("sketch.add_line"));
      edge.insert(QStringLiteral("start"), spline->end);
      edge.insert(QStringLiteral("end"), spline->start);
      edge.insert(QStringLiteral("construction"), m_c.construction());
      if (!op.run(edge)) return refuseOp(m_c, op, name());
    }
    op.commit();
    qDebug().noquote() << QStringLiteral("%1 NACA %2 at %3").arg(name(), code(), text(snap.at));
  }

  void paint(ToolPreview& preview) const override {
    QString why;
    std::vector<V2> outline = points(m_snap.at, &why);
    if (outline.empty()) return;
    preview.add(outline, Style::Draw, true);
  }

private:
  QString code() const {
    const QString typed = m_c.fieldText(QStringLiteral("code")).trimmed();
    return typed.isEmpty() ? QStringLiteral("2412") : typed;
  }

  // The section's fit points, cosine spaced: trailing edge, top, nose (the
  // middle one), bottom, trailing edge. Empty, with `why`, for a bad code.
  std::vector<V2> points(const V2& nose, QString* why) const {
    const QString naca = code();
    static const QRegularExpression digits(QStringLiteral("^\\d{4}$"));
    if (!digits.match(naca).hasMatch()) {
      *why = QObject::tr("a NACA four-digit code is four digits, such as 2412");
      return {};
    }
    const double m = naca.mid(0, 1).toDouble() / 100.0;
    const double p = naca.mid(1, 1).toDouble() / 10.0;
    const double t = naca.mid(2, 2).toDouble() / 100.0;
    if (t <= 0.0) {
      *why = QObject::tr("the thickness (the last two digits) must be more than zero");
      return {};
    }
    if (m > 0.0 && p <= 0.0) {
      *why = QObject::tr("a cambered section needs the camber's place (the second digit)");
      return {};
    }
    const double chord = m_c.fieldValue(QStringLiteral("chord")).value_or(100.0);
    const double angle = m_c.fieldValue(QStringLiteral("angle")).value_or(0.0);
    const int n = 16;
    std::vector<V2> top, bottom;
    for (int i = 0; i <= n; ++i) {
      const double x = 0.5 * (1.0 - std::cos(3.14159265358979323846 * i / n));
      const double yt = 5.0 * t *
                        (0.2969 * std::sqrt(x) - 0.1260 * x - 0.3516 * x * x + 0.2843 * x * x * x -
                         0.1015 * x * x * x * x);
      double yc = 0.0, slope = 0.0;
      if (m > 0.0) {
        if (x < p) {
          yc = m / (p * p) * (2 * p * x - x * x);
          slope = 2 * m / (p * p) * (p - x);
        } else {
          yc = m / ((1 - p) * (1 - p)) * ((1 - 2 * p) + 2 * p * x - x * x);
          slope = 2 * m / ((1 - p) * (1 - p)) * (p - x);
        }
      }
      const double theta = std::atan(slope);
      top.push_back({x - yt * std::sin(theta), yc + yt * std::cos(theta)});
      bottom.push_back({x + yt * std::sin(theta), yc - yt * std::cos(theta)});
    }
    std::vector<V2> out(top.rbegin(), top.rend()); // trailing edge to nose
    out.insert(out.end(), bottom.begin() + 1, bottom.end());
    const double c = std::cos(angle), s = std::sin(angle);
    for (V2& q : out) {
      q = nose + V2{q.x * c * chord - q.y * s * chord, q.x * s * chord + q.y * c * chord};
    }
    return out;
  }

  Snap m_snap;
};

} // namespace

std::unique_ptr<SketchTool> airfoilTool(SketchController& c) { return std::make_unique<AirfoilTool>(c); }

std::unique_ptr<SketchTool> edgeCenterRectangleTool(SketchController& c) {
  return std::make_unique<EdgeCenterRectangleTool>(c);
}
std::unique_ptr<SketchTool> divideCurveTool(SketchController& c) { return std::make_unique<DivideCurveTool>(c); }
std::unique_ptr<SketchTool> fitSplineTool(SketchController& c) { return std::make_unique<FitSplineTool>(c); }
std::unique_ptr<SketchTool> mergeLinesTool(SketchController& c) { return std::make_unique<MergeLinesTool>(c); }
std::unique_ptr<SketchTool> transformTool(SketchController& c) { return std::make_unique<TransformTool>(c); }

} // namespace mitcad::sketch
