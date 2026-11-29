// SPDX-License-Identifier: AGPL-3.0-or-later
//! PureCAD: Arrange (as Fusion's Modify › Arrange): bodies laid side by side
//! on a plane, a face or inside a sketch's profiles, for cutting or
//! printing. Each object is a body with a quantity, the turns it may take,
//! a priority and whether it is a filler; it lies as it is seen along the
//! plane's normal, or with a planar face of its own laid down on the plane
//! (Objects Selected by Face). The layout is [`crate::arrange`]'s: true
//! shapes to within a cell, or bounding boxes; spacing between the objects,
//! a frame inside the envelopes' edges, the envelopes' grain, part-in-part
//! and partial arrangement.
//!
//! The first copy of each body is the body moved (it keeps its id and its
//! faces their names); the others are new bodies `<arrange>.b<j>` with
//! faces `<arrange>:inst<n>(<face>)`, n counting the copies made. With
//! `copies` every placement is a new body and the bodies stay where they
//! were.

use std::marker::PhantomData;

use serde::{Deserialize, Serialize};

use super::geom_ref::{GeomRef, Want, resolve_plane};
use super::mapping::map_params;
use super::{
    BodyChange, CheckContext, EvalContext, Evaluate, FeatureInfo, FeatureOutput, PlacementChange,
    References, is_false,
};
use crate::arrange::{self as layout, Grain, Item, Options, Rotations, Shape2, Solver};
use crate::datum::Vec3;
use crate::ids::{BodyUid, FeatureUid, OccurrenceUid};
use crate::kernel::Kernel;
use crate::parameters::ParamId;
use crate::topo::FaceName;
use crate::transform::{Instance, Transform};
use mitcad_model_base::exchange::MeshTolerance;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ArrangeRotation {
    None,
    Half,
    Quarter,
    #[default]
    All,
}

impl From<ArrangeRotation> for Rotations {
    fn from(r: ArrangeRotation) -> Self {
        match r {
            ArrangeRotation::None => Rotations::None,
            ArrangeRotation::Half => Rotations::Half,
            ArrangeRotation::Quarter => Rotations::Quarter,
            ArrangeRotation::All => Rotations::All,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ArrangeSolver {
    #[default]
    TrueShape,
    BoundingBox,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ArrangeGrain {
    X,
    Y,
}

/// One object: a body and how many of it, or a component placed in the
/// feature's component (an occurrence: it is moved, as Fusion arranges
/// components; one copy, itself).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ArrangeObject {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub body: Option<BodyUid>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub occurrence: Option<OccurrenceUid>,
    #[serde(default = "one")]
    pub quantity: u32,
    /// Its own turns; none: the arrangement's.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rotation: Option<ArrangeRotation>,
    /// 1 first.
    #[serde(default = "first", skip_serializing_if = "is_first")]
    pub priority: i32,
    #[serde(default, skip_serializing_if = "is_false")]
    pub filler: bool,
    /// A planar face of the body laid down on the plane.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub face: Option<FaceName>,
}

fn one() -> u32 {
    1
}
fn first() -> i32 {
    1
}
fn is_first(p: &i32) -> bool {
    *p == 1
}

/// Where the objects go.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case", deny_unknown_fields)]
pub enum ArrangeEnvelope {
    /// A plane (or planar face's plane): a rectangle from its origin along
    /// its x and y axes.
    Plane {
        plane: GeomRef,
        width: f64,
        height: f64,
    },
    /// A planar face: inside its outline, around its holes.
    Face { face: GeomRef },
    /// A sketch: inside its profiles (a plate less its holes).
    Sketch { sketch: FeatureUid },
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ArrangeDef<P = ParamId> {
    pub objects: Vec<ArrangeObject>,
    pub envelopes: Vec<ArrangeEnvelope>,
    #[serde(default)]
    pub solver: ArrangeSolver,
    /// The turns of the objects that have none of their own.
    #[serde(default)]
    pub rotation: ArrangeRotation,
    /// Every placement a new body; the bodies stay.
    #[serde(default, skip_serializing_if = "is_false")]
    pub copies: bool,
    /// Between objects, mm.
    #[serde(default)]
    pub spacing: f64,
    /// Kept clear inside the envelopes' edges, mm.
    #[serde(default)]
    pub frame: f64,
    #[serde(default, skip_serializing_if = "is_false")]
    pub partial: bool,
    #[serde(default, skip_serializing_if = "is_false")]
    pub part_in_part: bool,
    /// The objects go on the other side of the envelopes.
    #[serde(default, skip_serializing_if = "is_false")]
    pub flip: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub grain: Option<ArrangeGrain>,
    #[serde(skip)]
    pub values: PhantomData<P>,
}

impl<P> ArrangeDef<P> {
    pub const TYPE: &'static str = "arrange";
    pub const BASE_NAME: &'static str = "Arrange";

    map_params! {
        ArrangeDef {
            objects: clone,
            envelopes: clone,
            solver: copy,
            rotation: copy,
            copies: copy,
            spacing: copy,
            frame: copy,
            partial: copy,
            part_in_part: copy,
            flip: copy,
            grain: copy,
            values: phantom,
        }
    }
}

/// A plane's frame: origin, x, y and normal, unit vectors.
#[derive(Debug, Clone, Copy)]
struct Frame {
    origin: Vec3,
    x: Vec3,
    y: Vec3,
    n: Vec3,
}

fn dot(a: Vec3, b: Vec3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn cross(a: Vec3, b: Vec3) -> Vec3 {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}
fn sub(a: Vec3, b: Vec3) -> Vec3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn unit(a: Vec3) -> Vec3 {
    let l = dot(a, a).sqrt();
    [a[0] / l, a[1] / l, a[2] / l]
}

impl Frame {
    fn of(origin: Vec3, x: Vec3, y: Vec3, flip: bool) -> Self {
        let (x, y) = (unit(x), unit(y));
        // The other side: y turned over keeps the frame right-handed.
        let y = if flip { [-y[0], -y[1], -y[2]] } else { y };
        Self {
            origin,
            x,
            y,
            n: unit(cross(x, y)),
        }
    }

    fn local(&self, p: Vec3) -> Vec3 {
        let d = sub(p, self.origin);
        [dot(d, self.x), dot(d, self.y), dot(d, self.n)]
    }
}

type M3 = [[f64; 3]; 3];

fn mul(a: &M3, b: &M3) -> M3 {
    let mut out = [[0.0; 3]; 3];
    for (i, row) in out.iter_mut().enumerate() {
        for (j, v) in row.iter_mut().enumerate() {
            *v = (0..3).map(|k| a[i][k] * b[k][j]).sum();
        }
    }
    out
}

fn apply(m: &M3, p: Vec3) -> Vec3 {
    [dot(m[0], p), dot(m[1], p), dot(m[2], p)]
}

const IDENTITY: M3 = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];

/// The rotation that turns the unit vector `from` onto `to`.
fn turning(from: Vec3, to: Vec3) -> M3 {
    let v = cross(from, to);
    let c = dot(from, to);
    if c > 1.0 - 1e-12 {
        return IDENTITY;
    }
    if c < -1.0 + 1e-12 {
        // Half a turn about any axis square to `from`.
        let helper = if from[0].abs() < 0.9 {
            [1.0, 0.0, 0.0]
        } else {
            [0.0, 1.0, 0.0]
        };
        let a = unit(cross(from, helper));
        return [
            [
                2.0 * a[0] * a[0] - 1.0,
                2.0 * a[0] * a[1],
                2.0 * a[0] * a[2],
            ],
            [
                2.0 * a[1] * a[0],
                2.0 * a[1] * a[1] - 1.0,
                2.0 * a[1] * a[2],
            ],
            [
                2.0 * a[2] * a[0],
                2.0 * a[2] * a[1],
                2.0 * a[2] * a[2] - 1.0,
            ],
        ];
    }
    let k = 1.0 / (1.0 + c);
    [
        [
            v[0] * v[0] * k + c,
            v[0] * v[1] * k - v[2],
            v[0] * v[2] * k + v[1],
        ],
        [
            v[1] * v[0] * k + v[2],
            v[1] * v[1] * k + c,
            v[1] * v[2] * k - v[0],
        ],
        [
            v[2] * v[0] * k - v[1],
            v[2] * v[1] * k + v[0],
            v[2] * v[2] * k + c,
        ],
    ]
}

fn tolerance() -> MeshTolerance {
    MeshTolerance {
        deviation: 0.2,
        angle: 0.35,
        face_triangles: 0,
        max_edge: 0.0,
    }
}

impl FeatureInfo for ArrangeDef {
    fn references(&self) -> References {
        let mut references = References::default();
        for object in &self.objects {
            if let Some(body) = object.body {
                references.body(body);
            }
        }
        for envelope in &self.envelopes {
            match envelope {
                ArrangeEnvelope::Plane { plane, .. } => plane.add_to(&mut references),
                ArrangeEnvelope::Face { face } => face.add_to(&mut references),
                ArrangeEnvelope::Sketch { sketch } => {
                    references.features.insert(*sketch);
                }
            }
        }
        references
    }

    fn check(&self, ctx: &CheckContext<'_>) -> Result<(), String> {
        if self.objects.is_empty() {
            return Err("arrange needs objects: bodies to lay out".to_owned());
        }
        if self.envelopes.is_empty() {
            return Err("arrange needs an envelope: a sketch, a face or a plane".to_owned());
        }
        for object in &self.objects {
            match (object.body, object.occurrence) {
                (Some(body), None) => {
                    ctx.body(body)?;
                }
                (None, Some(_)) => {
                    if object.quantity != 1 || object.filler || self.copies || object.face.is_some()
                    {
                        return Err("a component is arranged as itself: one of it, no filler, no copies and no \
                                    face laid down (copy the component to arrange more of it)"
                            .to_owned());
                    }
                }
                _ => return Err("an object is a body or a component".to_owned()),
            }
            if object.quantity == 0 && !object.filler {
                return Err("an object's quantity must be at least 1".to_owned());
            }
            if object.quantity > 10_000 {
                return Err("an object's quantity must be at most 10000".to_owned());
            }
        }
        if !(self.spacing.is_finite() && self.spacing >= 0.0) {
            return Err("the object spacing must be zero or more".to_owned());
        }
        if !(self.frame.is_finite() && self.frame >= 0.0) {
            return Err("the frame width must be zero or more".to_owned());
        }
        for envelope in &self.envelopes {
            match envelope {
                ArrangeEnvelope::Plane {
                    plane,
                    width,
                    height,
                } => {
                    plane.check(ctx, Want::Plane)?;
                    if !(*width > 0.0 && *height > 0.0 && width.is_finite() && height.is_finite()) {
                        return Err(
                            "a plane's arranging area needs a width and a height above zero"
                                .to_owned(),
                        );
                    }
                }
                ArrangeEnvelope::Face { face } => face.check(ctx, Want::Plane)?,
                ArrangeEnvelope::Sketch { sketch } => {
                    ctx.sketch(*sketch)?;
                }
            }
        }
        Ok(())
    }

    fn creates_bodies(&self) -> bool {
        true
    }
}

impl ArrangeDef {
    /// Each envelope's frame and its shape in that frame.
    fn envelopes<K: Kernel>(
        &self,
        ctx: &mut EvalContext<'_, K>,
    ) -> Result<Vec<(Frame, Shape2)>, String> {
        let mut out = Vec::new();
        for envelope in &self.envelopes {
            out.push(match envelope {
                ArrangeEnvelope::Plane {
                    plane,
                    width,
                    height,
                } => {
                    let p = resolve_plane(&mut *ctx, plane)?;
                    let f = Frame::of(p.origin, p.x_axis, p.y_axis, self.flip);
                    let far = if self.flip { -*height } else { *height };
                    (
                        f,
                        Shape2::rectangle([0.0, far.min(0.0)], [*width, far.max(0.0)]),
                    )
                }
                ArrangeEnvelope::Sketch { sketch } => {
                    let out = ctx.sketch(*sketch)?;
                    let f = Frame::of(
                        out.frame.origin,
                        out.frame.x_axis,
                        out.frame.y_axis,
                        self.flip,
                    );
                    let set = out.outline_set();
                    let mut polygons = Vec::new();
                    for &i in &set.regions {
                        let region = &out.region_info[i];
                        polygons.push(region.outline.clone());
                        polygons.extend(region.holes.iter().cloned());
                    }
                    if polygons.is_empty() {
                        return Err(format!(
                            "sketch {} has no closed profile to arrange in",
                            ctx.feature_name(*sketch)
                        ));
                    }
                    if self.flip {
                        // y turned over with the frame.
                        polygons.iter_mut().flatten().for_each(|p| p[1] = -p[1]);
                    }
                    (
                        f,
                        Shape2 {
                            polygons,
                            triangles: Vec::new(),
                        },
                    )
                }
                ArrangeEnvelope::Face { face } => {
                    let GeomRef::Face { body, face: name } = face else {
                        return Err("an arranging face must be a face of a body".to_owned());
                    };
                    let p = resolve_plane(&mut *ctx, face)?;
                    let f = Frame::of(p.origin, p.x_axis, p.y_axis, self.flip);
                    let shape = ctx.body(*body)?;
                    let found = super::renamed::face_for(&mut *ctx, &shape, name)?;
                    let faces = ctx.kernel.faces(&shape).map_err(|e| e.to_string())?;
                    let wanted = found.to_string();
                    let index = faces
                        .iter()
                        .position(|info| info.names.contains(&wanted))
                        .ok_or("the arranging face is not on its body")?
                        as u32;
                    let mesh = ctx
                        .kernel
                        .triangle_mesh_faces(&shape, &tolerance())
                        .map_err(|e| format!("the arranging face: {e}"))?;
                    let triangles = mesh
                        .mesh
                        .triangles
                        .iter()
                        .zip(&mesh.faces)
                        .filter(|(_, owner)| **owner == index)
                        .map(|(t, _)| {
                            let q = |i: u32| {
                                let l = f.local(mesh.mesh.vertices[i as usize]);
                                [l[0], l[1]]
                            };
                            [q(t[0]), q(t[1]), q(t[2])]
                        })
                        .collect();
                    (
                        f,
                        Shape2 {
                            polygons: Vec::new(),
                            triangles,
                        },
                    )
                }
            });
        }
        Ok(out)
    }
}

/// An object as the layout sees it: its body turned (a face laid down) and
/// seen in the first envelope's frame.
struct Prepared<S> {
    /// The body; none for a component.
    shape: Option<S>,
    /// A component: where it is placed now.
    placed: Option<(OccurrenceUid, Transform)>,
    /// The body's turn before it is laid out (the face laid down).
    turn: M3,
    /// Its lowest point along the frame's normal: lifted onto the plane.
    lowest: f64,
}

impl<K: Kernel> Evaluate<K> for ArrangeDef {
    fn evaluate(&self, ctx: &mut EvalContext<'_, K>) -> Result<FeatureOutput<K::Shape>, String> {
        let envelopes = self.envelopes(ctx)?;
        let base = envelopes[0].0;
        let mut prepared = Vec::new();
        let mut items = Vec::new();
        for object in &self.objects {
            // The triangles to lay out, in the feature's component's
            // coordinates: a body's, or a component's bodies where it is
            // placed.
            let (shape, placed, vertices, faces) = match (object.body, object.occurrence) {
                (Some(body), _) => {
                    let shape = ctx.body(body)?;
                    let mesh = ctx
                        .kernel
                        .triangle_mesh(&shape, &tolerance())
                        .map_err(|e| format!("body {body}: {e}"))?;
                    (Some(shape), None, mesh.vertices, mesh.triangles)
                }
                (None, Some(occurrence)) => {
                    let (component, parent) = ctx
                        .env
                        .assembly
                        .occurrence(occurrence)
                        .map(|o| (o.component, o.parent))
                        .ok_or_else(|| format!("no occurrence {occurrence}"))?;
                    if parent != ctx.component() {
                        return Err(format!(
                            "{} is not placed in the active component: arrange moves the components placed \
                             directly in it",
                            ctx.env.assembly.name(component)
                        ));
                    }
                    let placement = ctx.placement(occurrence);
                    let mut vertices = Vec::new();
                    let mut triangles = Vec::new();
                    for (_, shape) in ctx.bodies_in(component) {
                        let mesh = ctx
                            .kernel
                            .triangle_mesh(&shape, &tolerance())
                            .map_err(|e| format!("{}: {e}", ctx.env.assembly.name(component)))?;
                        let base_index = vertices.len() as u32;
                        vertices.extend(mesh.vertices.iter().map(|v| placement.apply_point(*v)));
                        triangles.extend(mesh.triangles.iter().map(|t| t.map(|i| i + base_index)));
                    }
                    if triangles.is_empty() {
                        return Err(format!(
                            "{} has no bodies to arrange",
                            ctx.env.assembly.name(component)
                        ));
                    }
                    (None, Some((occurrence, placement)), vertices, triangles)
                }
                _ => return Err("an object is a body or a component".to_owned()),
            };
            // A face laid down: its outward normal turned onto the
            // plane's normal turned over.
            let turn = match (&object.face, object.body) {
                (Some(face), Some(body)) => {
                    let p = resolve_plane(
                        &mut *ctx,
                        &GeomRef::Face {
                            body,
                            face: face.clone(),
                        },
                    )?;
                    let normal = unit(cross(p.x_axis, p.y_axis));
                    turning(normal, [-base.n[0], -base.n[1], -base.n[2]])
                }
                _ => IDENTITY,
            };
            struct Mesh {
                vertices: Vec<Vec3>,
                triangles: Vec<[u32; 3]>,
            }
            let mesh = Mesh {
                vertices,
                triangles: faces,
            };
            let local: Vec<Vec3> = mesh
                .vertices
                .iter()
                .map(|v| base.local(apply(&turn, *v)))
                .collect();
            let lowest = local.iter().map(|l| l[2]).fold(f64::INFINITY, f64::min);
            let triangles = mesh
                .triangles
                .iter()
                .map(|t| {
                    let q = |i: u32| [local[i as usize][0], local[i as usize][1]];
                    [q(t[0]), q(t[1]), q(t[2])]
                })
                .collect();
            items.push(Item {
                shape: Shape2 {
                    polygons: Vec::new(),
                    triangles,
                },
                quantity: object.quantity as usize,
                rotations: object.rotation.unwrap_or(self.rotation).into(),
                priority: object.priority,
                filler: object.filler,
            });
            prepared.push(Prepared {
                shape,
                placed,
                turn,
                lowest,
            });
        }
        let options = Options {
            solver: match self.solver {
                ArrangeSolver::TrueShape => Solver::TrueShape,
                ArrangeSolver::BoundingBox => Solver::BoundingBox,
            },
            spacing: self.spacing,
            frame: self.frame,
            part_in_part: self.part_in_part,
            partial: self.partial,
            grain: self.grain.map(|g| match g {
                ArrangeGrain::X => Grain::X,
                ArrangeGrain::Y => Grain::Y,
            }),
        };
        let shapes: Vec<Shape2> = envelopes.iter().map(|(_, s)| s.clone()).collect();
        let result = layout::arrange(&items, &shapes, &options)?;
        let missing: usize = result.left_out.iter().sum();
        if missing > 0 {
            ctx.warn(format!(
                "{missing} cop{} did not fit and {} left out",
                if missing == 1 { "y" } else { "ies" },
                if missing == 1 { "is" } else { "are" }
            ));
        }
        if result.placements.is_empty() {
            return Err("nothing fits in the envelopes".to_owned());
        }
        ctx.inform(format!(
            "{} placed, {:.0} % of the area used",
            result.placements.len(),
            result.used * 100.0
        ));
        // Copies first, from the bodies as they are; the bodies moved last.
        let mut changes = Vec::new();
        let mut placements = Vec::new();
        let mut moved_originals = Vec::new();
        let mut index = 0;
        for placement in &result.placements {
            let object = &self.objects[placement.item];
            let ready = &prepared[placement.item];
            let (frame, _) = envelopes[placement.envelope];
            // p -> frame(R(angle) * base.local(turn p).xy + offset, local.z - lowest)
            let (s, c) = placement.angle.sin_cos();
            let spin: M3 = [[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]];
            let to_base: M3 = [base.x, base.y, base.n];
            let from_frame: M3 = [
                [frame.x[0], frame.y[0], frame.n[0]],
                [frame.x[1], frame.y[1], frame.n[1]],
                [frame.x[2], frame.y[2], frame.n[2]],
            ];
            let linear = mul(&from_frame, &mul(&spin, &mul(&to_base, &ready.turn)));
            // The base origin carried along: local(q) = to_base (q - o).
            let shift = apply(&mul(&from_frame, &spin), apply(&to_base, base.origin));
            let lift = apply(
                &from_frame,
                [placement.offset[0], placement.offset[1], -ready.lowest],
            );
            let translation = [
                frame.origin[0] + lift[0] - shift[0],
                frame.origin[1] + lift[1] - shift[1],
                frame.origin[2] + lift[2] - shift[2],
            ];
            let transform = Transform {
                linear,
                translation,
            };
            if let Some((occurrence, now)) = ready.placed {
                // A component: put where the layout takes it.
                placements.push(PlacementChange::Set(occurrence, transform.after(&now)));
                continue;
            }
            let body = object.body.expect("a body object");
            let copy = self.copies || placement.copy > 0;
            if !copy {
                moved_originals.push((placement.item, body, transform));
                continue;
            }
            index += 1;
            let instance = Some(Instance {
                feature: ctx.uid,
                index,
            });
            let shape = ready.shape.as_ref().expect("a body object");
            let placed = ctx
                .kernel
                .move_shape(shape, &transform, instance)
                .map_err(|e| e.to_string())?;
            let uid = ctx.new_body();
            changes.push(BodyChange::Set(uid, placed));
        }
        for (item, body, transform) in moved_originals {
            let shape = prepared[item].shape.as_ref().expect("a body object");
            let placed = ctx
                .kernel
                .move_shape(shape, &transform, None)
                .map_err(|e| e.to_string())?;
            changes.push(BodyChange::Set(body, placed));
        }
        Ok(FeatureOutput {
            changes,
            placements,
            ..FeatureOutput::default()
        })
    }
}
