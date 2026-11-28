// SPDX-License-Identifier: AGPL-3.0-or-later
//! PureCAD's SolidCraft sketch parity in the model: AutoConstrain from
//! Datum (`sketch.auto_constrain`'s `datum`) and Control Point Spline with
//! Knots (`sketch.spline`'s `knots`).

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

fn rejected(doc: &mut Document<MockKernel>, command: Value) -> String {
    doc.command(&command.to_string())
        .map(|r| panic!("{command} must fail, got {r}"))
        .unwrap_err()
        .to_string()
}

fn sketch(doc: &Document<MockKernel>) -> Value {
    serde_json::from_str(
        &doc.query(&json!({"query": "sketch", "uid": "F1"}).to_string())
            .unwrap(),
    )
    .unwrap()
}

fn new_sketch() -> Document<MockKernel> {
    let mut d = Document::new(MockKernel::default());
    command(&mut d, json!({"cmd": "sketch.create"}));
    d
}

/// The point at `at` in the sketch.
fn point_at(s: &Value, at: [f64; 2]) -> String {
    s["entities"]
        .as_array()
        .unwrap()
        .iter()
        .find(|e| {
            e["type"] == "point"
                && (e["at"][0].as_f64().unwrap() - at[0]).abs() < 1e-6
                && (e["at"][1].as_f64().unwrap() - at[1]).abs() < 1e-6
        })
        .unwrap_or_else(|| panic!("no point at {at:?}"))["id"]
        .as_str()
        .unwrap()
        .to_owned()
}

#[test]
fn positions_are_measured_from_the_datum_point() {
    let mut d = new_sketch();
    let corners = [[10.0, 5.0], [40.0, 5.0], [40.0, 25.0], [10.0, 25.0]];
    for i in 0..4 {
        command(
            &mut d,
            json!({"cmd": "sketch.add_line", "sketch": "F1", "start": corners[i],
                   "end": corners[(i + 1) % 4]}),
        );
    }
    // A free point apart from the rectangle, placed from the datum.
    command(&mut d, json!({"cmd": "sketch.add_point", "sketch": "F1", "at": [60.0, 40.0]}));
    command(
        &mut d,
        json!({"cmd": "sketch.auto_constrain", "sketch": "F1", "relations": true}),
    );
    let s = sketch(&d);
    let datum = point_at(&s, [10.0, 5.0]);
    let free = point_at(&s, [60.0, 40.0]);
    // Again from the datum: the free point's own positions are gone first.
    let mut d = new_sketch();
    for i in 0..4 {
        command(
            &mut d,
            json!({"cmd": "sketch.add_line", "sketch": "F1", "start": corners[i],
                   "end": corners[(i + 1) % 4]}),
        );
    }
    command(&mut d, json!({"cmd": "sketch.add_point", "sketch": "F1", "at": [60.0, 40.0]}));
    let result = command(
        &mut d,
        json!({"cmd": "sketch.auto_constrain", "sketch": "F1", "datum": datum}),
    );
    assert_eq!(result["dof"], json!(0), "{result}");
    let s = sketch(&d);
    let from_datum = s["dimensions"]
        .as_array()
        .unwrap()
        .iter()
        .filter(|k| {
            (k["type"] == "horizontal_distance" || k["type"] == "vertical_distance")
                && k["a"] == json!(datum)
                && k["b"] == json!(free)
        })
        .count();
    assert_eq!(from_datum, 2, "{}", s["dimensions"]);
}

#[test]
fn the_datum_must_be_a_point() {
    let mut d = new_sketch();
    command(
        &mut d,
        json!({"cmd": "sketch.add_line", "sketch": "F1", "start": [0.0, 0.0], "end": [5.0, 5.0]}),
    );
    let error = rejected(
        &mut d,
        json!({"cmd": "sketch.auto_constrain", "sketch": "F1", "datum": "c1"}),
    );
    assert!(error.contains("datum"), "{error}");
}

#[test]
fn a_control_point_spline_takes_its_knots() {
    let mut d = new_sketch();
    let points = json!([[0.0, 0.0], [10.0, 10.0], [20.0, 0.0], [30.0, 10.0], [40.0, 0.0]]);
    let knots = json!([0.0, 0.0, 0.0, 0.0, 0.3, 1.0, 1.0, 1.0, 1.0]);
    let result = command(
        &mut d,
        json!({"cmd": "sketch.spline", "sketch": "F1", "points": points, "degree": 3,
               "knots": knots}),
    );
    let id = result["made"][0].as_str().unwrap().to_owned();
    let s = sketch(&d);
    let spline = s["entities"]
        .as_array()
        .unwrap()
        .iter()
        .find(|e| e["id"] == json!(id))
        .unwrap()
        .clone();
    assert_eq!(spline["knots"], knots, "{spline}");
}

#[test]
fn wrong_knots_are_refused_in_words() {
    let mut d = new_sketch();
    let points = json!([[0.0, 0.0], [10.0, 10.0], [20.0, 0.0], [30.0, 10.0]]);
    for (knots, word) in [
        (json!([0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0]), "needs 8 knots"),
        (json!([0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.5]), "never fall"),
        (json!([0.0, 0.0, 0.1, 0.2, 0.8, 1.0, 1.0, 1.0]), "clamped"),
    ] {
        let error = rejected(
            &mut d,
            json!({"cmd": "sketch.spline", "sketch": "F1", "points": points, "degree": 3,
                   "knots": knots}),
        );
        assert!(error.contains(word), "{error}");
    }
}
