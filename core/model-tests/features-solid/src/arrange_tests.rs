// SPDX-License-Identifier: AGPL-3.0-or-later
//! PureCAD: Arrange (Fusion's Modify › Arrange, `features::arrange`): bodies
//! laid side by side on a plane, the first copy the body moved and the
//! others new bodies, none overlapping, all on the plane and inside the
//! envelope.

use serde_json::{Value, json};

use mitcad_model::Document;
use mitcad_model::testing::MockKernel;
use mitcad_model_api::DocumentApi;

fn command(doc: &mut Document<MockKernel>, command: Value) -> Value {
    let result = doc
        .command(&command.to_string())
        .unwrap_or_else(|e| panic!("{command}: {e}"));
    serde_json::from_str(&result).unwrap()
}

fn add_box(doc: &mut Document<MockKernel>, corner: [f64; 2], size: [f64; 3]) -> String {
    let added = command(
        doc,
        json!({"cmd": "add_feature", "def": {"type": "box", "plane": "xy", "corner": corner,
               "length": size[0], "width": size[1], "height": size[2], "operation": "new_body"}}),
    );
    format!("{}.b0", added["uid"].as_str().unwrap())
}

/// Every body's box: (uid, min, max).
fn boxes(doc: &Document<MockKernel>) -> Vec<(String, [f64; 3], [f64; 3])> {
    doc.bodies()
        .into_iter()
        .filter_map(|body| {
            let b = body.shape.bounds?;
            Some((body.uid.to_string(), b.min, b.max))
        })
        .collect()
}

#[test]
fn four_boxes_lie_on_the_plane_side_by_side() {
    let mut doc = Document::new(MockKernel::default());
    // Up in the air and off to one side.
    let body = add_box(&mut doc, [50.0, 40.0], [10.0, 10.0, 5.0]);
    command(&mut doc, json!({"cmd": "add_feature", "def": {"type": "move", "bodies": [body],
        "transform": {"type": "translate_xyz", "x": 0, "y": 0, "z": 30}}}));
    let added = command(
        &mut doc,
        json!({"cmd": "add_feature", "def": {"type": "arrange",
            "objects": [{"body": body, "quantity": 4, "rotation": "none"}],
            "envelopes": [{"type": "plane", "plane": "xy", "width": 25, "height": 25}],
            "spacing": 1}}),
    );
    assert!(added["uid"].is_string(), "{added}");
    let boxes = boxes(&doc);
    assert_eq!(boxes.len(), 4, "{boxes:?}");
    // The body itself is one of them, moved.
    assert!(boxes.iter().any(|(uid, _, _)| *uid == body), "{boxes:?}");
    for (uid, min, max) in &boxes {
        assert!(min[2].abs() < 1e-6, "{uid} rests on the plane: {min:?}");
        assert!((max[2] - 5.0).abs() < 1e-6, "{uid}: {max:?}");
        for axis in 0..2 {
            assert!(min[axis] > -1e-6 && max[axis] < 25.0 + 1e-6, "{uid} inside: {min:?} {max:?}");
        }
    }
    for (i, a) in boxes.iter().enumerate() {
        for b in &boxes[..i] {
            let apart = (0..2).any(|k| a.1[k] >= b.2[k] + 1.0 - 1e-3 || b.1[k] >= a.2[k] + 1.0 - 1e-3);
            assert!(apart, "{} and {} keep the spacing: {a:?} {b:?}", a.0, b.0);
        }
    }
}

#[test]
fn copies_leave_the_body_where_it_was() {
    let mut doc = Document::new(MockKernel::default());
    let body = add_box(&mut doc, [50.0, 40.0], [10.0, 10.0, 5.0]);
    command(
        &mut doc,
        json!({"cmd": "add_feature", "def": {"type": "arrange",
            "objects": [{"body": body, "quantity": 2}],
            "envelopes": [{"type": "plane", "plane": "xy", "width": 30, "height": 12}],
            "copies": true}}),
    );
    let boxes = boxes(&doc);
    assert_eq!(boxes.len(), 3, "{boxes:?}");
    let own = boxes.iter().find(|(uid, _, _)| *uid == body).unwrap();
    assert_eq!(own.1, [50.0, 40.0, 0.0], "{own:?}");
}

#[test]
fn too_many_are_refused_unless_partial() {
    let mut doc = Document::new(MockKernel::default());
    let body = add_box(&mut doc, [0.0, 0.0], [10.0, 10.0, 5.0]);
    let def = json!({"type": "arrange",
        "objects": [{"body": body, "quantity": 3, "rotation": "none"}],
        "envelopes": [{"type": "plane", "plane": "xy", "width": 21, "height": 10.5}]});
    let refused = doc
        .command(&json!({"cmd": "add_feature", "def": def}).to_string())
        .map(|r| r.to_string())
        .unwrap_or_else(|e| e.to_string());
    assert!(refused.contains("not everything fits"), "{refused}");
    let mut partial = def.clone();
    partial["partial"] = json!(true);
    command(&mut doc, json!({"cmd": "add_feature", "def": partial}));
    assert_eq!(boxes(&doc).len(), 2);
}
