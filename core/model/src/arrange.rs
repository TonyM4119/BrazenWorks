// SPDX-License-Identifier: AGPL-3.0-or-later
//! PureCAD: the layout of Arrange (`features::arrange`, as Fusion's Modify ›
//! Arrange): copies of flat shapes placed side by side inside envelopes,
//! for cutting or printing. Pure 2D; the feature gives each body's
//! footprint on the plane and moves the bodies where this puts them.
//!
//! Shapes are rasters: each footprint and envelope is filled into a grid of
//! square cells (a cell is the larger envelope side over [`CELLS`], at
//! least the spacing's quarter), so a true shape is its outline to within
//! a cell, holes and notches included. Bounding Box makes each footprint
//! its box. A copy goes where it first fits scanning from the envelope's
//! lower left corner, row by row, at each rotation the item allows; the
//! rotation that puts it lowest wins (then leftmost). Items go in their
//! priority's order (1 first), larger ones first within a priority; filler
//! items last, as many copies as still fit. The spacing keeps copies apart
//! (each placed footprint grown by it); the frame keeps them off the
//! envelope's edges. Without part-in-part a footprint's holes count as
//! filled, so nothing goes inside another copy.

use std::f64::consts::PI;

/// About how many cells an envelope's longer side gets.
pub const CELLS: f64 = 480.0;

/// At most this many filler copies, so that a tiny filler ends.
pub const MAX_FILLERS: usize = 2000;

pub type P2 = [f64; 2];

/// A flat shape: closed polygons filled even-odd (an outline and its
/// holes), and triangles filled each.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Shape2 {
    pub polygons: Vec<Vec<P2>>,
    pub triangles: Vec<[P2; 3]>,
}

impl Shape2 {
    pub fn rectangle(low: P2, high: P2) -> Self {
        Self {
            polygons: vec![vec![low, [high[0], low[1]], high, [low[0], high[1]]]],
            triangles: Vec::new(),
        }
    }

    fn points(&self) -> impl Iterator<Item = &P2> {
        self.polygons
            .iter()
            .flatten()
            .chain(self.triangles.iter().flatten())
    }

    fn bounds(&self) -> Option<(P2, P2)> {
        let mut it = self.points();
        let first = *it.next()?;
        Some(it.fold((first, first), |(lo, hi), p| {
            (
                [lo[0].min(p[0]), lo[1].min(p[1])],
                [hi[0].max(p[0]), hi[1].max(p[1])],
            )
        }))
    }

    fn mapped(&self, f: impl Fn(P2) -> P2) -> Self {
        Self {
            polygons: self
                .polygons
                .iter()
                .map(|poly| poly.iter().map(|p| f(*p)).collect())
                .collect(),
            triangles: self
                .triangles
                .iter()
                .map(|t| [f(t[0]), f(t[1]), f(t[2])])
                .collect(),
        }
    }
}

/// Which turns a copy may take.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Rotations {
    /// As it is.
    None,
    /// As it is or half a turn.
    Half,
    /// Quarter turns.
    Quarter,
    /// Every 15 degrees.
    All,
}

impl Rotations {
    fn angles(self) -> Vec<f64> {
        let steps = match self {
            Rotations::None => 1,
            Rotations::Half => 2,
            Rotations::Quarter => 4,
            Rotations::All => 24,
        };
        (0..steps)
            .map(|i| 2.0 * PI * i as f64 / steps as f64)
            .collect()
    }
}

/// The envelope's grain: copies keep their own x axis along it (as they
/// are or half a turn).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Grain {
    X,
    Y,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Solver {
    TrueShape,
    BoundingBox,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Item {
    pub shape: Shape2,
    pub quantity: usize,
    pub rotations: Rotations,
    /// 1 first.
    pub priority: i32,
    /// Placed last, as many as fit (`quantity` ignored).
    pub filler: bool,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Options {
    pub solver: Solver,
    /// Between copies, mm.
    pub spacing: f64,
    /// Kept clear inside the envelopes' edges, mm.
    pub frame: f64,
    pub part_in_part: bool,
    /// Copies that do not fit are left out; else an error.
    pub partial: bool,
    pub grain: Option<Grain>,
}

/// Where a copy goes: in `envelope`, a point `p` of its item's shape lands
/// at `rotate(p, angle) + offset`.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Placement {
    pub item: usize,
    pub copy: usize,
    pub envelope: usize,
    pub angle: f64,
    pub offset: P2,
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Layout {
    pub placements: Vec<Placement>,
    /// How many copies of each item did not fit (fillers: 0).
    pub left_out: Vec<usize>,
    /// The share (0 to 1) of the envelopes' area the copies cover.
    pub used: f64,
}

/// How many cells a length takes (a hair over a whole number of cells is
/// that number).
fn cells(length: f64, cell: f64) -> usize {
    ((length / cell - 1e-6).ceil() as usize).max(1)
}

fn rotate(p: P2, angle: f64) -> P2 {
    let (s, c) = angle.sin_cos();
    [c * p[0] - s * p[1], s * p[0] + c * p[1]]
}

/// A grid of cells, row by row, each row whole 64-bit words with one spare.
#[derive(Debug, Clone)]
struct Grid {
    w: usize,
    h: usize,
    words: usize,
    bits: Vec<u64>,
}

impl Grid {
    fn new(w: usize, h: usize) -> Self {
        let words = w.div_ceil(64) + 1;
        Self {
            w,
            h,
            words,
            bits: vec![0; words * h],
        }
    }

    fn row(&self, y: usize) -> &[u64] {
        &self.bits[y * self.words..(y + 1) * self.words]
    }

    fn get(&self, x: usize, y: usize) -> bool {
        self.bits[y * self.words + x / 64] >> (x % 64) & 1 == 1
    }

    fn set(&mut self, x: usize, y: usize) {
        self.bits[y * self.words + x / 64] |= 1 << (x % 64);
    }

    fn count(&self) -> usize {
        self.bits.iter().map(|w| w.count_ones() as usize).sum()
    }

    /// Fills the cells whose middles `shape` covers, the grid's cell (0, 0)
    /// at `low` and `cell` wide.
    fn fill(&mut self, shape: &Shape2, low: P2, cell: f64) {
        let mut spans = |edges: &[(P2, P2)], even_odd: bool| {
            for y in 0..self.h {
                let cy = low[1] + (y as f64 + 0.5) * cell;
                let mut xs: Vec<f64> = edges
                    .iter()
                    .filter(|(a, b)| (a[1] <= cy) != (b[1] <= cy))
                    .map(|(a, b)| a[0] + (cy - a[1]) / (b[1] - a[1]) * (b[0] - a[0]))
                    .collect();
                xs.sort_by(f64::total_cmp);
                let pairs = if even_odd {
                    xs.len() / 2
                } else {
                    xs.len().min(2) / 2
                };
                for k in 0..pairs {
                    let (x0, x1) = (xs[2 * k], xs[2 * k + 1]);
                    let from = ((x0 - low[0]) / cell - 0.5).ceil().max(0.0) as usize;
                    let to = ((x1 - low[0]) / cell - 0.5).floor();
                    if to < 0.0 {
                        continue;
                    }
                    for x in from..=(to as usize).min(self.w.saturating_sub(1)) {
                        self.set(x, y);
                    }
                }
            }
        };
        let mut edges = Vec::new();
        for poly in &shape.polygons {
            for i in 0..poly.len() {
                edges.push((poly[i], poly[(i + 1) % poly.len()]));
            }
        }
        if !edges.is_empty() {
            spans(&edges, true);
        }
        for t in &shape.triangles {
            spans(&[(t[0], t[1]), (t[1], t[2]), (t[2], t[0])], false);
        }
        // Thin strokes no middle falls in: the cells of the corners too.
        for p in shape.triangles.iter().flatten() {
            let x = ((p[0] - low[0]) / cell).floor();
            let y = ((p[1] - low[1]) / cell).floor();
            if x >= 0.0 && y >= 0.0 && (x as usize) < self.w && (y as usize) < self.h {
                self.set(x as usize, y as usize);
            }
        }
    }

    /// Every cell within `k` cells (across or along) of a full one, full.
    fn grown(&self, k: usize) -> Grid {
        if k == 0 {
            return self.clone();
        }
        let mut across = Grid::new(self.w + 2 * k, self.h + 2 * k);
        for y in 0..self.h {
            for x in 0..self.w {
                if self.get(x, y) {
                    for dx in 0..=2 * k {
                        across.set(x + dx, y + k);
                    }
                }
            }
        }
        let mut out = Grid::new(across.w, across.h);
        for y in 0..across.h {
            for x in 0..across.w {
                if across.get(x, y) {
                    for dy in y.saturating_sub(k)..=(y + k).min(across.h - 1) {
                        out.set(x, dy);
                    }
                }
            }
        }
        out
    }

    /// The empty cells no path of empty cells joins to the edge, full.
    fn holes_filled(&self) -> Grid {
        let mut outside = vec![false; self.w * self.h];
        let mut stack: Vec<(usize, usize)> = Vec::new();
        for x in 0..self.w {
            stack.push((x, 0));
            stack.push((x, self.h - 1));
        }
        for y in 0..self.h {
            stack.push((0, y));
            stack.push((self.w - 1, y));
        }
        while let Some((x, y)) = stack.pop() {
            let i = y * self.w + x;
            if outside[i] || self.get(x, y) {
                continue;
            }
            outside[i] = true;
            if x > 0 {
                stack.push((x - 1, y));
            }
            if x + 1 < self.w {
                stack.push((x + 1, y));
            }
            if y > 0 {
                stack.push((x, y - 1));
            }
            if y + 1 < self.h {
                stack.push((x, y + 1));
            }
        }
        let mut out = self.clone();
        for y in 0..self.h {
            for x in 0..self.w {
                if !outside[y * self.w + x] {
                    out.set(x, y);
                }
            }
        }
        out
    }

    /// Whether `part` with its cell (0, 0) on this grid's (`gx`, `gy`)
    /// meets a full cell (or leaves the grid).
    fn meets(&self, part: &Grid, gx: usize, gy: usize) -> bool {
        if gx + part.w > self.w || gy + part.h > self.h {
            return true;
        }
        let (word, shift) = (gx / 64, gx % 64);
        for y in 0..part.h {
            let own = self.row(gy + y);
            for (i, &bits) in part.row(y).iter().enumerate() {
                if bits == 0 {
                    continue;
                }
                if (bits << shift) & own[word + i] != 0 {
                    return true;
                }
                if shift > 0
                    && word + i + 1 < self.words
                    && (bits >> (64 - shift)) & own[word + i + 1] != 0
                {
                    return true;
                }
            }
        }
        false
    }

    /// `part`'s full cells set here, its (0, 0) on (`gx`, `gy`), as far as
    /// the grid goes.
    fn stamp(&mut self, part: &Grid, gx: isize, gy: isize) {
        for y in 0..part.h {
            for x in 0..part.w {
                let (tx, ty) = (gx + x as isize, gy + y as isize);
                if part.get(x, y)
                    && tx >= 0
                    && ty >= 0
                    && (tx as usize) < self.w
                    && (ty as usize) < self.h
                {
                    self.set(tx as usize, ty as usize);
                }
            }
        }
    }
}

/// An item turned by an angle and filled into cells: its grid, the grid
/// grown by the spacing, and where its cell (0, 0) is in its turned shape's
/// coordinates.
struct Turned {
    angle: f64,
    grid: Grid,
    grown: Grid,
    grow: usize,
    low: P2,
}

fn turned(item: &Item, angle: f64, cell: f64, options: &Options) -> Option<Turned> {
    let shape = item.shape.mapped(|p| rotate(p, angle));
    let (lo, hi) = shape.bounds()?;
    let w = cells(hi[0] - lo[0], cell);
    let h = cells(hi[1] - lo[1], cell);
    let mut grid = Grid::new(w, h);
    match options.solver {
        Solver::BoundingBox => {
            for y in 0..h {
                for x in 0..w {
                    grid.set(x, y);
                }
            }
        }
        Solver::TrueShape => {
            grid.fill(&shape, lo, cell);
            if !options.part_in_part {
                grid = grid.holes_filled();
            }
        }
    }
    if grid.count() == 0 {
        return None;
    }
    let grow = (options.spacing.max(0.0) / cell).ceil() as usize;
    let grown = grid.grown(grow);
    Some(Turned {
        angle,
        grid,
        grown,
        grow,
        low: lo,
    })
}

/// The angles an item may take with the envelope's grain.
fn allowed(item: &Item, options: &Options) -> Vec<f64> {
    let mut angles = match options.solver {
        // A box turns only by quarter turns.
        Solver::BoundingBox => match item.rotations {
            Rotations::None => Rotations::None,
            Rotations::Half => Rotations::Half,
            _ => Rotations::Quarter,
        }
        .angles(),
        Solver::TrueShape => item.rotations.angles(),
    };
    if let Some(grain) = options.grain {
        let along = |a: f64| {
            let c = a.cos().abs();
            match grain {
                Grain::X => c > 1.0 - 1e-9,
                Grain::Y => c < 1e-9,
            }
        };
        angles.retain(|a| along(*a));
        if angles.is_empty() {
            angles = match grain {
                Grain::X => vec![0.0],
                Grain::Y => vec![PI / 2.0],
            };
        }
    }
    angles
}

struct Sheet {
    low: P2,
    /// Full where nothing may go: outside the envelope, its frame, the
    /// copies placed (grown by the spacing).
    taken: Grid,
    area: f64,
}

pub fn arrange(items: &[Item], envelopes: &[Shape2], options: &Options) -> Result<Layout, String> {
    if envelopes.is_empty() {
        return Err("arrange needs an envelope: a sketch profile, a face or a plane".to_owned());
    }
    if items.is_empty() {
        return Err("arrange needs something to arrange".to_owned());
    }
    if !(options.spacing.is_finite() && options.spacing >= 0.0) {
        return Err("the object spacing must be zero or more".to_owned());
    }
    if !(options.frame.is_finite() && options.frame >= 0.0) {
        return Err("the frame width must be zero or more".to_owned());
    }
    // One cell size for every envelope.
    let mut longest: f64 = 0.0;
    for e in envelopes {
        let (lo, hi) = e.bounds().ok_or("an envelope has no area to arrange in")?;
        longest = longest.max(hi[0] - lo[0]).max(hi[1] - lo[1]);
    }
    if !(longest > 0.0) {
        return Err("an envelope has no area to arrange in".to_owned());
    }
    let mut cell = longest / CELLS;
    if options.spacing > 0.0 {
        cell = cell.min(options.spacing / 2.0).max(longest / (4.0 * CELLS));
    }
    let mut sheets: Vec<Sheet> = Vec::new();
    for e in envelopes {
        let (lo, hi) = e.bounds().expect("bounds above");
        let w = cells(hi[0] - lo[0], cell);
        let h = cells(hi[1] - lo[1], cell);
        let mut inside = Grid::new(w, h);
        inside.fill(e, lo, cell);
        let area = inside.count() as f64 * cell * cell;
        if area <= 0.0 {
            return Err("an envelope has no area to arrange in".to_owned());
        }
        // Outside taken, then grown by the frame (from a border of cells
        // outside the grid too).
        let mut outside = Grid::new(w + 2, h + 2);
        for y in 0..h + 2 {
            for x in 0..w + 2 {
                if x == 0 || y == 0 || x == w + 1 || y == h + 1 || !inside.get(x - 1, y - 1) {
                    outside.set(x, y);
                }
            }
        }
        let k = (options.frame / cell).ceil() as usize;
        let grown = outside.grown(k);
        let mut taken = Grid::new(w, h);
        for y in 0..h {
            for x in 0..w {
                if grown.get(x + 1 + k, y + 1 + k) {
                    taken.set(x, y);
                }
            }
        }
        sheets.push(Sheet {
            low: lo,
            taken,
            area,
        });
    }

    // The order: priority, then larger first; fillers after.
    let mut order: Vec<usize> = (0..items.len()).collect();
    let area = |i: usize| {
        items[i]
            .shape
            .bounds()
            .map_or(0.0, |(lo, hi)| (hi[0] - lo[0]) * (hi[1] - lo[1]))
    };
    order.sort_by(|&a, &b| {
        (items[a].filler, items[a].priority)
            .cmp(&(items[b].filler, items[b].priority))
            .then(area(b).total_cmp(&area(a)))
    });
    let mut layout = Layout {
        left_out: vec![0; items.len()],
        ..Layout::default()
    };
    let mut covered = 0.0;
    for &i in &order {
        let item = &items[i];
        let turns: Vec<Turned> = allowed(item, options)
            .into_iter()
            .filter_map(|a| turned(item, a, cell, options))
            .collect();
        if turns.is_empty() {
            return Err(format!("object {} has no footprint on the plane", i + 1));
        }
        let wanted = if item.filler {
            MAX_FILLERS
        } else {
            item.quantity
        };
        let mut copy = 0;
        while copy < wanted {
            let Some((s, t, gx, gy)) = place(&sheets, &turns) else {
                break;
            };
            let turn = &turns[t];
            let sheet = &mut sheets[s];
            sheet.taken.stamp(
                &turn.grown,
                gx as isize - turn.grow as isize,
                gy as isize - turn.grow as isize,
            );
            covered += turn.grid.count() as f64 * cell * cell;
            // The turned shape's low corner lands on the cell's corner.
            let corner = [
                sheet.low[0] + gx as f64 * cell,
                sheet.low[1] + gy as f64 * cell,
            ];
            layout.placements.push(Placement {
                item: i,
                copy,
                envelope: s,
                angle: turn.angle,
                offset: [corner[0] - turn.low[0], corner[1] - turn.low[1]],
            });
            copy += 1;
        }
        if !item.filler {
            layout.left_out[i] = wanted - copy;
        }
    }
    let missing: usize = layout.left_out.iter().sum();
    if missing > 0 && !options.partial {
        let which: Vec<String> = layout
            .left_out
            .iter()
            .enumerate()
            .filter(|(_, n)| **n > 0)
            .map(|(i, n)| format!("{n} of object {}", i + 1))
            .collect();
        return Err(format!(
            "not everything fits in the envelopes: {} left over (turn on Allow Partial Arrange to place what fits)",
            which.join(", ")
        ));
    }
    let total: f64 = sheets.iter().map(|s| s.area).sum();
    layout.used = (covered / total).min(1.0);
    Ok(layout)
}

/// The lowest, then leftmost, place any turn fits in, in the first sheet
/// that takes it: (sheet, turn, x, y).
fn place(sheets: &[Sheet], turns: &[Turned]) -> Option<(usize, usize, usize, usize)> {
    for (s, sheet) in sheets.iter().enumerate() {
        let free = sheet.taken.w * sheet.taken.h - sheet.taken.count();
        let mut best: Option<(usize, usize, usize)> = None;
        for (t, turn) in turns.iter().enumerate() {
            if turn.grid.count() > free {
                continue;
            }
            let limit = best.map_or(sheet.taken.h, |(_, _, y)| y + 1);
            'rows: for gy in 0..limit.min((sheet.taken.h + 1).saturating_sub(turn.grid.h)) {
                for gx in 0..=sheet.taken.w.saturating_sub(turn.grid.w) {
                    if !sheet.taken.meets(&turn.grid, gx, gy) {
                        let better = match best {
                            None => true,
                            Some((_, bx, by)) => (gy, gx) < (by, bx),
                        };
                        if better {
                            best = Some((t, gx, gy));
                        }
                        break 'rows;
                    }
                }
            }
        }
        if let Some((t, gx, gy)) = best {
            return Some((s, t, gx, gy));
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    fn square(size: f64) -> Shape2 {
        Shape2::rectangle([0.0, 0.0], [size, size])
    }

    fn options() -> Options {
        Options {
            solver: Solver::TrueShape,
            spacing: 0.0,
            frame: 0.0,
            part_in_part: false,
            partial: true,
            grain: None,
        }
    }

    /// The copies' footprints in the envelope, each its four corners.
    fn corners(items: &[Item], layout: &Layout) -> Vec<Vec<P2>> {
        layout
            .placements
            .iter()
            .map(|p| {
                items[p.item].shape.polygons[0]
                    .iter()
                    .map(|q| {
                        let r = rotate(*q, p.angle);
                        [r[0] + p.offset[0], r[1] + p.offset[1]]
                    })
                    .collect()
            })
            .collect()
    }

    #[test]
    fn four_squares_fill_a_sheet_twice_their_size() {
        let items = [Item {
            shape: square(10.0),
            quantity: 4,
            rotations: Rotations::None,
            priority: 1,
            filler: false,
        }];
        let layout = arrange(&items, &[square(20.0)], &options()).unwrap();
        assert_eq!(layout.placements.len(), 4);
        assert_eq!(layout.left_out, vec![0]);
        for c in corners(&items, &layout) {
            for p in c {
                assert!(
                    (-0.1..=20.1).contains(&p[0]) && (-0.1..=20.1).contains(&p[1]),
                    "{p:?}"
                );
            }
        }
        assert!(layout.used > 0.95, "{}", layout.used);
    }

    #[test]
    fn what_does_not_fit_is_left_out_or_refused() {
        let items = [Item {
            shape: square(10.0),
            quantity: 5,
            rotations: Rotations::None,
            priority: 1,
            filler: false,
        }];
        let layout = arrange(&items, &[square(20.0)], &options()).unwrap();
        assert_eq!(layout.placements.len(), 4);
        assert_eq!(layout.left_out, vec![1]);
        let strict = Options {
            partial: false,
            ..options()
        };
        let error = arrange(&items, &[square(20.0)], &strict).unwrap_err();
        assert!(error.contains("1 of object 1"), "{error}");
    }

    #[test]
    fn spacing_and_frame_keep_copies_apart_and_off_the_edge() {
        let items = [Item {
            shape: square(10.0),
            quantity: 4,
            rotations: Rotations::None,
            priority: 1,
            filler: false,
        }];
        let spaced = Options {
            spacing: 2.0,
            frame: 1.0,
            ..options()
        };
        // 1 + 10 + 2 + 10 + 1 = 24: four fit in 24, not in 22.
        assert_eq!(
            arrange(&items, &[square(24.5)], &spaced)
                .unwrap()
                .placements
                .len(),
            4
        );
        assert_eq!(
            arrange(&items, &[square(22.0)], &spaced)
                .unwrap()
                .placements
                .len(),
            1
        );
    }

    #[test]
    fn a_long_part_turns_to_fit() {
        let bar = Shape2::rectangle([0.0, 0.0], [5.0, 30.0]);
        let items = [Item {
            shape: bar,
            quantity: 2,
            rotations: Rotations::Quarter,
            priority: 1,
            filler: false,
        }];
        let sheet = Shape2::rectangle([0.0, 0.0], [32.0, 11.0]);
        let layout = arrange(&items, &[sheet], &options()).unwrap();
        assert_eq!(layout.placements.len(), 2);
        for p in &layout.placements {
            assert!((p.angle - PI / 2.0).abs() < 1e-9 || (p.angle - 3.0 * PI / 2.0).abs() < 1e-9);
        }
        // With the grain along x a bar cannot turn: none fits.
        let grained = Options {
            grain: Some(Grain::X),
            ..options()
        };
        assert_eq!(
            arrange(
                &items,
                &[Shape2::rectangle([0.0, 0.0], [32.0, 11.0])],
                &grained
            )
            .unwrap()
            .placements
            .len(),
            0
        );
    }

    #[test]
    fn part_in_part_places_a_small_part_in_a_hole() {
        // A 30 mm frame with a 20 mm hole, and a 10 mm square.
        let ring = Shape2 {
            polygons: vec![
                vec![[0.0, 0.0], [30.0, 0.0], [30.0, 30.0], [0.0, 30.0]],
                vec![[5.0, 5.0], [25.0, 5.0], [25.0, 25.0], [5.0, 25.0]],
            ],
            triangles: Vec::new(),
        };
        let items = [
            Item {
                shape: ring,
                quantity: 1,
                rotations: Rotations::None,
                priority: 1,
                filler: false,
            },
            Item {
                shape: square(10.0),
                quantity: 1,
                rotations: Rotations::None,
                priority: 2,
                filler: false,
            },
        ];
        let sheet = Shape2::rectangle([0.0, 0.0], [31.0, 31.0]);
        assert_eq!(
            arrange(&items, &[sheet.clone()], &options())
                .unwrap()
                .placements
                .len(),
            1
        );
        let inside = Options {
            part_in_part: true,
            ..options()
        };
        assert_eq!(
            arrange(&items, &[sheet], &inside).unwrap().placements.len(),
            2
        );
    }

    #[test]
    fn fillers_fill_what_is_left() {
        let items = [Item {
            shape: square(5.0),
            quantity: 1,
            rotations: Rotations::None,
            priority: 1,
            filler: true,
        }];
        let layout = arrange(&items, &[square(20.0)], &options()).unwrap();
        assert_eq!(layout.placements.len(), 16);
        assert_eq!(layout.left_out, vec![0]);
    }

    #[test]
    fn overflow_goes_to_the_next_envelope() {
        let items = [Item {
            shape: square(10.0),
            quantity: 3,
            rotations: Rotations::None,
            priority: 1,
            filler: false,
        }];
        let layout = arrange(&items, &[square(10.5), square(20.0)], &options()).unwrap();
        let envelopes: Vec<usize> = layout.placements.iter().map(|p| p.envelope).collect();
        assert_eq!(envelopes, vec![0, 1, 1]);
    }
}
