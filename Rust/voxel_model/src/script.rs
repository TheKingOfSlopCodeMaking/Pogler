//! The modelling language: Rhai scripts with functions that build voxels.
//!
//! The full reference with examples is in `Docs/Modeling.md`. In short:
//!
//! ```text
//! model(120, 80, 120);                                   // size in voxels, y is up
//! material("stone", "#b9ab8e", #{ vary: 0.12 });         // afterwards `stone` is a paint
//! material("lamp", "#ffcf70", #{ emissive: 6.0 });
//! name("wall", blocks(stone, 14, 7, 14));                // cut stones, one shade each
//! push(); mirror("x", 60); repeat(4, 0, 0, 30);
//! lathe(wall, 20, 0, 15, [[8, 0], [8, 6], [5, 9], [5, 60]], #{ flutes: 8, depth: 1.5 });
//! pop();
//! ```
//!
//! Scripts can only read other scripts next to them (`import`); there is no other file or system
//! access, and the work a script can do is limited.

use std::cell::RefCell;
use std::collections::HashMap;
use std::path::Path;
use std::rc::Rc;

use rhai::module_resolvers::FileModuleResolver;
use rhai::{Array, Dynamic, Engine, EvalAltResult, Map, Position};

use crate::raster::{Brush, Fill, Grid, Mode, Shape, Transform, hash, noise};
use crate::{Environment, Model, PaletteEntry, View, check_size};

type Fallible<T> = Result<T, Box<EvalAltResult>>;

/// Script operations (not voxels) before a script is stopped.
const MAX_OPERATIONS: u64 = 400_000_000;
/// Voxels tested before a script is stopped.
const MAX_WORK: u64 = 60_000_000_000;
const MAX_COPIES: usize = 200_000;

fn fail<T>(message: impl Into<String>) -> Fallible<T> {
    Err(Box::new(EvalAltResult::ErrorRuntime(Dynamic::from(message.into()), Position::NONE)))
}

fn number(what: &str, value: &Dynamic) -> Fallible<f64> {
    let v = value.as_float().or_else(|_| value.as_int().map(|i| i as f64));
    match v {
        Ok(v) if v.is_finite() => Ok(v),
        Ok(_) => fail(format!("{what} is not a finite number")),
        Err(kind) => fail(format!("{what} must be a number, not {kind}")),
    }
}

/// Reads options from a map and complains about the ones it does not know.
struct Options<'a> {
    of: &'a str,
    map: Map,
}

impl<'a> Options<'a> {
    fn new(of: &'a str, map: Map, known: &[&str]) -> Fallible<Self> {
        for key in map.keys() {
            if !known.contains(&key.as_str()) {
                return fail(format!("{of}: unknown option '{key}' (known: {})", known.join(", ")));
            }
        }
        Ok(Self { of, map })
    }
    fn number(&self, key: &str, default: f64) -> Fallible<f64> {
        self.map.get(key).map_or(Ok(default), |v| number(&format!("{}: {key}", self.of), v))
    }
    fn text(&self, key: &str) -> Fallible<Option<String>> {
        let Some(v) = self.map.get(key) else { return Ok(None) };
        match v.clone().into_string() {
            Ok(s) => Ok(Some(s)),
            Err(kind) => fail(format!("{}: {key} must be text, not {kind}", self.of)),
        }
    }
    fn paint(&self, key: &str) -> Fallible<Option<Paint>> {
        let Some(v) = self.map.get(key) else { return Ok(None) };
        match v.clone().try_cast::<Paint>() {
            Some(p) => Ok(Some(p)),
            None => fail(format!("{}: {key} must be a material or pattern", self.of)),
        }
    }
}

fn color(text: &str) -> Fallible<[u8; 3]> {
    let digits = text.strip_prefix('#').unwrap_or("");
    match (digits.len(), u32::from_str_radix(digits, 16)) {
        (6, Ok(v)) => Ok([(v >> 16) as u8, (v >> 8) as u8, v as u8]),
        _ => fail(format!("'{text}' is not a colour like \"#c8a070\"")),
    }
}

fn axis(text: &str) -> Fallible<usize> {
    match text {
        "x" => Ok(0),
        "y" => Ok(1),
        "z" => Ok(2),
        _ => fail(format!("'{text}' is not an axis: use \"x\", \"y\" or \"z\"")),
    }
}

/// `[[a, b], ...]`
fn pairs(what: &str, list: &Array, least: usize) -> Fallible<Vec<(f64, f64)>> {
    let points = list
        .iter()
        .map(|p| match p.read_lock::<Array>() {
            Some(p) if p.len() == 2 => Ok((number(what, &p[0])?, number(what, &p[1])?)),
            _ => fail(format!("{what} must be a list of pairs like [[4, 0], [4, 10]]")),
        })
        .collect::<Fallible<Vec<_>>>()?;
    if points.len() < least { fail(format!("{what} needs at least {least} points")) } else { Ok(points) }
}

fn triples(what: &str, list: &Array) -> Fallible<Vec<[f64; 3]>> {
    list.iter()
        .map(|p| match p.read_lock::<Array>() {
            Some(p) if p.len() == 3 => {
                Ok([number(what, &p[0])?, number(what, &p[1])?, number(what, &p[2])?])
            }
            _ => fail(format!("{what} must be a list of points like [[0, 0, 0], [5, 9, 0]]")),
        })
        .collect()
}

/// A material or pattern as scripts see it.
#[derive(Clone, Debug)]
struct Paint(Rc<Brush>);

#[derive(Clone)]
struct State {
    transforms: Vec<Transform>,
    fill: Fill,
}

struct Builder {
    grid: Option<Grid>,
    palette: Vec<PaletteEntry>,
    names: HashMap<String, Dynamic>,
    state: State,
    stack: Vec<State>,
    views: Vec<View>,
    environment: Environment,
    random: u32,
    work: u64,
}

impl Builder {
    fn new() -> Self {
        let mut names = HashMap::new();
        names.insert("air".to_string(), Dynamic::from(Paint(Rc::new(Brush::Air))));
        Self {
            grid: None,
            palette: Vec::new(),
            names,
            state: State {
                transforms: vec![Transform::IDENTITY],
                fill: Fill { mode: Mode::Set, chance: 1.0, seed: 0 },
            },
            stack: Vec::new(),
            views: Vec::new(),
            environment: Environment::default(),
            random: 1,
            work: 0,
        }
    }

    fn define(&mut self, name: &str, value: Dynamic) -> Fallible<()> {
        if self.names.insert(name.to_string(), value).is_some() {
            return fail(format!("'{name}' is already defined"));
        }
        Ok(())
    }

    fn draw(&mut self, paint: &Paint, shape: &Shape, at: [f64; 3]) -> Fallible<()> {
        let Some(grid) = &mut self.grid else {
            return fail("call model(width, height, depth) before drawing");
        };
        let placed = Transform::translation(at);
        let transforms: Vec<_> = self.state.transforms.iter().map(|t| t.then_inner(&placed)).collect();
        self.random = self.random.wrapping_add(1);
        let fill = Fill { seed: self.random, ..self.state.fill };
        self.work += grid.fill(shape, &paint.0, &transforms, fill);
        if self.work > MAX_WORK { fail("the model takes too much work to build") } else { Ok(()) }
    }

    /// Replaces every current placement by several, each with one of `steps` applied inside it.
    fn multiply(&mut self, steps: &[Transform]) -> Fallible<()> {
        if self.state.transforms.len() * steps.len() > MAX_COPIES {
            return fail("too many copies");
        }
        let all = &self.state.transforms;
        self.state.transforms = steps.iter().flat_map(|s| all.iter().map(|t| t.then_inner(s))).collect();
        Ok(())
    }

    fn material(&mut self, name: &str, rgb: &str, options: Map) -> Fallible<Paint> {
        let known = ["vary", "shades", "tint", "emissive", "gloss", "grain", "base"];
        let o = Options::new("material", options, &known)?;
        let from = color(rgb)?;
        let to = o.text("tint")?.map_or(Ok(from), |t| color(&t))?;
        let emissive = o.number("emissive", 0.0)?.clamp(0.0, 1000.0);
        let glows = emissive > 0.0;
        let vary = o.number("vary", if glows { 0.0 } else { 0.08 })?.clamp(0.0, 1.0);
        let count = o.number("shades", if vary > 0.0 || to != from { 4.0 } else { 1.0 })?.clamp(1.0, 32.0) as usize;
        if self.palette.len() + count > 255 {
            return fail("a model can have at most 255 colours (all shades counted); use fewer shades");
        }
        let first = self.palette.len() as u8 + 1;
        for i in 0..count {
            let t = if count > 1 { i as f64 / (count - 1) as f64 } else { 0.5 };
            // Brightness and tint run in different orders, so that they do not go together.
            let u = if count > 1 { (i * 7 / 3 % count) as f64 / (count - 1) as f64 } else { 0.0 };
            let brightness = 1.0 + vary * (2.0 * t - 1.0);
            let rgb = std::array::from_fn(|c| {
                let base = f64::from(from[c]) + (f64::from(to[c]) - f64::from(from[c])) * u;
                (base * brightness).round().clamp(0.0, 255.0) as u8
            });
            self.palette.push(PaletteEntry {
                name: name.to_string(),
                rgb,
                emissive: emissive as f32,
                gloss: o.number("gloss", 0.0)?.clamp(0.0, 1.0) as f32,
                grain: o.number("grain", if glows { 0.0 } else { 0.1 })?.clamp(0.0, 1.0) as f32,
                base: o.text("base")?.unwrap_or_else(|| "masonry".into()),
            });
        }
        let paint = Paint(Rc::new(Brush::Material { first, count: count as u8 }));
        self.define(name, Dynamic::from(paint.clone()))?;
        Ok(paint)
    }
}

type Shared = Rc<RefCell<Builder>>;

/// Registers `name(paint, numbers...)` drawing a shape at a position.
macro_rules! shape {
    ($engine:ident, $state:ident, $name:literal, ($($arg:ident),*) $(, $extra:ident : $kind:ty)? => $body:expr) => {{
        let state = $state.clone();
        #[allow(clippy::redundant_closure_call)]
        $engine.register_fn($name, move |paint: Paint, $($arg: Dynamic,)* $($extra: $kind)?| -> Fallible<()> {
            $(let $arg = number(concat!($name, ": ", stringify!($arg)), &$arg)?;)*
            let (shape, at): (Shape, [f64; 3]) = (|| -> Fallible<_> { Ok($body) })()?;
            state.borrow_mut().draw(&paint, &shape, at)
        });
    }};
}

fn lathe(profile: &Array, options: Map) -> Fallible<Shape> {
    let profile = pairs("lathe: profile", profile, 2)?;
    if profile.windows(2).any(|w| w[1].1 < w[0].1) {
        return fail("lathe: the heights in the profile must not go down");
    }
    let o = Options::new("lathe", options, &["sides", "flutes", "depth", "wall"])?;
    Ok(Shape::Lathe {
        profile,
        sides: o.number("sides", 0.0)?.clamp(0.0, 64.0) as u32,
        flutes: o.number("flutes", 0.0)?.clamp(0.0, 256.0) as u32,
        depth: o.number("depth", 1.0)?,
        wall: o.number("wall", 0.0)?,
    })
}

fn arch(w: f64, spring: f64, depth: f64, options: Map) -> Fallible<Shape> {
    let o = Options::new("arch", options, &["point", "frame", "stone"])?;
    Ok(Shape::Arch {
        half: w / 2.0,
        spring,
        depth,
        k: o.number("point", 1.0)?,
        frame: o.number("frame", 0.0)?,
        stone: o.number("stone", 8.0)?,
    })
}

fn register_shapes(engine: &mut Engine, state: &Shared) {
    shape!(engine, state, "box", (x, y, z, w, h, d) => (Shape::Box([w, h, d]), [x, y, z]));
    shape!(engine, state, "sphere", (x, y, z, r) => (Shape::Ellipsoid([r; 3]), [x, y, z]));
    shape!(engine, state, "ellipsoid", (x, y, z, rx, ry, rz) => (Shape::Ellipsoid([rx, ry, rz]), [x, y, z]));
    shape!(engine, state, "cylinder", (x, y, z, r, h) => (round(r, r, h), [x, y, z]));
    shape!(engine, state, "cone", (x, y, z, r0, r1, h) => (round(r0, r1, h), [x, y, z]));
    shape!(engine, state, "line", (x0, y0, z0, x1, y1, z1, r) =>
        (Shape::Rod([0.0; 3], [x1 - x0, y1 - y0, z1 - z0], r, r), [x0, y0, z0]));
    shape!(engine, state, "line", (x0, y0, z0, x1, y1, z1, r0, r1) =>
        (Shape::Rod([0.0; 3], [x1 - x0, y1 - y0, z1 - z0], r0, r1), [x0, y0, z0]));
    shape!(engine, state, "lathe", (x, y, z), profile: Array => (lathe(&profile, Map::new())?, [x, y, z]));
    shape!(engine, state, "arch", (x, y, z, w, spring, depth) => (arch(w, spring, depth, Map::new())?, [x, y, z]));
    shape!(engine, state, "arch", (x, y, z, w, spring, depth), options: Map =>
        (arch(w, spring, depth, options)?, [x, y, z]));
    shape!(engine, state, "disc", (x, y, z, r, depth) =>
        (Shape::Ring { outer: r, inner: 0.0, depth, stones: 0.0 }, [x, y, z]));
    shape!(engine, state, "ring", (x, y, z, outer, inner, depth) =>
        (Shape::Ring { outer, inner, depth, stones: 0.0 }, [x, y, z]));
    shape!(engine, state, "ring", (x, y, z, outer, inner, depth, stones) =>
        (Shape::Ring { outer, inner, depth, stones }, [x, y, z]));
    shape!(engine, state, "vault", (x, y, z, w, d, rise, shell) =>
        (Shape::Vault { w, d, rise, shell, k: 1.0, barrel: false }, [x, y, z]));
    shape!(engine, state, "vault", (x, y, z, w, d, rise, shell, point) =>
        (Shape::Vault { w, d, rise, shell, k: point, barrel: false }, [x, y, z]));
    shape!(engine, state, "barrel", (x, y, z, w, d, rise, shell, point) =>
        (Shape::Vault { w, d, rise, shell, k: point, barrel: true }, [x, y, z]));
    shape!(engine, state, "blob", (x, y, z, rx, ry, rz, rough, holes) => {
        let seed = (hash(x.to_bits() as i64, y.to_bits() as i64, z.to_bits() as i64, 3) * 1e9) as u32;
        (Shape::Blob { r: [rx, ry, rz], rough, holes, seed }, [x, y, z])
    });
    shape!(engine, state, "hills", (x, y, z, w, h, d, scale) => (Shape::Hills([w, h, d], scale.max(1.0), 9), [x, y, z]));

    let s = state.clone();
    engine.register_fn("lathe", move |p: Paint, x: Dynamic, y: Dynamic, z: Dynamic, profile: Array, options: Map| {
        let at = [number("lathe: x", &x)?, number("lathe: y", &y)?, number("lathe: z", &z)?];
        s.borrow_mut().draw(&p, &lathe(&profile, options)?, at)
    });
    let s = state.clone();
    engine.register_fn("prism", move |p: Paint, points: Array, z: Dynamic, depth: Dynamic| {
        let shape = Shape::Prism(pairs("prism: points", &points, 3)?, number("prism: depth", &depth)?);
        s.borrow_mut().draw(&p, &shape, [0.0, 0.0, number("prism: z", &z)?])
    });
    let s = state.clone();
    engine.register_fn(
        "text",
        move |p: Paint, text: &str, x: Dynamic, y: Dynamic, z: Dynamic, scale: Dynamic, depth: Dynamic| {
            let shape = Shape::Text(
                text.chars().collect(),
                number("text: scale", &scale)?.max(0.1),
                number("text: depth", &depth)?,
            );
            s.borrow_mut().draw(&p, &shape, [number("text: x", &x)?, number("text: y", &y)?, number("text: z", &z)?])
        },
    );
    // A smooth tube through points (Catmull-Rom).
    let s = state.clone();
    engine.register_fn("tube", move |p: Paint, points: Array, r: Dynamic| {
        let points = triples("tube: points", &points)?;
        let r = number("tube: r", &r)?;
        if points.len() < 2 {
            return fail("tube needs at least 2 points");
        }
        let mut b = s.borrow_mut();
        let mut last = points[0];
        for i in 0..points.len() - 1 {
            let (a, c) = (points[i.saturating_sub(1)], points[(i + 2).min(points.len() - 1)]);
            let (p0, p1) = (points[i], points[i + 1]);
            for step in 1..=10 {
                let t = f64::from(step) / 10.0;
                let next = std::array::from_fn(|k| {
                    0.5 * (2.0 * p0[k]
                        + (p1[k] - a[k]) * t
                        + (2.0 * a[k] - 5.0 * p0[k] + 4.0 * p1[k] - c[k]) * t * t
                        + (3.0 * p0[k] - a[k] - 3.0 * p1[k] + c[k]) * t * t * t)
                });
                b.draw(&p, &Shape::Rod(last, next, r, r), [0.0; 3])?;
                last = next;
            }
        }
        Ok(())
    });
    // A vault rib: a pointed arch in the vertical plane through two springing points.
    let s = state.clone();
    engine.register_fn("rib", move |p: Paint, from: Array, to: Array, rise: Dynamic, r: Dynamic, point: Dynamic| -> Fallible<()> {
        let ends = triples("rib: from, to", &vec![Dynamic::from(from), Dynamic::from(to)])?;
        let (rise, r) = (number("rib: rise", &rise)?, number("rib: r", &r)?);
        let k = number("rib: point", &point)?.max(0.5);
        let mut b = s.borrow_mut();
        let height = |t: f64| {
            let x = (t - 0.5).abs() + k - 0.5;
            (k * k - x * x).max(0.0).sqrt() / (k * k - (k - 0.5) * (k - 0.5)).sqrt()
        };
        let mut last = ends[0];
        for step in 1..=48 {
            // Denser near the ends, where the arch is steep.
            let t = 0.5 - 0.5 * (f64::from(step) / 48.0 * std::f64::consts::PI).cos();
            let mut next: [f64; 3] = std::array::from_fn(|i| ends[0][i] + (ends[1][i] - ends[0][i]) * t);
            next[1] += rise * height(t);
            b.draw(&p, &Shape::Rod(last, next, r, r), [0.0; 3])?;
            last = next;
        }
        Ok(())
    });
}

fn round(r0: f64, r1: f64, h: f64) -> Shape {
    Shape::Lathe { profile: vec![(r0, 0.0), (r1, h.max(0.0))], sides: 0, flutes: 0, depth: 0.0, wall: 0.0 }
}

fn register_paints(engine: &mut Engine, state: &Shared) {
    engine.register_type_with_name::<Paint>("paint");
    let s = state.clone();
    engine.register_fn("material", move |name: &str, rgb: &str| s.borrow_mut().material(name, rgb, Map::new()));
    let s = state.clone();
    engine.register_fn("material", move |name: &str, rgb: &str, o: Map| s.borrow_mut().material(name, rgb, o));
    let s = state.clone();
    engine.register_fn("name", move |name: &str, value: Dynamic| s.borrow_mut().define(name, value));

    let blocks = |of: Paint, w: Dynamic, h: Dynamic, d: Dynamic, options: Map| -> Fallible<Paint> {
        let o = Options::new("blocks", options, &["joint", "offset"])?;
        let size = [number("blocks: w", &w)?, number("blocks: h", &h)?, number("blocks: d", &d)?];
        Ok(Paint(Rc::new(Brush::Blocks {
            of: Box::new((*of.0).clone()),
            size: size.map(|s| s.max(0.0)),
            joint: o.paint("joint")?.map(|p| Box::new((*p.0).clone())),
            offset: o.number("offset", 0.5)?,
        })))
    };
    engine.register_fn("blocks", move |of: Paint, w: Dynamic, h: Dynamic, d: Dynamic| blocks(of, w, h, d, Map::new()));
    engine.register_fn("blocks", blocks);
    engine.register_fn("checker", |a: Paint, b: Paint, w: Dynamic, h: Dynamic, d: Dynamic| -> Fallible<Paint> {
        let size = [number("checker: w", &w)?, number("checker: h", &h)?, number("checker: d", &d)?];
        Ok(Paint(Rc::new(Brush::Checker(Box::new((*a.0).clone()), Box::new((*b.0).clone()), size))))
    });
    let mix = |a: Paint, b: Paint, share: Dynamic, patch: Dynamic| -> Fallible<Paint> {
        let (share, patch) = (number("mix: share", &share)?, number("mix: patch", &patch)?);
        Ok(Paint(Rc::new(Brush::Mix(Box::new((*a.0).clone()), Box::new((*b.0).clone()), share, patch))))
    };
    engine.register_fn("mix", mix);
    engine.register_fn("mix", move |a: Paint, b: Paint, share: Dynamic| mix(a, b, share, Dynamic::from(0i64)));
    engine.register_fn("veins", |a: Paint, b: Paint, scale: Dynamic| -> Fallible<Paint> {
        let scale = number("veins: scale", &scale)?.max(1.0);
        Ok(Paint(Rc::new(Brush::Veins(Box::new((*a.0).clone()), Box::new((*b.0).clone()), scale))))
    });
    engine.register_fn("layers", |list: Array| -> Fallible<Paint> {
        let mut layers = Vec::new();
        for item in &list {
            let pair = item.read_lock::<Array>();
            let entry = pair.as_ref().filter(|p| p.len() == 2).and_then(|p| Some((p[0].clone().try_cast::<Paint>()?, &p[1])));
            let Some((paint, height)) = entry else {
                return fail("layers takes a list like [[stone, 6], [gold, 1]]");
            };
            layers.push(((*paint.0).clone(), number("layers: height", height)?.max(0.01)));
        }
        if layers.is_empty() { fail("layers needs at least one layer") } else { Ok(Paint(Rc::new(Brush::Layers(layers)))) }
    });
}

fn register_placement(engine: &mut Engine, state: &Shared) {
    let s = state.clone();
    engine.register_fn("push", move || {
        let mut b = s.borrow_mut();
        let copy = b.state.clone();
        b.stack.push(copy);
    });
    let s = state.clone();
    engine.register_fn("pop", move || {
        let mut b = s.borrow_mut();
        match b.stack.pop() {
            Some(state) => b.state = state,
            None => return fail("pop() without push()"),
        }
        Ok(())
    });
    let s = state.clone();
    engine.register_fn("move", move |x: Dynamic, y: Dynamic, z: Dynamic| {
        let t = [number("move: x", &x)?, number("move: y", &y)?, number("move: z", &z)?];
        s.borrow_mut().multiply(&[Transform::translation(t)])
    });
    let s = state.clone();
    engine.register_fn("rotate", move |around: &str, degrees: Dynamic| {
        s.borrow_mut().multiply(&[Transform::rotation(axis(around)?, number("rotate: degrees", &degrees)?)])
    });
    let s = state.clone();
    engine.register_fn("scale", move |x: Dynamic, y: Dynamic, z: Dynamic| {
        let k = [number("scale: x", &x)?, number("scale: y", &y)?, number("scale: z", &z)?];
        s.borrow_mut().multiply(&[Transform::scale(k)])
    });
    let s = state.clone();
    engine.register_fn("mirror", move |along: &str, at: Dynamic| {
        let i = axis(along)?;
        let (mut k, mut t) = ([1.0; 3], [0.0; 3]);
        k[i] = -1.0;
        t[i] = 2.0 * number("mirror: position", &at)?;
        s.borrow_mut().multiply(&[Transform::IDENTITY, Transform { t, ..Transform::scale(k) }])
    });
    let s = state.clone();
    engine.register_fn("repeat", move |n: i64, dx: Dynamic, dy: Dynamic, dz: Dynamic| {
        let d = [number("repeat: dx", &dx)?, number("repeat: dy", &dy)?, number("repeat: dz", &dz)?];
        if !(1..=MAX_COPIES as i64).contains(&n) {
            return fail("repeat: the count must be at least 1 (and not huge)");
        }
        let steps: Vec<_> = (0..n).map(|i| Transform::translation(d.map(|v| v * i as f64))).collect();
        s.borrow_mut().multiply(&steps)
    });
    // n copies around an axis through (a, b): (x, z) for "y", (x, y) for "z", (y, z) for "x".
    let s = state.clone();
    engine.register_fn("radial", move |n: i64, around: &str, a: Dynamic, b: Dynamic| {
        let i = axis(around)?;
        let (a, b) = (number("radial: center", &a)?, number("radial: center", &b)?);
        let c = [[0.0, a, b], [a, 0.0, b], [a, b, 0.0]][i];
        if !(1..=10_000).contains(&n) {
            return fail("radial: the count must be at least 1 (and not huge)");
        }
        let steps: Vec<_> = (0..n)
            .map(|j| {
                Transform::translation(c)
                    .then_inner(&Transform::rotation(i, 360.0 * j as f64 / n as f64))
                    .then_inner(&Transform::translation(c.map(|v| -v)))
            })
            .collect();
        s.borrow_mut().multiply(&steps)
    });
    let s = state.clone();
    engine.register_fn("mode", move |mode: &str| {
        s.borrow_mut().state.fill.mode = match mode {
            "set" => Mode::Set,
            "add" => Mode::Add,
            "paint" => Mode::Paint,
            _ => return fail("mode must be \"set\", \"add\" (only empty voxels) or \"paint\" (only filled ones)"),
        };
        Ok(())
    });
    let s = state.clone();
    engine.register_fn("chance", move |share: Dynamic| {
        s.borrow_mut().state.fill.chance = number("chance", &share)?;
        Ok::<(), Box<EvalAltResult>>(())
    });
}

fn register_scene(engine: &mut Engine, state: &Shared) {
    let s = state.clone();
    engine.register_fn("model", move |w: i64, h: i64, d: i64| {
        let size = [w, h, d].map(|v| u32::try_from(v).unwrap_or(0));
        let volume = check_size(size).or_else(fail)?;
        let mut b = s.borrow_mut();
        if b.grid.is_some() {
            return fail("model() can only be called once");
        }
        b.grid = Some(Grid { size, voxels: vec![0; volume] });
        Ok(())
    });
    let s = state.clone();
    engine.register_fn(
        "view",
        move |name: &str, x: Dynamic, y: Dynamic, z: Dynamic, tx: Dynamic, ty: Dynamic, tz: Dynamic| {
            let read = |v: [&Dynamic; 3]| -> Fallible<[f32; 3]> {
                Ok([number("view", v[0])? as f32, number("view", v[1])? as f32, number("view", v[2])? as f32])
            };
            let view = View { name: name.to_string(), position: read([&x, &y, &z])?, target: read([&tx, &ty, &tz])? };
            s.borrow_mut().views.push(view);
            Ok::<(), Box<EvalAltResult>>(())
        },
    );
    let s = state.clone();
    engine.register_fn("light", move |options: Map| {
        let known =
            ["elevation", "azimuth", "sun", "horizon", "zenith", "sky", "fog", "exposure", "bloom"];
        let o = Options::new("light", options, &known)?;
        let e = &mut s.borrow_mut().environment;
        e.sun_elevation = o.number("elevation", f64::from(e.sun_elevation))?.clamp(-90.0, 90.0) as f32;
        e.sun_azimuth = o.number("azimuth", f64::from(e.sun_azimuth))? as f32;
        e.sun_intensity = o.number("sun", f64::from(e.sun_intensity))?.max(0.0) as f32;
        e.sky_intensity = o.number("sky", f64::from(e.sky_intensity))?.max(0.0) as f32;
        e.fog = o.number("fog", f64::from(e.fog))?.max(0.0) as f32;
        e.exposure = o.number("exposure", f64::from(e.exposure))?.max(0.0) as f32;
        e.bloom = o.number("bloom", f64::from(e.bloom))?.max(0.0) as f32;
        if let Some(c) = o.text("horizon")? {
            e.horizon = color(&c)?;
        }
        if let Some(c) = o.text("zenith")? {
            e.zenith = color(&c)?;
        }
        Ok::<(), Box<EvalAltResult>>(())
    });
    // Repeatable random numbers.
    let s = state.clone();
    engine.register_fn("rand", move |from: Dynamic, to: Dynamic| {
        let (a, b) = (number("rand", &from)?, number("rand", &to)?);
        let mut state = s.borrow_mut();
        state.random = state.random.wrapping_add(1);
        Ok::<f64, Box<EvalAltResult>>(a + (b - a) * hash(i64::from(state.random), 0, 0, 41))
    });
    engine.register_fn("noise", |x: Dynamic, y: Dynamic| {
        Ok::<f64, Box<EvalAltResult>>(noise([number("noise", &x)?, 0.0, number("noise", &y)?], 17))
    });
}

/// Runs a script; `folder` is where its `import`s are looked up.
pub fn run(source: &str, folder: &Path) -> Result<Model, String> {
    let state: Shared = Rc::new(RefCell::new(Builder::new()));
    let mut engine = Engine::new();
    engine.set_module_resolver(FileModuleResolver::new_with_path(folder));
    engine.set_max_operations(MAX_OPERATIONS).set_max_call_levels(64).set_max_expr_depths(128, 128);
    register_shapes(&mut engine, &state);
    register_paints(&mut engine, &state);
    register_placement(&mut engine, &state);
    register_scene(&mut engine, &state);
    let s = state.clone();
    // Materials and named values are visible everywhere, also inside functions.
    #[allow(deprecated)] // "volatile API", not a deprecated one
    engine.on_var(move |name, _, _| Ok(s.borrow().names.get(name).cloned()));

    engine.run(source).map_err(|e| e.to_string())?;
    drop(engine); // releases its references to the state

    let builder = Rc::try_unwrap(state).map_err(|_| "internal error: the script state is still in use")?.into_inner();
    let Some(grid) = builder.grid else { return Err("the script never calls model(width, height, depth)".into()) };
    if !builder.stack.is_empty() {
        return Err(format!("{} push() without pop()", builder.stack.len()));
    }
    Ok(Model {
        size: grid.size,
        palette: builder.palette,
        voxels: grid.voxels,
        views: builder.views,
        environment: builder.environment,
    })
}

/// Runs a script file.
pub fn run_file(path: &Path) -> Result<Model, String> {
    let source = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let name = path.file_name().unwrap_or_default().to_string_lossy();
    run(&source, path.parent().unwrap_or(Path::new("."))).map_err(|e| format!("{name}: {e}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn build(source: &str) -> Model {
        run(source, Path::new(".")).unwrap()
    }
    fn at(m: &Model, x: u32, y: u32, z: u32) -> u8 {
        m.voxels[(x + m.size[0] * (z + m.size[2] * y)) as usize]
    }
    fn count(m: &Model) -> usize {
        m.voxels.iter().filter(|&&v| v != 0).count()
    }

    #[test]
    fn shapes_have_the_right_volume_and_place() {
        let m = build(r##"model(40, 40, 40); material("s", "#808080"); box(s, 2, 3, 4, 5, 6, 7);"##);
        assert_eq!(count(&m), 5 * 6 * 7);
        assert!(at(&m, 2, 3, 4) != 0 && at(&m, 6, 8, 10) != 0 && at(&m, 7, 3, 4) == 0 && at(&m, 1, 3, 4) == 0);
        let m = build(r##"model(40, 40, 40); material("s", "#808080"); sphere(s, 20, 20, 20, 10);"##);
        assert!((count(&m) as f64 / 4188.8 - 1.0).abs() < 0.03, "{}", count(&m));
        let m = build(r##"model(40, 40, 40); material("s", "#808080"); cylinder(s, 20, 5, 20, 8, 10);"##);
        assert!((count(&m) as f64 / 2010.6 - 1.0).abs() < 0.04, "{}", count(&m));
    }

    #[test]
    fn copies_mirrors_and_quarter_turns_are_exact() {
        let m = build(
            r##"model(60, 20, 60); material("s", "#808080");
                push(); mirror("x", 30); mirror("z", 30); repeat(3, 6, 0, 0); box(s, 2, 0, 3, 4, 5, 6); pop();"##,
        );
        assert_eq!(count(&m), 4 * 3 * 4 * 5 * 6);
        for (x, z) in [(2, 3), (8, 3), (14, 3)] {
            assert!(at(&m, x, 0, z) != 0 && at(&m, 59 - x, 0, z) != 0 && at(&m, 59 - x, 0, 59 - z) != 0);
        }
        let m = build(r##"model(60, 20, 60); material("s", "#808080"); radial(4, "y", 30, 30); box(s, 40, 0, 28, 10, 1, 4);"##);
        assert_eq!(count(&m), 4 * 40);
        assert!(at(&m, 30, 0, 45) != 0 && at(&m, 15, 0, 30) != 0 && at(&m, 30, 0, 15) != 0);
    }

    #[test]
    fn modes_and_carving() {
        let m = build(
            r##"model(10, 10, 10); material("a", "#ff0000", #{vary: 0}); material("b", "#0000ff", #{vary: 0});
                box(a, 0, 0, 0, 10, 5, 10); box(air, 0, 0, 0, 5, 5, 10);
                push(); mode("paint"); box(b, 0, 0, 0, 10, 1, 10); pop();
                push(); mode("add"); box(b, 0, 4, 0, 10, 2, 10); pop();"##,
        );
        assert_eq!((at(&m, 2, 0, 0), at(&m, 7, 0, 0), at(&m, 7, 1, 0)), (0, 2, 1));
        assert_eq!((at(&m, 7, 4, 0), at(&m, 7, 5, 0), at(&m, 2, 4, 0)), (1, 2, 2));
    }

    #[test]
    fn a_vault_is_closed_and_arches_open() {
        let m = build(
            r##"model(60, 60, 60); material("s", "#808080"); vault(s, 0, 5, 0, 60, 60, 40, 2);"##,
        );
        // Every column of the plan meets the shell exactly once, without holes to the side.
        for x in 0..60 {
            for z in 0..60 {
                assert!((0..60).any(|y| at(&m, x, y, z) != 0), "hole at {x}, {z}");
            }
        }
        let m = build(r##"model(40, 60, 9); material("s", "#808080"); box(s, 0, 0, 0, 40, 60, 9); arch(air, 20, 0, 0, 20, 20, 9);"##);
        assert!(at(&m, 20, 30, 4) == 0 && at(&m, 11, 5, 4) == 0 && at(&m, 11, 36, 4) != 0 && at(&m, 20, 40, 4) != 0);
    }

    #[test]
    fn materials_have_shades_and_properties_and_are_visible_in_functions() {
        let m = build(
            r##"model(30, 30, 30); material("rock", "#646464", #{ vary: 0.2, shades: 5, gloss: 0.4, base: "concrete" });
                material("lamp", "#ffcc00", #{ emissive: 5 }); name("w", blocks(rock, 6, 3, 6)); name("n", 7);
                fn wall(h) { box(w, 0, 0, 0, 30, h + n, 30); sphere(lamp, 15, 25, 15, 3); }
                wall(5);"##,
        );
        assert_eq!(m.palette.len(), 6);
        assert_eq!((m.palette[0].rgb, m.palette[4].rgb), ([80; 3], [120; 3]));
        assert_eq!((m.palette[5].emissive, m.palette[0].gloss, m.palette[0].base.as_str()), (5.0, 0.4, "concrete"));
        assert_eq!(at(&m, 15, 25, 15), 6);
        // One stone, one shade.
        assert!((0..6).all(|x| at(&m, x, 0, 0) == at(&m, 0, 0, 0)));
        assert!(m.voxels.iter().filter(|&&v| v != 0).collect::<std::collections::HashSet<_>>().len() > 4);
    }

    #[test]
    fn mistakes_are_explained_with_their_line() {
        let e = run("model(5, 5, 5);\nmaterial(\"a\", \"red\");", Path::new(".")).unwrap_err();
        assert!(e.contains("not a colour") && e.contains("line 2"), "{e}");
        let e = run("model(5, 5, 5);\n\nmaterial(\"a\", \"#112233\", #{ glow: 1 });", Path::new(".")).unwrap_err();
        assert!(e.contains("unknown option 'glow'") && e.contains("line 3"), "{e}");
        assert!(run("box(air, 0,0,0, 1,1,1)", Path::new(".")).unwrap_err().contains("model("));
        assert!(run("let x = 1;", Path::new(".")).unwrap_err().contains("never calls model"));
        assert!(run("model(5000, 5, 5)", Path::new(".")).unwrap_err().contains("out of range"));
        assert!(run("model(5,5,5); push();", Path::new(".")).unwrap_err().contains("push()"));
        assert!(run("model(5,5,5); loop { }", Path::new(".")).is_err());
        assert!(run("model(5,5,5); box(air, 0/0.0, 0,0, 1,1,1)", Path::new(".")).is_err());
    }

    #[test]
    fn building_is_repeatable() {
        let source = r##"model(200, 100, 200); material("s", "#808080"); chance(0.4); box(s, 0, 0, 0, 200, 60, 200);
                         chance(1.0); blob(s, 100, 70, 100, 30, 20, 30, 0.4, 0.3); box(s, rand(0, 50), 0, 0, 5, 100, 5);"##;
        assert_eq!(build(source), build(source));
    }
}
