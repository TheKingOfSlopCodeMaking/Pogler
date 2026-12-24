// A small classic motorboat, hull 4.5 x 1.8 m. The bow points to high z; x = 40 is the middle.
// The hull runs from z = 22 (transom) to 202, the outboard engine hangs behind it.
model(80, 112, 206);
material("navy",  "#1c2f63", #{ vary: 0.03, shades: 2, gloss: 0.5, base: "wood" });
material("stripe", "#b3242c", #{ gloss: 0.5, base: "wood" });
material("bottom", "#e9e6dc", #{ vary: 0.02, shades: 2, gloss: 0.4, base: "wood" });
material("deck",  "#efece2", #{ vary: 0.02, shades: 2, gloss: 0.4, base: "wood" });
material("rail",  "#7b4a26", #{ vary: 0.12, shades: 4, tint: "#5f3719", gloss: 0.3, grain: 0.06, base: "wood" });
material("inside", "#4a3226", #{ vary: 0.08, shades: 3, grain: 0.05, base: "wood" });
material("seat",  "#f4f1e8", #{ vary: 0.02, shades: 2, base: "wood" });
material("seam",  "#b9b4a4", #{ base: "wood" });
material("chrome", "#c9ced4", #{ gloss: 0.9, base: "wood" });
material("black", "#15171a", #{ gloss: 0.4, base: "wood" });
material("blue",  "#2a57a8", #{ gloss: 0.5, base: "wood" });
material("red",   "#c8202c", #{ base: "wood" });
material("green", "#2c7a44", #{ base: "wood" });
material("light", "#ffe2a8", #{ emissive: 5, base: "wood" });
material("port",  "#ff3b30", #{ emissive: 4, base: "wood" });
material("starb", "#38e06a", #{ emissive: 4, base: "wood" });

let C = 40.0;
fn beam(t) { if t < 0.5 { 34.0 + t * 4 } else { let s = (t - 0.5) / 0.5; 36.0 * (1.0 - s ** 2.6) } }   // half the width at the rim
fn keel(t) { if t < 0.6 { 0.0 } else { let s = (t - 0.6) / 0.4; 24.0 * s * s } }
fn rim(t) { 34.0 + 9.0 * t * t }
fn half(t, y) {              // half the width of the hull at height y
    let k = keel(t); let r = rim(t); let b = beam(t);
    let h = (y - k) / (r - k);
    if h < 0.0 { 0.0 } else if h < 0.35 { b * (0.12 + 0.74 * (h / 0.35)) } else { b * (0.86 + 0.14 * ((h - 0.35) / 0.65)) }
}
// outside
for i in 0..180 {
    let t = i / 180.0; let k = keel(t); let r = rim(t);
    for y in k.to_int()..r.to_int() {
        let w = half(t, y); let h = y - k;
        let m = if y > r - 3 { rail } else if y > 17 + 5 * t { navy } else if y > 14 + 5 * t { stripe } else { bottom };
        let o = if y > r - 3 { 1.5 } else { 0.0 };
        if w > 0.4 { box(m, C - w - o, y, 22 + i, 2 * (w + o), 1, 1); }
    }
}
// hollow
for i in 3..174 {
    let t = i / 180.0; let k = keel(t); let r = rim(t);
    for y in (k + 3).to_int()..r.to_int() + 1 {
        let w = half(t, y - 1.5) - 2.6;
        if w > 0.5 { box(if y < 8 { inside } else { air }, C - w, y, 22 + i, 2 * w, 1, 1); }
    }
}
// lining of the cockpit
push(); mode("paint");
for i in 3..100 { let t = i / 180.0; for y in 8..34 { let w = half(t, y) - 1.6; box(inside, C - w, y, 22 + i, 2 * w, 1, 1); } }
pop();
// foredeck, slightly domed, with a seam; coaming around the cockpit
for i in 104..180 { let t = i / 180.0; let r = rim(t); let b = beam(t);
    if b > 1 { box(deck, C - b, r - 1.6, 22 + i, 2 * b, 2, 1); let q = b * 0.6; box(deck, C - q, r, 22 + i, 2 * q, 1, 1); } }
box(rail, C - 1, 36, 128, 2, 4, 66);
for i in 0..104 { let t = i / 180.0; for s in [-1.0, 1.0] { box(deck, C + s * (beam(t) - 3) - 2.5, rim(t) - 1, 22 + i, 5, 2, 1); } }
box(deck, C - 34, 32, 22, 68, 3, 9);
// benches
for z in [44, 88] {
    box(seat, C - 27, 8, z, 54, 9, 13); box(seat, C - 27, 17, z - 2, 54, 13, 4); box(seam, C - 0.5, 9, z, 1, 21, 13.5);
    for x in [-14, 13] { box(seam, C + x, 17, z - 2, 1, 13, 4); }
}
// dashboard, wheel, dials, throttle
box(inside, C - 30, 24, 118, 60, 11, 8); box(rail, C - 30, 34, 117, 60, 2, 9);
push(); move(C + 14, 28, 115); rotate("x", 22); ring(black, 0, 0, 0, 6, 4.6, 2, 0); box(black, -5, -0.7, 0, 10, 1.5, 1.5); box(black, -0.7, -5, 0, 1.5, 10, 1.5); cylinder(chrome, 0, -1, 1, 1.2, 2); pop();
for x in [-8, -2, 24] { disc(chrome, C + x, 30, 117, 2.2, 1); } box(black, C + 27, 26, 108, 2, 9, 2); sphere(red, C + 28, 36, 109, 1.6);
// windshield: open panes in a chrome frame, swept back at the sides
for i in 0..61 { let u = (i - 30) / 30.0; let z = 131 - 13 * u * u; let x = C - 30 + i;
    box(chrome, x, 35, z, 1, 1.5, 1.5); box(chrome, x, 51, z - 3, 1, 1.5, 1.5); }
for u in [-1.0, -0.45, 0.45, 1.0] { let z = 131 - 13 * u * u; line(chrome, C + 30 * u, 35, z, C + 30 * u, 51, z - 3, 0.8); }
// fittings: cleats, lights, stars
box(chrome, C - 1, 44, 186, 2, 2, 6); for s in [-1, 1] { box(chrome, C + s * 30 - 1, 35, 34, 2, 2, 5); }
box(starb, C + 7, 42, 180, 2.5, 2, 2.5); box(port, C - 9.5, 42, 180, 2.5, 2, 2.5);
for s in [-1, 1] { for q in [[30, 26], [35, 29], [36, 23], [41, 26], [31, 21]] { box(seat, C + s * 35 - 1.5, q[1], q[0], 3, 1.5, 1.5); } }
// outboard engine
box(chrome, C - 5, 22, 16, 10, 12, 7);
box(blue, C - 6.5, 26, 3, 13, 9, 14); box(seat, C - 7, 35, 2, 14, 12, 15); box(seat, C - 5.5, 47, 4, 11, 2, 11); box(stripe, C - 7.2, 37, 4, 14.5, 1.5, 11);
box(blue, C - 2.5, 0, 6, 5, 27, 8); box(blue, C - 5, 10, 3, 10, 1.5, 12); box(blue, C - 1, -0, 4, 2, 6, 7);
sphere(blue, C, 4.5, 8, 3); box(chrome, C - 6, 3.5, 3, 12, 2, 1.5); box(chrome, C - 1, -0, 3, 2, 9, 1.5);
// flags
cylinder(rail, C - 28, 34, 27, 0.8, 58);
for i in 0..26 { let s = (i * 0.4).sin() * 1.5; let z = 25 - i * 0.95; box(green, C - 28.5 + s, 70, z, 1.5, 6, 1); box(seat, C - 28.5 + s, 76, z, 1.5, 6, 1); box(red, C - 28.5 + s, 82, z, 1.5, 6, 1); }
cylinder(rail, C, 43, 194, 0.7, 30);
for i in 0..20 { let h = 7 - i * 0.35; let z = 193 - i; box(red, C - 0.5, 65 - h, z, 1, 2 * h, 1); if h > 2 { box(blue, C - 0.5, 65 - h + 1.6, z, 1, 2 * h - 3.2, 1); } }
cylinder(chrome, C, 34, 25, 0.6, 24); sphere(light, C, 59, 25, 1.8);
view("side", 210, 70, 260, 40, 25, 110);
view("back", -50, 110, -70, 40, 25, 90);
