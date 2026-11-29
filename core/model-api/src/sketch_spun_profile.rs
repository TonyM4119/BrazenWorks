// SPDX-License-Identifier: AGPL-3.0-or-later
//! PureCAD: `sketch.spun_profile` (SolidCraft's Spun Profile): the outline a
//! body sweeps spun about an axis in the sketch's plane, added to the
//! sketch as lines (`mitcad_model::spun_profile`), on one side of the axis
//! or both. One undo step `Spun Profile in <sketch>`. The lines are the
//! outline as it is now: they do not follow later changes of the body.

use serde_json::{Value, json};

use super::ApiError;
use super::sketch::report_json;
use mitcad_model::Document;
use mitcad_model::exchange::MeshTolerance;
use mitcad_model::features::FeatureDef;
use mitcad_model::ids::{BodyUid, EntityUid, FeatureUid};
use mitcad_model::kernel::Kernel;
use mitcad_model::sketch::EntityKind;
use mitcad_model::sketch::edit::PointInput;

/// The axis in the sketch's coordinates: a point on it and its unit
/// direction.
fn axis_of<K: Kernel>(
    doc: &Document<K>,
    sketch: FeatureUid,
    axis: &str,
) -> Result<([f64; 2], [f64; 2]), ApiError> {
    match axis {
        "x" => return Ok(([0.0, 0.0], [1.0, 0.0])),
        "y" => return Ok(([0.0, 0.0], [0.0, 1.0])),
        _ => {}
    }
    let def = match doc.feature(sketch).map(|f| &f.def) {
        Some(FeatureDef::Sketch(def)) => def,
        _ => return Err(ApiError(format!("{sketch} is no sketch"))),
    };
    let output = doc
        .sketch_output(sketch)
        .ok_or_else(|| ApiError("the sketch has no result yet".to_owned()))?;
    let id = EntityUid::parse_curve(axis).map_err(|_| {
        ApiError(format!(
            "the axis must be \"x\", \"y\" or a line of the sketch, got {axis}"
        ))
    })?;
    let entity = def
        .entities
        .iter()
        .find(|e| e.id == id)
        .ok_or_else(|| ApiError(format!("the sketch has no line {axis}")))?;
    let EntityKind::Line { start, end, .. } = entity.kind else {
        return Err(ApiError(format!("the axis {axis} must be a line")));
    };
    let at = |p: EntityUid| {
        output
            .solved
            .points
            .get(&p)
            .copied()
            .ok_or_else(|| ApiError(format!("the axis {axis} has no solved ends")))
    };
    let (a, b) = (at(start)?, at(end)?);
    let d = [b[0] - a[0], b[1] - a[1]];
    let l = (d[0] * d[0] + d[1] * d[1]).sqrt();
    if l <= 0.0 {
        return Err(ApiError(format!("the axis {axis} has no length")));
    }
    Ok((a, [d[0] / l, d[1] / l]))
}

pub(super) fn spun_profile<K: Kernel>(
    doc: &mut Document<K>,
    sketch: FeatureUid,
    body: BodyUid,
    axis: &str,
    tolerance: Option<f64>,
    both_sides: bool,
    construction: bool,
) -> Result<Value, ApiError> {
    let tolerance = tolerance.unwrap_or(0.05);
    let (a2, d2) = axis_of(doc, sketch, axis)?;
    let frame = doc
        .sketch_output(sketch)
        .ok_or_else(|| ApiError("the sketch has no result yet".to_owned()))?
        .frame;
    let place = |p: [f64; 2]| -> [f64; 3] {
        std::array::from_fn(|i| frame.origin[i] + p[0] * frame.x_axis[i] + p[1] * frame.y_axis[i])
    };
    let origin = place(a2);
    let tip = place([a2[0] + d2[0], a2[1] + d2[1]]);
    let direction: [f64; 3] = std::array::from_fn(|i| tip[i] - origin[i]);
    let shape = doc
        .body_shape(body)
        .ok_or_else(|| ApiError(format!("no body {body}")))?
        .clone();
    let mesh = doc
        .kernel()
        .triangle_mesh(
            &shape,
            &MeshTolerance {
                deviation: (tolerance / 2.0).max(0.005),
                angle: 0.2,
                face_triangles: 0,
                max_edge: 0.0,
            },
        )
        .map_err(|e| ApiError(format!("body {body}: {e}")))?;
    let triangles: Vec<[[f64; 3]; 3]> = mesh
        .triangles
        .iter()
        .map(|t| t.map(|i| mesh.vertices[i as usize]))
        .collect();
    let loops = mitcad_model::spun_profile::spun_profile(&triangles, origin, direction, tolerance)
        .map_err(ApiError)?;
    // (t, r) in the sketch: along the axis and square to it in the plane.
    let normal = [-d2[1], d2[0]];
    let to_sketch = |p: [f64; 2], side: f64| -> [f64; 2] {
        [
            a2[0] + p[0] * d2[0] + side * p[1] * normal[0],
            a2[1] + p[0] * d2[1] + side * p[1] * normal[1],
        ]
    };
    // The outlines in the sketch. Both sides: a loop that runs along the
    // axis (a body the axis passes through) joins its mirror image into one
    // outline without the run along the axis; one that does not is drawn
    // on either side.
    let mut outlines: Vec<Vec<[f64; 2]>> = Vec::new();
    for poly in &loops {
        let on_axis: Vec<bool> = poly.iter().map(|p| p[1] <= 1e-9).collect();
        let runs = (0..poly.len())
            .filter(|&i| on_axis[i] && !on_axis[(i + poly.len() - 1) % poly.len()])
            .count();
        if both_sides && runs == 1 && on_axis.iter().any(|b| !*b) {
            // From the last point of the run along the axis round to its
            // first: the half outline off the axis, its ends on it.
            let n = poly.len();
            let first_off = (0..n)
                .find(|&i| !on_axis[i] && on_axis[(i + n - 1) % n])
                .expect("a run");
            let mut half = vec![poly[(first_off + n - 1) % n]];
            let mut i = first_off;
            while !on_axis[i] {
                half.push(poly[i]);
                i = (i + 1) % n;
            }
            half.push(poly[i]);
            let mut outline: Vec<[f64; 2]> = half.iter().map(|p| to_sketch(*p, 1.0)).collect();
            outline.extend(
                half[1..half.len() - 1]
                    .iter()
                    .rev()
                    .map(|p| to_sketch(*p, -1.0)),
            );
            outlines.push(outline);
        } else {
            outlines.push(poly.iter().map(|p| to_sketch(*p, 1.0)).collect());
            if both_sides {
                outlines.push(poly.iter().map(|p| to_sketch(*p, -1.0)).collect());
            }
        }
    }
    let count = outlines.len();
    let (made, report) = doc.edit_sketch(sketch, "Spun Profile in {sketch}", |edit| {
        edit.change = "Spun Profile".to_owned();
        let mut made = Vec::new();
        {
            for poly in &outlines {
                // The corners as points shared by the lines on either side.
                let mut points = Vec::with_capacity(poly.len());
                for p in poly {
                    points.push(edit.point(PointInput::At(*p))?);
                }
                for i in 0..points.len() {
                    let line = edit.add_line(
                        PointInput::Existing(points[i]),
                        PointInput::Existing(points[(i + 1) % points.len()]),
                        construction,
                        false,
                    )?;
                    made.push(line);
                }
            }
        }
        Ok(made)
    })?;
    let def = match doc.feature(sketch).map(|f| &f.def) {
        Some(FeatureDef::Sketch(def)) => Some(def),
        _ => None,
    };
    let mut value = report_json(&report, def);
    value["made"] = json!(
        made.iter()
            .map(|id: &EntityUid| id.curve_name())
            .collect::<Vec<_>>()
    );
    value["loops"] = json!(count);
    Ok(value)
}
