// A red Lamborghini Huracan, 4.45 x 1.95 x 1.16 m. The nose points to high z; x = 42 is the middle.
// The body is a hollow shell of sheet metal around a chassis, an engine and seats, each of its own
// material: the weight of the car, where it is, and what gives way in a crash come from these voxels.
// The wheels are the voxels whose materials begin with "wheel_"; the game takes them off and turns them.
model(84, 48, 180);
material("red",    "#c40310", #{ vary: 0.02, shades: 2, gloss: 0.9, grain: 0.03, base: "bodywork" });
material("redlow", "#9d020c", #{ vary: 0.02, shades: 2, gloss: 0.8, grain: 0.03, base: "bodywork" });
material("black",  "#0d0e10", #{ gloss: 0.5, grain: 0.05, base: "bodywork" });
material("grille", "#050506", #{ vary: 0.3, shades: 3, base: "bodywork" });
material("window", "#0b0f14", #{ gloss: 1.0, grain: 0.02, base: "glass" });
material("led",    "#f4f8ff", #{ emissive: 9, base: "glass" });
material("tail",   "#ff1a12", #{ emissive: 5, base: "glass" });
material("amber",  "#ff9a20", #{ emissive: 2, base: "glass" });
material("tub",    "#1a1b1e", #{ vary: 0.1, shades: 2, base: "chassis" });
material("engine", "#5b5f66", #{ vary: 0.15, shades: 3, gloss: 0.4, base: "machinery" });
material("tank",   "#26282c", #{ base: "machinery_light" });
material("seat",   "#241a18", #{ vary: 0.1, shades: 2, base: "upholstery" });
material("chrome", "#aeb4bc", #{ gloss: 1.0, base: "chassis" });
material("gold",   "#d9a522", #{ gloss: 0.8, base: "bodywork" });
material("caliper", "#f0b400", #{ base: "chassis" });
material("wheel_tire", "#111214", #{ vary: 0.05, shades: 2, base: "rubber" });
material("wheel_rim",  "#2b2d31", #{ gloss: 0.8, base: "chassis" });
material("wheel_edge", "#8d939b", #{ gloss: 1.0, base: "chassis" });

let C = 42.0;
fn along(points, z) {        // a line through [z, value] points
    let last = points[0];
    for p in points { if z <= p[0] { let d = p[0] - last[0]; return if d <= 0 { p[1] } else { last[1] + (p[1] - last[1]) * (z - last[0]) / d }; } last = p; }
    last[1]
}
// Seen from the side: the highest point, the shoulder line, the underside.
fn top(z) { along([[0.0, 34.0], [6.0, 36.5], [22.0, 38.5], [48.0, 43.0], [70.0, 46.2], [84.0, 47.0], [94.0, 46.0], [112.0, 38.5], [130.0, 30.0], [150.0, 26.0], [166.0, 21.0], [174.0, 17.0], [178.0, 14.0]], z) }
fn shoulder(z) { along([[0.0, 31.0], [14.0, 33.0], [32.0, 34.0], [52.0, 31.0], [90.0, 27.5], [116.0, 26.5], [137.0, 28.5], [152.0, 24.5], [168.0, 18.5], [178.0, 13.0]], z) }
fn under(z) { along([[0.0, 13.0], [10.0, 7.0], [22.0, 5.0], [160.0, 5.0], [178.0, 6.5]], z) }
// Seen from above: half the width at the shoulder and at the top.
fn wide(z) { along([[0.0, 34.0], [6.0, 37.0], [30.0, 38.6], [52.0, 37.6], [84.0, 36.0], [112.0, 36.4], [137.0, 38.2], [154.0, 37.4], [166.0, 34.5], [173.0, 30.0], [178.0, 22.0]], z) }
fn narrow(z) { along([[0.0, 31.0], [14.0, 29.0], [40.0, 23.0], [70.0, 21.5], [92.0, 21.5], [112.0, 25.0], [130.0, 30.0], [152.0, 31.0], [170.0, 26.0], [178.0, 18.0]], z) }
fn half(y, z) {
    if z < 0 || z > 178 { return 0.0; }
    let t = top(z); let s = shoulder(z); let b = under(z); let w = wide(z);
    if y < b || y > t { return 0.0; }
    if y <= s {
        let k = (y - b) / (s - b);
        let sill = if z > 50 && z < 118 { 2.2 * (1.0 - (2.0 * k - 0.9).abs()) } else { 0.0 };    // the hollow of the doors
        return w - max(0.0, 11.0 - y) * 0.35 - max(sill, 0.0);
    }
    let u = (y - s) / max(t - s, 1.0);
    narrow(z) + (w - 0.8 - narrow(z)) * (1.0 - u ** 1.15)
}
fn max(a, b) { if a > b { a } else { b } }
fn min(a, b) { if a < b { a } else { b } }

for z in 0..179 { for y in 5..48 { let w = half(y + 0.0, z + 0.0); if w > 0.5 {
    box(if y < 10 { redlow } else { red }, C - w, y, z, 2 * w, 1, 1); } } }
// windows: everything above the shoulder between the engine cover and the bonnet
push(); mode("paint");
for z in 58..128 { let s = shoulder(z + 0.0); let t = top(z + 0.0); for y in (s + 2).to_int()..48 { box(window, 0, y, z, 84, 1, 1); } }
// the roof and its pillars
for z in 66..95 { let t = top(z + 0.0); box(red, 0, t - 2.2, z, 84, 4, 1); }
for z in 58..128 { let w = narrow(z + 0.0); let t = top(z + 0.0); for s in [-1, 1] { box(if z < 66 { red } else { black }, C + s * (w + 0.6) - 1.6, t - 3.5, z, 3.2, 6, 1); } }
for s in [-1, 1] { for y in 28..48 { box(black, C + s * 30 - 12, y, 78 - (y - 28) * 0.4, 24, 1, 3); } }
for z in 56..68 { box(red, 0, shoulder(z + 0.0), z, 84, 16 - (68 - z), 1); }
// engine cover: black slats under glass
for i in 0..6 { box(black, C - 17 + i * 0.6, 30, 12 + i * 8, 34 - i * 1.2, 18, 5); }
box(red, C - 1.5, 30, 8, 3, 18, 52);
// side skirts, door lines
box(black, 0, 5, 50, 84, 3, 68);
for z in [64, 117] { box(black, 0, 9, z, 14, 18, 1); box(black, 70, 9, z, 14, 18, 1); }
box(black, 0, 21, 72, 12, 1.4, 8); box(black, 72, 21, 72, 12, 1.4, 8);
// air intakes behind the doors
for i in 0..14 { box(grille, 0, 13 + i * 0.6, 50 + i, 84, 13 - i * 0.55, 1); }
// front: two large intakes, a thin blade between them
for s in [-1, 1] { for i in 0..11 { box(grille, C + s * 21 - 12 + i * 0.35, 7 + i * 0.7, 150, 24 - i * 0.9, 1, 30); } box(red, C + s * 20 - 1, 5, 150, 2, 9, 30); }
box(black, C - 8, 6, 150, 16, 3.5, 30); box(black, 0, 5, 158, 84, 1.4, 22);
// the tail
box(grille, C - 33, 22, 0, 66, 6, 3); box(black, C - 34, 5, 0, 68, 12, 8);
for s in [-1, 1] { for i in 0..4 { box(black, C + s * (8 + i * 6) - 1, 5, 0, 2, 9, 10); } }
pop();
// lights: a Y on each side, in front and at the back
push(); mode("paint");
for s in [-1, 1] {
    for i in 0..12 { box(led, C + s * (19 + i * 1.2) - 1, 14 + i * 0.6, 160 - i * 0.2, 2, 2.2, 14); }
    for i in 0..5 { box(led, C + s * (25 + i) - 1, 15.5 - i * 0.7, 160, 2, 1.6, 14); }
    box(amber, C + s * 35 - 3, 17, 156, 6, 1.5, 6);
}
for s in [-1, 1] { box(tail, C + s * 24 - 8, 25, 0, 16, 1.6, 2); for i in 0..5 { box(tail, C + s * (24 - i) - 1, 25 + i, 0, 2, 1.4, 2); box(tail, C + s * (24 - i) - 1, 25 - i, 0, 2, 1.4, 2); } }
box(gold, C - 1.5, 15, 170, 3, 4, 10);
pop();

// hollow: a skin of one voxel, two where it slopes
for z in 1..178 { for y in 6..47 {
    let w = 100.0;
    for d in [[1, 0], [-1, 0], [0, 1], [0, -1]] { w = min(w, half(y + d[0] + 0.0, z + d[1] + 0.0)); }
    if w > 2.2 { box(air, C - w + 1.0, y, z, 2 * w - 2.0, 1, 1); }
} }

// chassis: floor, sills, bulkheads, the members that take a crash in front, the roof frame
box(tub, C - 30, 6, 44, 60, 1.5, 84);
for s in [-1, 1] {
    box(tub, C + s * 31 - 2.5, 7, 46, 5, 6, 80);
    box(tub, C + s * 15 - 2, 9, 126, 4, 5, 42);
    box(tub, C + s * 15 - 2, 9, 6, 4, 5, 40);
}
box(tub, C - 33, 7, 126, 66, 19, 2); box(tub, C - 32, 7, 58, 64, 24, 2); box(tub, C - 24, 9, 166, 48, 5, 2.5); box(tub, C - 26, 12, 4, 52, 5, 2);
for s in [-1, 1] { line(tub, C + s * 32, 25, 126, C + s * 22, 43, 95, 1.1); line(tub, C + s * 22, 43, 95, C + s * 22, 43, 68, 1.1); line(tub, C + s * 22, 43, 68, C + s * 30, 28, 58, 1.1); }
box(tub, C - 22, 43, 94, 44, 1.5, 2);
// engine, gearbox, radiators, tank, battery
box(engine, C - 11, 9, 24, 22, 15, 26); box(engine, C - 7, 24, 27, 14, 5, 20); box(engine, C - 7.5, 9, 7, 15, 12, 17);
for s in [-1, 1] { box(engine, C + s * 21 - 8, 9, 156, 16, 6, 2.5); }
box(tank, C - 22, 9, 50, 44, 13, 7);
// front axle drive and steering, wheel suspension and brakes, exhaust
box(engine, C - 8, 9, 127, 16, 8, 17);
for s in [-1, 1] { for z in [32, 137] { box(engine, C + s * 16.5 - 3.5, 9, z - 5, 7, 11, 10); } box(engine, C + s * 17 - 5, 10, 3, 10, 9, 8); } box(engine, C - 13, 9, 146, 26, 6, 3);
// seats, dashboard, steering wheel
for s in [-1, 1] { box(seat, C + s * 14 - 8, 7, 76, 16, 8, 20); push(); move(C + s * 14 - 8, 13, 72); rotate("x", -18); box(seat, 0, 0, 0, 16, 24, 5); pop(); }
box(seat, C - 32, 19, 114, 64, 7, 11); push(); move(C - 14, 24, 109); rotate("x", 25); ring(black, 0, 0, 0, 5.5, 4, 1.5, 0); pop(); line(black, C - 14, 20, 108, C - 14, 21, 115, 1.0);

// wheel arches, brakes, wheels
fn axle(z, rim) {
    for s in [-1, 1] {
        push(); move(42, 13.5, z); if s < 0 { scale(-1, 1, 1); }
        push(); rotate("z", -90); cylinder(black, 0, 20, 0, 15.6, 17.5); cylinder(air, 0, 22, 0, 14.4, 24); pop();
        box(air, 20, -15, -18, 20, 8, 36);                                                                     // the arches are open below
        box(tub, 14, -2, -2.5, 9, 5, 5); box(tub, 17, 2, -3, 4, 14, 6);                       // the arm and the spring that hold it
        push(); rotate("z", -90); cylinder(wheel_tire, 0, 26, 0, 13.6, rim); cylinder(wheel_edge, 0, 26 + rim - 1, 0, 10.6, 1); cylinder(air, 0, 26 + rim - 3, 0, 9.6, 3.2); cylinder(wheel_rim, 0, 26, 0, 9.6, rim - 4); pop();
        for i in 0..5 { push(); rotate("x", i * 72); box(wheel_edge, 26 + rim - 3, -1.2, 0, 2.6, 2.4, 10); pop(); }
        push(); rotate("z", -90); cylinder(wheel_rim, 0, 26 + rim - 3, 0, 2.6, 3); pop();
        pop();
    }
}
axle(137, 10); axle(32, 11);
// mirrors, wing edge, exhausts
for s in [-1, 1] { box(black, C + s * 36 - 2, 28, 111, 4, 1.5, 2); box(red, C + s * 38.5 - 2.5, 28, 109, 5, 4, 5); push(); mode("add"); pop(); }
box(black, C - 32, 36, 1, 64, 1.5, 6);
for s in [-1, 1] { for q in [9, 16] { box(chrome, C + s * q - 2.5, 14, -0, 5, 4, 5); box(grille, C + s * q - 1.5, 15, -0, 3, 2, 2); } }

view("front", 150, 62, 290, 42, 18, 100);
view("side", 330, 45, 90, 42, 20, 90);
view("back", -70, 80, -120, 42, 20, 70);
view("top", 42, 330, 60, 42, 10, 90);
light(#{ elevation: 32, azimuth: 60, sun: 2.4, sky: 0.7, horizon: "#d8dde6", zenith: "#5b7fb8", fog: 0.001, exposure: 0.9, bloom: 0.05 });
