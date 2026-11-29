// SPDX-License-Identifier: AGPL-3.0-or-later
// PureCAD: the construction line tools of SolidCraft's Create menu beyond
// Construction Line and Construction Ray: Horizontal, Vertical, at Angle,
// Parallel, Perpendicular, Tangent through External Point, Tangent at Curve
// Point, Common Tangent and Angle Bisector. Each makes an endless
// construction line (a far-reaching `sketch.add_line` in `midpoint` mode,
// as Construction Line) and holds it with the constraints its kind implies.

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

#include <QHash>
#include <QJsonArray>
#include <QObject>
#include <QtLogging>

#include "SketchController.hpp"
#include "SketchTool.hpp"
#include "ToolSupport.hpp"

namespace mitcad::sketch {

namespace {

using Style = ToolPreview::Style;

constexpr double kQuarterTurn = 1.5707963267948966;

bool isRound(const CurveData* curve) {
  return curve != nullptr && (curve->curve.type == Curve2::Type::Circle || curve->curve.type == Curve2::Type::Arc);
}

bool isLine(const CurveData* curve) { return curve != nullptr && curve->curve.type == Curve2::Type::Line; }

V2 perpendicular(const V2& d) { return V2{-d.y, d.x}; }

// The points where lines through `p` touch the circle (none when `p` is
// inside it).
std::vector<V2> tangentPoints(const V2& center, double radius, const V2& p) {
  const double d = dist(center, p);
  if (d <= radius + 1e-9) {
    return {};
  }
  const double base = angleOf(p - center);
  const double beta = std::acos(radius / d);
  return {center + polar(base + beta, radius), center + polar(base - beta, radius)};
}

struct Touch {
  V2 a, b; // where it touches the first and the second circle
};

// The lines touching both circles: the outer two and, for circles apart,
// the inner two.
std::vector<Touch> commonTangents(const V2& c1, double r1, const V2& c2, double r2) {
  std::vector<Touch> out;
  const V2 d = c2 - c1;
  const double length = norm(d);
  if (length <= 1e-9) {
    return out;
  }
  const V2 u = d / length;
  const V2 w = perpendicular(u);
  for (const double k : {1.0, -1.0}) {
    // n·x + c = 0 at distance r1 from c1 and k·r2 from c2 on the same side.
    const double q = (k * r2 - r1) / length;
    if (std::abs(q) > 1.0) {
      continue;
    }
    const double s = std::sqrt(std::max(0.0, 1.0 - q * q));
    for (const double sign : {1.0, -1.0}) {
      const V2 n = u * q + w * (sign * s);
      const double c = r1 - dot(n, c1);
      out.push_back({c1 - n * (dot(n, c1) + c), c2 - n * (dot(n, c2) + c)});
    }
  }
  return out;
}

class GuideLineTool : public SketchTool {
public:
  enum class Kind { Horizontal, Vertical, Angle, Parallel, Perpendicular, TangentFrom, TangentAt, Common, Bisector };

  GuideLineTool(SketchController& c, Kind kind) : SketchTool(c), m_kind(kind) {}

  QString name() const override {
    switch (m_kind) {
    case Kind::Horizontal: return QObject::tr("Horizontal Construction Line");
    case Kind::Vertical: return QObject::tr("Vertical Construction Line");
    case Kind::Angle: return QObject::tr("Construction Line at Angle");
    case Kind::Parallel: return QObject::tr("Parallel Construction Line");
    case Kind::Perpendicular: return QObject::tr("Perpendicular Construction Line");
    case Kind::TangentFrom: return QObject::tr("Tangent through External Point");
    case Kind::TangentAt: return QObject::tr("Tangent at Curve Point");
    case Kind::Common: return QObject::tr("Common Tangent");
    case Kind::Bisector: return QObject::tr("Angle Bisector");
    }
    return QString();
  }

  void start() override {
    m_curves.clear();
    m_picks.clear();
    if (m_kind == Kind::Angle) {
      m_c.setFields({{QStringLiteral("angle"), QObject::tr("Angle"), FieldSpec::Kind::Angle}});
      m_c.setLive(QStringLiteral("angle"), angle());
    }
    m_c.hint(prompt());
  }

  void move(const Snap& snap) override {
    m_snap = snap;
    if (wantsCurve()) {
      m_c.setHover(acceptable(m_c.entityAt(snap.screen, PickCurves)));
    }
  }

  void press(const Snap& snap) override {
    m_snap = snap;
    if (wantsCurve()) {
      const QString curve = acceptable(m_c.entityAt(snap.screen, PickCurves));
      if (curve.isEmpty()) {
        m_c.hint(prompt());
        return;
      }
      m_curves << curve;
      m_picks.push_back(snap.at);
      m_c.setPicked(m_curves);
      if (m_kind == Kind::TangentAt || (m_curves.size() == 2 && (m_kind == Kind::Common || m_kind == Kind::Bisector))) {
        commit();
        return;
      }
      m_c.hint(prompt());
      return;
    }
    commit();
  }

  bool cancel() override {
    if (m_curves.isEmpty()) {
      return false;
    }
    m_curves.removeLast();
    m_picks.pop_back();
    m_c.setPicked(m_curves);
    m_c.hint(prompt());
    return true;
  }

  void fieldsEdited() override {}

  bool snaps() const override { return !wantsCurve(); }

  void paint(ToolPreview& preview) const override {
    for (const QString& id : m_curves) {
      if (const CurveData* curve = m_c.model().curve(id)) {
        preview.curve(curve->curve, 2.0 * m_c.pixel(), Style::Highlight);
      }
    }
    if (const auto line = proposal(m_snap)) {
      const auto [a, b] = ends(line->first, line->second);
      preview.line(a, b, Style::Guide);
      preview.points = {line->first};
    }
  }

private:
  bool wantsCurve() const {
    switch (m_kind) {
    case Kind::Parallel:
    case Kind::Perpendicular:
    case Kind::TangentFrom: return m_curves.isEmpty();
    case Kind::TangentAt: return true;
    case Kind::Common:
    case Kind::Bisector: return m_curves.size() < 2;
    default: return false;
    }
  }

  // The curve under the cursor when this step takes its kind.
  QString acceptable(const QString& id) const {
    const CurveData* curve = m_c.model().curve(id);
    if (curve == nullptr || m_curves.contains(id)) {
      return QString();
    }
    switch (m_kind) {
    case Kind::Parallel:
    case Kind::Perpendicular:
    case Kind::Bisector: return isLine(curve) ? id : QString();
    case Kind::TangentFrom:
    case Kind::Common: return isRound(curve) ? id : QString();
    case Kind::TangentAt: return id;
    default: return QString();
    }
  }

  QString prompt() const {
    switch (m_kind) {
    case Kind::Horizontal:
    case Kind::Vertical: return QObject::tr("%1: click a point it passes through.").arg(name());
    case Kind::Angle: return QObject::tr("%1: click a point it passes through (Tab: angle).").arg(name());
    case Kind::Parallel:
    case Kind::Perpendicular:
      return m_curves.isEmpty() ? QObject::tr("%1: click a line.").arg(name())
                                : QObject::tr("%1: click a point it passes through.").arg(name());
    case Kind::TangentFrom:
      return m_curves.isEmpty() ? QObject::tr("%1: click a circle or an arc on the side it touches.").arg(name())
                                : QObject::tr("%1: click the point outside it.").arg(name());
    case Kind::TangentAt: return QObject::tr("%1: click a curve where the line touches it.").arg(name());
    case Kind::Common:
      return m_curves.isEmpty() ? QObject::tr("%1: click the first circle or arc where it touches.").arg(name())
                                : QObject::tr("%1: click the second circle or arc where it touches.").arg(name());
    case Kind::Bisector:
      return m_curves.isEmpty() ? QObject::tr("%1: click the first line on the side of the angle.").arg(name())
                                : QObject::tr("%1: click the second line on the side of the angle.").arg(name());
    }
    return QString();
  }

  double angle() const { return m_c.fieldValue(QStringLiteral("angle")).value_or(kQuarterTurn / 2.0); }

  // A point the line passes through and its direction, for the next click
  // at `snap`; none while the tool still waits for a curve it needs.
  std::optional<std::pair<V2, V2>> proposal(const Snap& snap) const {
    const V2 p = snap.at;
    const CurveData* first = m_curves.isEmpty() ? nullptr : m_c.model().curve(m_curves.first());
    switch (m_kind) {
    case Kind::Horizontal: return std::pair{p, V2{1, 0}};
    case Kind::Vertical: return std::pair{p, V2{0, 1}};
    case Kind::Angle: return std::pair{p, polar(angle())};
    case Kind::Parallel:
    case Kind::Perpendicular: {
      if (!isLine(first)) return std::nullopt;
      const V2 d = unit(first->curve.b - first->curve.a);
      return std::pair{p, m_kind == Kind::Parallel ? d : perpendicular(d)};
    }
    case Kind::TangentFrom: {
      if (!isRound(first)) return std::nullopt;
      const auto touch = touchFrom(*first, p);
      if (!touch) return std::nullopt;
      return std::pair{*touch, unit(p - *touch)};
    }
    case Kind::TangentAt: {
      const CurveData* hovered = m_c.model().curve(acceptable(m_c.entityAt(snap.screen, PickCurves)));
      if (hovered == nullptr) return std::nullopt;
      double t = 0.0;
      const V2 at = hovered->curve.nearest(p, &t);
      return std::pair{at, unit(hovered->curve.tangent(t))};
    }
    case Kind::Common: {
      const CurveData* hovered =
          m_curves.size() == 1 ? m_c.model().curve(acceptable(m_c.entityAt(snap.screen, PickCurves))) : nullptr;
      if (!isRound(first) || !isRound(hovered)) return std::nullopt;
      const auto touch = commonTouch(*first, m_picks[0], *hovered, p);
      if (!touch) return std::nullopt;
      return std::pair{touch->a, unit(touch->b - touch->a)};
    }
    case Kind::Bisector: {
      const CurveData* hovered =
          m_curves.size() == 1 ? m_c.model().curve(acceptable(m_c.entityAt(snap.screen, PickCurves))) : nullptr;
      if (!isLine(first) || !isLine(hovered)) return std::nullopt;
      return bisector(*first, m_picks[0], *hovered, p);
    }
    }
    return std::nullopt;
  }

  // Where the line from `p` touches the round curve: the touch point on
  // the side of the curve's first click.
  std::optional<V2> touchFrom(const CurveData& curve, const V2& p) const {
    const std::vector<V2> touches = tangentPoints(curve.curve.center, curve.curve.radius, p);
    if (touches.empty()) return std::nullopt;
    const V2 side = m_picks.empty() ? p : m_picks[0];
    return dist(touches[0], side) <= dist(touches[1], side) ? touches[0] : touches[1];
  }

  static std::optional<Touch> commonTouch(const CurveData& a, const V2& nearA, const CurveData& b, const V2& nearB) {
    const std::vector<Touch> all = commonTangents(a.curve.center, a.curve.radius, b.curve.center, b.curve.radius);
    if (all.empty()) return std::nullopt;
    return *std::min_element(all.begin(), all.end(), [&](const Touch& x, const Touch& y) {
      return dist(x.a, nearA) + dist(x.b, nearB) < dist(y.a, nearA) + dist(y.b, nearB);
    });
  }

  // The bisector of the angle between the lines on the clicks' sides; for
  // parallel lines the line halfway between them.
  static std::optional<std::pair<V2, V2>> bisector(const CurveData& a, const V2& nearA, const CurveData& b,
                                                   const V2& nearB) {
    V2 ua = unit(a.curve.b - a.curve.a);
    V2 ub = unit(b.curve.b - b.curve.a);
    const std::optional<V2> meet = lineMeet(a.curve, b.curve);
    if (!meet || std::abs(cross(ua, ub)) < 1e-9) {
      const V2 foot = lineFoot(b.curve, a.curve.a);
      return std::pair{(a.curve.a + foot) / 2.0, ua};
    }
    if (dot(nearA - *meet, ua) < 0) ua = ua * -1.0;
    if (dot(nearB - *meet, ub) < 0) ub = ub * -1.0;
    const V2 sum = ua + ub;
    return std::pair{*meet, norm(sum) > 1e-9 ? unit(sum) : perpendicular(ua)};
  }

  // A far reach both ways: a hundred times the view's width, at least 10 m.
  std::pair<V2, V2> ends(const V2& through, const V2& direction) const {
    const double reach = std::max(10000.0, 100.0 * m_c.pixel() * 2000.0);
    return {through - direction * reach, through + direction * reach};
  }

  void commit() {
    const auto line = proposal(m_snap);
    if (!line || norm(line->second) < 1e-9) {
      m_c.hint(m_kind == Kind::TangentFrom ? QObject::tr("%1: the point must lie outside the circle.").arg(name())
                                           : QObject::tr("%1: no such line here.").arg(name()));
      if (wantsCurve() || m_kind == Kind::Common || m_kind == Kind::Bisector) {
        m_curves.clear();
        m_picks.clear();
        m_c.setPicked({});
      }
      return;
    }
    const auto [through, direction] = *line;
    SketchOp op(m_c);
    QJsonObject cmd = op.command(QStringLiteral("sketch.add_line"));
    cmd.insert(QStringLiteral("mode"), QStringLiteral("midpoint"));
    // A click at an existing point is the line's middle there; else a new
    // point where the line passes (a touch point, the corner).
    Snap middle;
    middle.at = through;
    const bool clickedThrough = m_kind == Kind::Horizontal || m_kind == Kind::Vertical || m_kind == Kind::Angle ||
                                m_kind == Kind::Parallel || m_kind == Kind::Perpendicular;
    if (clickedThrough) {
      middle = m_snap;
    }
    Snap end;
    end.at = ends(through, direction).second;
    cmd.insert(QStringLiteral("center"), op.pointInput(middle));
    cmd.insert(QStringLiteral("end"), op.pointInput(end));
    cmd.insert(QStringLiteral("construction"), true);
    QJsonObject result;
    if (!op.run(cmd, &result)) {
      const QString reason = op.error();
      op.rollback();
      m_c.error(QObject::tr("%1 not added: %2").arg(name(), reason));
      return;
    }
    const QString madeLine = made(result).value(0);
    const QString center = result.value(QStringLiteral("inputs")).toObject().value(QStringLiteral("center")).toString();
    const auto constraint = [&op](const QString& type, const QString& a, const QString& b) {
      op.addConstraint({{QStringLiteral("type"), type}, {QStringLiteral("a"), a}, {QStringLiteral("b"), b}});
    };
    const auto onCurve = [&op, &center](const QString& curve) {
      if (!center.isEmpty()) {
        op.addConstraint({{QStringLiteral("type"), QStringLiteral("coincident")},
                          {QStringLiteral("point"), center},
                          {QStringLiteral("entity"), curve}});
      }
    };
    switch (m_kind) {
    case Kind::Horizontal:
      op.addConstraint({{QStringLiteral("type"), QStringLiteral("horizontal")}, {QStringLiteral("line"), madeLine}});
      break;
    case Kind::Vertical:
      op.addConstraint({{QStringLiteral("type"), QStringLiteral("vertical")}, {QStringLiteral("line"), madeLine}});
      break;
    case Kind::Angle:
      // An angle dimension from the sketch's x axis would need the axis as
      // an entity; the line keeps its angle until something moves it.
      break;
    case Kind::Parallel: constraint(QStringLiteral("parallel"), madeLine, m_curves.first()); break;
    case Kind::Perpendicular: constraint(QStringLiteral("perpendicular"), madeLine, m_curves.first()); break;
    case Kind::TangentFrom:
      constraint(QStringLiteral("tangent"), madeLine, m_curves.first());
      onCurve(m_curves.first());
      break;
    case Kind::TangentAt:
      onCurve(m_curves.first());
      if (isRound(m_c.model().curve(m_curves.first()))) {
        constraint(QStringLiteral("tangent"), madeLine, m_curves.first());
      }
      break;
    case Kind::Common:
      constraint(QStringLiteral("tangent"), madeLine, m_curves[0]);
      constraint(QStringLiteral("tangent"), madeLine, m_curves[1]);
      onCurve(m_curves[0]);
      break;
    case Kind::Bisector:
      onCurve(m_curves[0]);
      onCurve(m_curves[1]);
      break;
    }
    op.commit();
    qDebug().noquote() << QStringLiteral("%1 %2 through %3 along %4")
                              .arg(name(), madeLine, text(through), text(direction));
    m_curves.clear();
    m_picks.clear();
    m_c.setPicked({});
    m_c.hint(prompt());
  }

  Kind m_kind;
  Snap m_snap;
  QStringList m_curves;
  std::vector<V2> m_picks;
};

} // namespace

std::unique_ptr<SketchTool> guideLineTool(SketchController& c, const QString& kind) {
  using K = GuideLineTool::Kind;
  static const QHash<QString, K> kinds{
      {QStringLiteral("horizontal"), K::Horizontal},       {QStringLiteral("vertical"), K::Vertical},
      {QStringLiteral("angle"), K::Angle},                 {QStringLiteral("parallel"), K::Parallel},
      {QStringLiteral("perpendicular"), K::Perpendicular}, {QStringLiteral("tangent_from"), K::TangentFrom},
      {QStringLiteral("tangent_at"), K::TangentAt},        {QStringLiteral("common_tangent"), K::Common},
      {QStringLiteral("bisector"), K::Bisector}};
  return std::make_unique<GuideLineTool>(c, kinds.value(kind, K::Horizontal));
}

} // namespace mitcad::sketch
