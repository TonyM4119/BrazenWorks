// SPDX-License-Identifier: AGPL-3.0-or-later
//! PureCAD: Spun Profile (SolidCraft's sketch Reference): the outline a body
//! sweeps when it is spun about an axis, as it shows in a plane through
//! the axis. A point of the body at a distance `t` along the axis and `r`
//! from it is spun onto the circle of radius `r` at `t`, so the profile is
//! the region of every (t, r) of the body's material.
//!
//! The body's surface triangles are cut small and each piece mapped into
//! (t, r) and filled into a grid of cells half the tolerance wide; the cells
//! no path joins to the region's far ends (along the axis) or its far side
//! (away from it) are the material inside. The region's boundary is traced
//! (marching squares) and thinned to the fewest points that keep it within
//! the tolerance. Exact to the tolerance for a body that is round about the
//! axis; for any other body its outermost reach at each place along the
//! axis, and its innermost where it has a bore.

use std::collections::HashMap;

pub type P2 = [f64; 2];
pub type P3 = [f64; 3];

/// At most this many cells along either side; a coarser cell beyond.
pub const MAX_CELLS: usize = 1600;

fn sub(a: P3, b: P3) -> P3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn dot(a: P3, b: P3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

/// The closed outlines (each a polygon of (t, r), r ≥ 0) of the region the
/// triangles sweep spun about the axis through `origin` along the unit
/// vector `direction`, within `tolerance` mm.
pub fn spun_profile(
    triangles: &[[P3; 3]],
    origin: P3,
    direction: P3,
    tolerance: f64,
) -> Result<Vec<Vec<P2>>, String> {
    if !(tolerance.is_finite() && tolerance > 0.0) {
        return Err("the spun profile's tolerance must be greater than zero".to_owned());
    }
    if triangles.is_empty() {
        return Err("the body has no surface to spin".to_owned());
    }
    let map = |p: P3| -> P2 {
        let d = sub(p, origin);
        let t = dot(d, direction);
        let off = [
            d[0] - t * direction[0],
            d[1] - t * direction[1],
            d[2] - t * direction[2],
        ];
        [t, dot(off, off).sqrt()]
    };
    // The region's extent.
    let (mut lo, mut hi) = ([f64::INFINITY, 0.0], [f64::NEG_INFINITY, 0.0f64]);
    for tri in triangles {
        for p in tri {
            let q = map(*p);
            lo[0] = lo[0].min(q[0]);
            hi[0] = hi[0].max(q[0]);
            hi[1] = hi[1].max(q[1]);
        }
    }
    let span = (hi[0] - lo[0]).max(hi[1]);
    if !(span > 0.0) {
        return Err("the body has no extent about the axis".to_owned());
    }
    let cell = (tolerance / 2.0).max(span / MAX_CELLS as f64);
    // A border of empty cells all round (r below 0 too: a body on the axis
    // reaches r = 0, and the border there is no way out).
    let w = ((hi[0] - lo[0]) / cell).ceil() as usize + 3;
    let h = (hi[1] / cell).ceil() as usize + 3;
    let origin2 = [lo[0] - cell, -cell];
    let mut full = vec![false; w * h];
    let mut mark = |q: P2| {
        let x = ((q[0] - origin2[0]) / cell).floor();
        let y = ((q[1] - origin2[1]) / cell).floor();
        if x >= 0.0 && y >= 0.0 && (x as usize) < w && (y as usize) < h {
            full[y as usize * w + x as usize] = true;
        }
    };
    for tri in triangles {
        // Pieces no longer than half a cell, so that their images join.
        let longest = (0..3)
            .map(|i| {
                let d = sub(tri[(i + 1) % 3], tri[i]);
                dot(d, d).sqrt()
            })
            .fold(0.0, f64::max);
        let n = ((longest / (cell * 0.5)).ceil() as usize).clamp(1, 4000);
        for i in 0..=n {
            for j in 0..=(n - i) {
                let (u, v) = (i as f64 / n as f64, j as f64 / n as f64);
                let e1 = sub(tri[1], tri[0]);
                let e2 = sub(tri[2], tri[0]);
                let p = [
                    tri[0][0] + u * e1[0] + v * e2[0],
                    tri[0][1] + u * e1[1] + v * e2[1],
                    tri[0][2] + u * e1[2] + v * e2[2],
                ];
                mark(map(p));
            }
        }
    }
    // Outside: what joins the far ends and the far side without crossing
    // the surface. The near side (r = 0) is no way out.
    let mut outside = vec![false; w * h];
    let mut stack: Vec<(usize, usize)> = Vec::new();
    // The row below the axis (r below 0) is no way round: never entered.
    for y in 1..h {
        stack.push((0, y));
        stack.push((w - 1, y));
    }
    for x in 0..w {
        stack.push((x, h - 1));
    }
    while let Some((x, y)) = stack.pop() {
        let i = y * w + x;
        if outside[i] || full[i] {
            continue;
        }
        outside[i] = true;
        if x > 0 {
            stack.push((x - 1, y));
        }
        if x + 1 < w {
            stack.push((x + 1, y));
        }
        // Not below the axis's row: r below 0 is the border's only.
        if y > 1 {
            stack.push((x, y - 1));
        }
        if y + 1 < h {
            stack.push((x, y + 1));
        }
    }
    let inside = |x: isize, y: isize| -> bool {
        if x < 0 || y < 1 || x as usize >= w || y as usize >= h {
            return false;
        }
        !outside[y as usize * w + x as usize]
    };
    let mut loops = trace(w, h, &inside);
    // In (t, r), the cells' corners at their places; r = 0 where the trace
    // runs along the axis's row.
    for poly in &mut loops {
        for p in poly.iter_mut() {
            *p = [
                origin2[0] + p[0] * cell,
                (origin2[1] + p[1] * cell).max(0.0),
            ];
        }
        *poly = thin(poly, tolerance);
    }
    loops.retain(|p| p.len() >= 3);
    if loops.is_empty() {
        return Err("the body spun about the axis covers no area".to_owned());
    }
    Ok(loops)
}

/// The closed outlines of the cells `inside` takes, on the cells' corner
/// grid (corner (x, y) of cell (x, y) its lower left), each once and with
/// the region on its left.
fn trace(w: usize, h: usize, inside: &dyn Fn(isize, isize) -> bool) -> Vec<Vec<P2>> {
    // Edges between an inside cell and an outside one, directed with the
    // inside on the left; keyed by their start corner.
    let mut next: HashMap<(isize, isize), Vec<(isize, isize)>> = HashMap::new();
    for y in 0..=h as isize {
        for x in 0..=w as isize {
            let here = inside(x, y);
            // Below: cell (x, y - 1); left: cell (x - 1, y).
            if here != inside(x, y - 1) {
                // A horizontal edge at height y from x to x + 1.
                if here {
                    next.entry((x, y)).or_default().push((x + 1, y));
                } else {
                    next.entry((x + 1, y)).or_default().push((x, y));
                }
            }
            if here != inside(x - 1, y) {
                // A vertical edge at x from y to y + 1.
                if here {
                    next.entry((x, y + 1)).or_default().push((x, y));
                } else {
                    next.entry((x, y)).or_default().push((x, y + 1));
                }
            }
        }
    }
    let mut loops = Vec::new();
    while let Some(&start) = next.keys().next() {
        let mut poly = Vec::new();
        let mut at = start;
        loop {
            poly.push([at.0 as f64, at.1 as f64]);
            let Some(list) = next.get_mut(&at) else { break };
            let to = list.pop().expect("an edge");
            if list.is_empty() {
                next.remove(&at);
            }
            at = to;
            if at == start {
                break;
            }
        }
        // Corners only: points along a straight run left out.
        let mut corners = Vec::new();
        for i in 0..poly.len() {
            let (a, b, c) = (
                poly[(i + poly.len() - 1) % poly.len()],
                poly[i],
                poly[(i + 1) % poly.len()],
            );
            if (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0]) != 0.0 {
                corners.push(b);
            }
        }
        if corners.len() >= 3 {
            loops.push(corners);
        }
    }
    loops
}

fn distance_to_chord(p: P2, a: P2, b: P2) -> f64 {
    let d = [b[0] - a[0], b[1] - a[1]];
    let l = (d[0] * d[0] + d[1] * d[1]).sqrt();
    if l == 0.0 {
        return ((p[0] - a[0]).powi(2) + (p[1] - a[1]).powi(2)).sqrt();
    }
    ((p[0] - a[0]) * d[1] - (p[1] - a[1]) * d[0]).abs() / l
}

/// The closed polygon with the fewest of its points that keep every point
/// within `tolerance` of it (Douglas-Peucker, from its two farthest-apart
/// points).
fn thin(poly: &[P2], tolerance: f64) -> Vec<P2> {
    let n = poly.len();
    if n < 4 {
        return poly.to_vec();
    }
    let far = (1..n)
        .max_by(|&i, &j| {
            let d =
                |k: usize| (poly[k][0] - poly[0][0]).powi(2) + (poly[k][1] - poly[0][1]).powi(2);
            d(i).total_cmp(&d(j))
        })
        .expect("points");
    let mut keep = vec![false; n];
    keep[0] = true;
    keep[far] = true;
    let mut spans = vec![(0, far), (far, n)];
    while let Some((a, b)) = spans.pop() {
        let (pa, pb) = (poly[a % n], poly[b % n]);
        let (mut worst, mut at) = (0.0, a);
        for i in a + 1..b {
            let d = distance_to_chord(poly[i % n], pa, pb);
            if d > worst {
                worst = d;
                at = i;
            }
        }
        if worst > tolerance && at > a {
            keep[at % n] = true;
            spans.push((a, at));
            spans.push((at, b));
        }
    }
    poly.iter()
        .zip(&keep)
        .filter(|(_, k)| **k)
        .map(|(p, _)| *p)
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A box's surface triangles from `lo` to `hi`.
    fn cuboid(lo: P3, hi: P3) -> Vec<[P3; 3]> {
        let c = |i: usize| -> P3 {
            [
                if i & 1 == 1 { hi[0] } else { lo[0] },
                if i & 2 == 2 { hi[1] } else { lo[1] },
                if i & 4 == 4 { hi[2] } else { lo[2] },
            ]
        };
        let quads = [
            [0, 2, 3, 1],
            [4, 5, 7, 6],
            [0, 1, 5, 4],
            [2, 6, 7, 3],
            [0, 4, 6, 2],
            [1, 3, 7, 5],
        ];
        quads
            .iter()
            .flat_map(|q| [[c(q[0]), c(q[1]), c(q[2])], [c(q[0]), c(q[2]), c(q[3])]])
            .collect()
    }

    fn reach(loops: &[Vec<P2>]) -> (f64, f64, f64, f64) {
        let pts = loops.iter().flatten();
        let mut r = (
            f64::INFINITY,
            f64::NEG_INFINITY,
            f64::INFINITY,
            f64::NEG_INFINITY,
        );
        for p in pts {
            r = (r.0.min(p[0]), r.1.max(p[0]), r.2.min(p[1]), r.3.max(p[1]));
        }
        r
    }

    #[test]
    fn a_square_bar_on_the_axis_spins_to_its_half_diagonal() {
        // 10 x 10 across, 40 long along z.
        let bar = cuboid([-5.0, -5.0, 0.0], [5.0, 5.0, 40.0]);
        let loops = spun_profile(&bar, [0.0; 3], [0.0, 0.0, 1.0], 0.05).unwrap();
        assert_eq!(loops.len(), 1, "{loops:?}");
        let (t0, t1, r0, r1) = reach(&loops);
        assert!(
            (t0 - 0.0).abs() < 0.1 && (t1 - 40.0).abs() < 0.1,
            "{t0} {t1}"
        );
        assert!(r0.abs() < 1e-9, "down to the axis: {r0}");
        assert!((r1 - 50f64.sqrt()).abs() < 0.1, "{r1}");
    }

    #[test]
    fn a_block_off_the_axis_spins_to_a_ring() {
        // From 10 to 20 off the axis, 5 thick, 30 long.
        let block = cuboid([10.0, -2.5, 0.0], [20.0, 2.5, 30.0]);
        let loops = spun_profile(&block, [0.0; 3], [0.0, 0.0, 1.0], 0.05).unwrap();
        assert_eq!(loops.len(), 1, "{loops:?}");
        let (_, _, r0, r1) = reach(&loops);
        assert!((r0 - 10.0).abs() < 0.1, "the bore: {r0}");
        assert!((r1 - (400.0f64 + 6.25).sqrt()).abs() < 0.1, "{r1}");
    }

    #[test]
    fn a_bar_on_the_axis_is_one_rectangle() {
        let bar = cuboid([0.0, -5.0, -5.0], [40.0, 5.0, 5.0]);
        let loops = spun_profile(&bar, [0.0; 3], [1.0, 0.0, 0.0], 0.05).unwrap();
        assert_eq!(loops.len(), 1, "{loops:?}");
        assert_eq!(loops[0].len(), 4, "{loops:?}");
    }

    #[test]
    fn a_bad_tolerance_is_refused() {
        let bar = cuboid([-5.0, -5.0, 0.0], [5.0, 5.0, 40.0]);
        assert!(spun_profile(&bar, [0.0; 3], [0.0, 0.0, 1.0], 0.0).is_err());
    }
}
