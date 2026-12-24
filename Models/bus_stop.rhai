// Neon bus stop at night, 14 x 8.5 x 8.5 m. Reference for the language: Docs/Modeling.md
//
// Seen from the road (low z). From front to back: road, tactile strip, pavement with glass
// panels, then the shelter (x 136..372) between a dark corner (left) and a workshop wall (right).
// Everything technical stands on the roof behind, in the haze.

let W = 560; let H = 340; let D = 340;
model(W, H, D);

name("G", 14);       // height of the pavement
name("BACK", 236);   // back wall of the shelter
name("FRONT", 150);  // front of the canopy
name("LOW", 124);    // lower edge of the canopy
name("TOP", 184);    // its roof
name("ROOF", 170);   // roof of the buildings behind

// ---------------------------------------------------------------- materials
material("concrete", "#8d9fa3", #{ vary: 0.07, shades: 6, tint: "#7c9196", grain: 0.07, base: "concrete" });
material("stain",    "#687a7e", #{ vary: 0.08, shades: 4, grain: 0.08, base: "concrete" });
material("joint",    "#50585b", #{ base: "concrete" });
material("paving",   "#6f7779", #{ vary: 0.08, shades: 5, gloss: 0.3, grain: 0.06, base: "concrete" });
material("asphalt",  "#23282b", #{ vary: 0.15, shades: 4, gloss: 0.35, grain: 0.1, base: "concrete" });
material("white",    "#d9dedd", #{ vary: 0.04, shades: 3, gloss: 0.15, grain: 0.03, base: "metal" });
material("steel",    "#9aabb0", #{ vary: 0.06, shades: 3, gloss: 0.5, grain: 0.03, base: "metal" });
material("black",    "#14191b", #{ vary: 0.1, shades: 2, gloss: 0.4, grain: 0.03, base: "metal" });
material("grid",     "#3c494d", #{ gloss: 0.3, base: "metal" });
material("gold",     "#d99a1c", #{ vary: 0.05, shades: 3, grain: 0.05 });
material("stud",     "#a8823a", #{ vary: 0.12, shades: 3, gloss: 0.3, base: "metal" });
material("red",      "#c9302c", #{ vary: 0.06, shades: 3, gloss: 0.2, base: "wood" });
material("wine",     "#7c1b1d", #{ base: "wood" });
material("blue",     "#3fa4da", #{ grain: 0.12 });
material("knob",     "#a9a68e", #{ vary: 0.1, shades: 4, gloss: 0.35, base: "metal" });
material("glass",    "#12666b", #{ vary: 0.12, shades: 4, tint: "#1b7f86", gloss: 0.85, emissive: 0.25, grain: 0.0 });
material("goldlit",  "#d08a12", #{ emissive: 0.35 });
material("sign",     "#c9ecee", #{ emissive: 0.75, base: "metal" });
material("panel",    "#a4e4ee", #{ emissive: 1.0, base: "metal" });
material("lamp",     "#aaf0fb", #{ emissive: 6, base: "metal" });
material("tube",     "#a0ecfb", #{ emissive: 7, base: "metal" });
material("pink",     "#ff2f7d", #{ emissive: 4.5, base: "metal" });
material("cyan",     "#19c4f2", #{ emissive: 4.5, base: "metal" });
material("deepcyan", "#0f86c4", #{ emissive: 2.2, base: "metal" });
material("ember",    "#ff4a22", #{ emissive: 6, base: "metal" });
material("dimred",   "#e2381c", #{ emissive: 2.2, base: "metal" });
material("spark",    "#ffe2d2", #{ emissive: 5, base: "metal" });

name("cast", blocks(mix(concrete, stain, 0.22, 9), 62, 46, 62, #{ joint: joint, offset: 0 }));
name("slabs", blocks(mix(paving, stain, 0.12, 7), 74, 20, 52, #{ joint: black, offset: 0.5 }));

// ---------------------------------------------------------------- parts
// Upright ladder facing the road.
fn ladder(p, x, y, z, w, h, step) {
    box(p, x, y, z, 2, h, 2);
    box(p, x + w - 2, y, z, 2, h, 2);
    for i in range(y + 3, y + h - 1, step) { box(p, x + 2, i, z, w - 4, 1, 1); }
}

// Girder between two points in a plane z = const: two chords and a zigzag (or rungs).
fn girder(p, x0, y0, x1, y1, z, high, step, zigzag) {
    line(p, x0, y0, z, x1, y1, z, 1);
    line(p, x0, y0 + high, z, x1, y1 + high, z, 1);
    let n = ((x1 - x0) / step).to_int();
    let dx = (x1 - x0) / n.to_float(); let dy = (y1 - y0) / n.to_float();
    for i in 0..n {
        let x = x0 + i * dx; let y = y0 + i * dy;
        if zigzag && i % 2 == 1 { line(p, x, y + high, z, x + dx, y + dy, z, 0.8); }
        else if zigzag { line(p, x, y, z, x + dx, y + dy + high, z, 0.8); }
        else { line(p, x, y, z, x, y + high, z, 0.8); }
    }
}

// Square lattice tower.
fn tower(p, x, y, z, w, h, bay) {
    for a in [[0, 0], [w - 2, 0], [0, w - 2], [w - 2, w - 2]] { box(p, x + a[0], y, z + a[1], 2, h, 2); }
    for i in range(y, y + h, bay) {
        box(p, x, i, z, w, 2, 2); box(p, x, i, z + w - 2, w, 2, 2);
        box(p, x, i, z, 2, 2, w); box(p, x + w - 2, i, z, 2, 2, w);
        if i + bay <= y + h {
            line(p, x + 1, i + 1, z + 1, x + w - 1, i + bay, z + 1, 0.9);
            line(p, x + w - 1, i + 1, z + 1, x + 1, i + bay, z + 1, 0.9);
        }
    }
    box(p, x, y + h - 2, z, w, 2, w);
}

// Thin rod with a red warning light.
fn beacon(x, y, z, h) {
    box(black, x, y, z, 1, h, 1);
    box(ember, x - 0.5, y + h, z - 0.5, 2, 2, 2);
}

// Clamp with a bolt, on a wall facing the road.
fn clamp_(x, y, z) {
    box(steel, x, y, z - 2, 7, 7, 2);
    box(black, x + 2, y + 2, z - 4, 3, 3, 2);
}

// Ticket machine, 30 wide, facing the road.
fn machine(x, z, mark) {
    push(); move(x, G + 3, z);
    box(white, 0, 0, 0, 30, 82, 24);
    box(white, -1, 78, -1, 32, 5, 26);
    box(black, 0, 12, -0.5, 30, 1, 1);
    box(wine, 0, 71, -1, 30, 1, 1);
    box(wine, 0, 36, -1, 30, 1, 1);
    // screen
    box(air, 2, 56, 0, 26, 13, 4);
    box(black, 2, 56, 4, 26, 13, 2);
    line(cyan, 9, 64, 3, 14, 59, 3, 1.2);
    if mark { line(cyan, 14, 59, 3, 23, 67, 3, 1.2); } else { line(cyan, 14, 59, 3, 20, 65, 3, 1.2); }
    box(deepcyan, 3, 57, 3, 24, 1, 1);
    // speaker
    push(); move(4, 40, -1); repeat(8, 3, 0, 0); repeat(4, 0, 3, 0); box(black, 0, 0, 0, 1.5, 1.5, 2); pop();
    // collection box
    box(air, 3, 14, 0, 24, 20, 16);
    box(black, 3, 14, 15, 24, 20, 2);
    box(steel, 3, 14, 6, 24, 1, 9);
    box(deepcyan, 4, 32, 3, 22, 1, 1);
    box(steel, 8, 15, 9, 6, 5, 4); box(steel, 17, 15, 10, 5, 8, 3);
    pop();
}

// Panel of knobs, w x h, on a wall facing the road; `lit` = share of glowing ones.
fn knobs(x, y, z, w, h, lit) {
    box(steel, x, y, z - 1, w, h, 1);
    box(black, x, y, z - 2, w, 1, 1); box(black, x, y + h - 1, z - 2, w, 1, 1);
    box(black, x, y, z - 2, 1, h, 1); box(black, x + w - 1, y, z - 2, 1, h, 1);
    for i in range(3, w - 3, 5) { for k in range(3, h - 3, 5) {
        box(if rand(0, 1) < lit { panel } else { knob }, x + i, y + k, z - 4, 2, 2, 3);
    } }
}

fn screw(x, y, z) { box(black, x, y, z - 1, 2, 2, 1); }

// ---------------------------------------------------------------- ground
box(asphalt, 0, 0, 0, W, 6, 56);
box(gold, 0, 5, 14, W, 1, 3);
box(gold, 0, 5, 20, W, 1, 1);
push(); chance(0.25); mode("paint"); box(asphalt, 0, 5, 14, W, 1, 7); pop();
// Drain: a slot with bars.
box(air, 0, 3, 40, W, 3, 10);
push(); repeat(140, 4, 0, 0); box(grid, 0, 5, 40, 2, 1, 10); pop();
box(steel, 0, 4, 38, W, 3, 2);
box(steel, 0, 4, 50, W, 3, 2);
box(slabs, 0, 0, 56, W, G, D - 56);
box(steel, 0, G - 1, 56, W, 1, 3);
// Tactile strip: plates of studs.
box(black, 0, G - 1, 61, W, 1, 15);
for p in 0..23 {
    push(); move(1 + p * 24.5, G, 62); repeat(7, 3, 0, 0); repeat(4, 0, 0, 3.5);
    box(stud, 0, 0, 0, 2, 1, 2);
    pop();
}

// Glass panels in the pavement, with a wire pattern below the surface.
fn pane(x, z, w, d) {
    box(steel, x - 3, G - 3, z - 3, w + 6, 4, d + 6);
    box(air, x, G - 1, z, w, 3, d);
    box(glass, x, G - 3, z, w, 2, d);
    mode("paint");
    for i in range(0, w, 16) {
        line(grid, x + i, G - 1.5, z, x + i + 8, G - 1.5, z + d / 2.0, 0.7);
        line(grid, x + i + 8, G - 1.5, z + d / 2.0, x + i, G - 1.5, z + d, 0.7);
        line(grid, x + i + 16, G - 1.5, z, x + i + 8, G - 1.5, z + d / 2.0, 0.7);
        line(grid, x + i + 8, G - 1.5, z + d / 2.0, x + i + 16, G - 1.5, z + d, 0.7);
    }
    mode("set");
}
for i in 0..6 { pane(120 + i * 70, 104, 64, 30); }
for i in 0..3 { pane(190 + i * 70, 140, 64, 30); }

// Raised step along the buildings.
box(cast, 0, G, 214, 184, 3, 40);
box(cast, 130, G, 178, 440, 3, 70);

// ---------------------------------------------------------------- buildings
// Left corner.
box(cast, 0, G, 84, 14, 158, 166);
box(cast, 14, G, 250, 124, 156, 12);
// Shelter: back wall and the block on its left.
box(cast, 136, G, BACK, 236, TOP - G, 14);
box(cast, 136, G, 196, 46, 66, 42);
box(steel, 136, 80, 196, 46, 1, 42);
box(cast, 176, 80, 200, 6, LOW - 80, 38);
// Workshop wall on the right, and the corner coming forward.
box(cast, 370, G, 226, 152, TOP - G, 24);
box(cast, 520, G, 92, 40, TOP - G, 160);
box(cast, 512, 150, 88, 48, 12, 150);
// Roof and back.
box(cast, 0, ROOF - 6, 240, W, 6, 100);
box(cast, 0, G, 330, W, ROOF - G, 10);
for x in [130, 250, 370, 500] { box(cast, x, G, 262, 8, ROOF - G, 70); }

// Cracks and stains running down.
mode("paint");
tube(joint, [[160, 60, 196], [164, 48, 196], [158, 40, 196], [165, 28, 196], [162, 20, 196]], 0.7);
tube(joint, [[340, 90, 236], [336, 82, 236], [341, 74, 236]], 0.7);
tube(joint, [[446, 52, 226], [452, 40, 226], [447, 32, 226], [455, 20, 226]], 0.7);
chance(0.3);
for i in 0..26 { let x = rand(376, 516); box(stain, x, rand(20, 60), 226, 2, rand(10, 40), 1); }
for i in 0..20 { let x = rand(186, 366); box(stain, x, rand(80, 100), BACK, 2, rand(10, 30), 1); }
chance(1);
mode("set");

// ---------------------------------------------------------------- shelter, inside
// Yellow band with the line's name, torn at one place.
box(gold, 238, 106, BACK, 132, 11, 1);
box(gold, 238, 102, BACK, 132, 2, 1);
line(concrete, 262, 101, BACK + 0.5, 266, 108, BACK + 0.5, 1); line(concrete, 266, 108, BACK + 0.5, 263, 111, BACK + 0.5, 1);
line(concrete, 263, 111, BACK + 0.5, 268, 118, BACK + 0.5, 1);
text(sign, "LAST RIDE HOME.", 278, 108, BACK - 1, 1, 1);

// Screen behind a cage.
box(steel, 192, 82, BACK - 2, 38, 52, 2);
box(deepcyan, 194, 84, BACK - 3, 34, 44, 1);
box(cyan, 194, 84, BACK - 3, 34, 26, 1);
for i in 0..4 { line(deepcyan, 196 + i, 86, BACK - 2.5, 222 + i, 106, BACK - 2.5, 0.9); }
push(); repeat(12, 3, 0, 0); box(grid, 194, 80, BACK - 6, 1, 52, 1); pop();
for y in [80, 98, 116, 131] { box(steel, 191, y, BACK - 7, 40, 1, 2); }
for x in [191, 229] { for y in [80, 131] { box(steel, x, y, BACK - 6, 2, 2, 6); } }
tube(black, [[206, 82, BACK - 1], [205, 66, BACK - 1], [198, 52, BACK - 1], [199, 30, BACK - 1], [192, 17, BACK - 1]], 1);

// Pink tube low on the wall.
box(pink, 186, G + 17, BACK - 4, 182, 2, 2);
for x in [184, 246, 306, 367] { box(white, x, G + 15, BACK - 5, 3, 6, 5); }

// Bench: two seats on slanted legs, padded backs.
for s in 0..2 {
    push(); move(236 + s * 54, G, BACK);
    box(white, 0, 32, -24, 52, 3, 24);
    box(red, 13, 35, -21, 28, 2, 17);
    push(); move(14, 37, -20); repeat(9, 3, 0, 0); repeat(5, 0, 0, 3); box(wine, 0, 0, 0, 1, 0.6, 1); pop();
    box(white, 3, 43, -5, 46, 1, 4); box(white, 3, 59, -5, 46, 1, 4);
    box(white, 3, 35, -4, 2, 28, 4); box(white, 47, 35, -4, 2, 28, 4);
    box(red, 6, 45, -7, 40, 13, 5);
    push(); move(8, 47, -7.5); repeat(13, 3, 0, 0); repeat(4, 0, 3, 0); box(wine, 0, 0, 0, 1, 1, 1); pop();
    for x in [4, 47] {
        line(black, x, 32, -22, x + 4, 14, -3, 1.4);
        box(white, x - 1, 28, -24, 5, 4, 4);
        clamp_(x - 2, 25, 0);
    }
    pop();
}
box(white, 340, 78, BACK - 4, 8, 9, 4); box(cyan, 342, 81, BACK - 5, 4, 4, 1);
box(white, 285, 48, BACK - 6, 10, 12, 6); screw(287, 55, BACK - 6); screw(291, 50, BACK - 6);

// ---------------------------------------------------------------- canopy
box(black, 136, TOP - 2, FRONT, 236, 4, BACK - FRONT + 4);        // roof sheet
box(panel, 139, TOP - 4, FRONT + 4, 230, 2, BACK - FRONT - 4);    // ceiling
for i in 0..23 { for k in 0..8 {
    let r = rand(0, 1);
    if r < 0.42 { box(lamp, 140 + i * 10, TOP - 5, FRONT + 5 + k * 10, 8, 1, 8); }
    else if r < 0.6 { box(steel, 140 + i * 10, TOP - 5, FRONT + 5 + k * 10, 8, 1, 8); }
} }
for x in [213, 290] { box(white, x, TOP - 7, FRONT, 2, 3, BACK - FRONT); }
// Front: sign, slats above it, frame.
box(sign, 140, LOW + 3, FRONT + 1, 230, 21, 2);
box(panel, 140, LOW + 24, FRONT + 2, 230, 13, 1);
push(); repeat(39, 6, 0, 0); box(black, 140, LOW + 24, FRONT + 1, 1.5, 13, 1); pop();
box(black, 136, LOW + 24, FRONT, 236, 1, 3); box(black, 136, LOW + 37, FRONT, 236, 1, 3);
for x in [136, 250, 368] { box(black, x, LOW, FRONT - 1, if x == 250 { 7 } else { 4 }, TOP - LOW, 5); }
box(black, 136, LOW, FRONT - 1, 236, 4, 5);
box(black, 136, TOP - 3, FRONT - 1, 236, 4, 5);
// Sides: frame bars back to the wall.
for x in [136, 368] {
    box(black, x, LOW, FRONT, 4, 3, BACK - FRONT);
    box(sign, x + 1, LOW + 3, FRONT + 4, 1, 20, BACK - FRONT - 4);
    box(black, x, LOW + 23, FRONT, 4, 2, BACK - FRONT);
}
text(goldlit, "BUS-12", 176, LOW + 6, FRONT, 2, 1);
text(goldlit, "NIGHT.LINE.♥", 262, LOW + 6, FRONT, 1, 1);
box(black, 349, LOW + 7, FRONT, 14, 8, 1); text(cyan, "07", 350.5, LOW + 7.5, FRONT - 1, 1, 1);

// Frame hanging down on the left, with a ladder to the roof.
for x in [136, 178] { box(black, x, 80, FRONT - 1, 3, LOW - 80, 3); }
box(black, 136, 80, FRONT - 1, 45, 2, 3);
box(steel, 139, 96, FRONT, 39, 1, 1);
ladder(white, 152, 81, FRONT + 1, 13, 98, 5);
for y in [88, 112] { box(white, 180, y, FRONT, 6, 5, 3); }
box(black, 136, 80, FRONT, 3, 2, 48); box(black, 178, 80, FRONT, 3, 2, 52);

// ---------------------------------------------------------------- right wall
box(joint, 374, 134, 225, 146, 34, 1);
for g in 0..4 {
    let n = [4, 3, 2, 1][g];
    for i in 0..n { for k in 0..6 {
        box(pink, 390 + g * 36 + i * 5 + k * 1.6, 141 + k * 3, 223, 3, 1.6, 2);
    } }
}
box(steel, 372, 168, 220, 150, 3, 6); box(steel, 372, 130, 220, 150, 3, 6);
for x in [376, 412, 424, 460, 496, 508] { clamp_(x, 168, 222); clamp_(x + 4, 127, 222); }
knobs(374, 80, 226, 48, 46, 0.0);
knobs(423, 80, 226, 48, 46, 0.06);
knobs(472, 80, 226, 48, 46, 0.4);
box(pink, 424, 75, 221, 96, 2, 2);
for x in [422, 470, 517] { box(white, x, 73, 221, 3, 5, 5); }
text(blue, "NOVA.CITY", 440, 46, 225, 1, 1);
text(blue, "♥", 464, 56, 225, 1, 1);
for a in [[374, 20], [374, 70], [514, 20], [430, 20]] { screw(a[0], a[1], 226); }
machine(384, 192, false);

// Corner on the right: knobs, screen, tube; it faces left.
push(); move(520, 0, 226); rotate("y", 90);
knobs(4, 80, 0, 48, 46, 0.1);
knobs(54, 80, 0, 48, 46, 0.0);
box(pink, 0, 75, -4, 104, 2, 2);
for x in [50, 102] { box(white, x, 73, -5, 3, 5, 5); }
box(black, 60, 92, -12, 36, 32, 9);
box(deepcyan, 62, 94, -13, 32, 28, 1);
box(cyan, 62, 108, -13, 32, 14, 1);
text(sign, "NEXT", 67, 111, -14, 1, 1);
text(sign, "2 MIN", 64, 98, -14, 1, 1);
pop();

// ---------------------------------------------------------------- left corner
machine(26, 222, true);
box(deepcyan, 18, 116, 247, 62, 12, 3); box(black, 17, 115, 248, 64, 14, 2);
text(spark, "OPEN LATE♥", 20, 118, 246, 1, 1);
// Window with bars; a faint light behind it.
box(black, 92, 52, 247, 42, 88, 4);
for i in 0..2 { for k in 0..3 {
    box(if i == 0 && k == 1 { deepcyan } else { glass }, 95 + i * 19, 55 + k * 28, 246, 17, 26, 2);
} }
tube(black, [[82, 168, 248], [82, 120, 248], [80, 80, 248], [84, 50, 248], [78, 17, 248]], 1.2);
box(tube, 92, 158, 240, 60, 2, 2);
for x in [94, 148] { box(black, x, 156, 240, 2, 8, 12); }

// Stop post at the kerb.
push(); move(118, G, 82);
box(white, 0, 0, 0, 34, 86, 16);
box(white, -1, 84, -1, 36, 4, 18);
for y in [12, 38, 56, 76] { box(wine, 0, y, -1, 34, 1, 1); }
box(ember, 4, 60, -1, 26, 12, 1); box(wine, 3, 59, -1, 28, 1, 2); box(wine, 3, 72, -1, 28, 1, 2);
text(wine, "STOP", 5.5, 62.5, -2, 1, 1);
box(wine, 0, 41, -1, 34, 14, 1);
push(); move(2, 43, -2); repeat(10, 3, 0, 0); repeat(4, 0, 3, 0); box(ember, 0, 0, 0, 1.6, 1.6, 1); pop();
box(joint, 3, 14, -1, 28, 22, 1); box(sign, 4, 15, -1, 26, 20, 1);
text(joint, "WAIT", 5.5, 26.5, -1.5, 1, 1.5); text(joint, "HERE", 5.5, 16.5, -1.5, 1, 1.5);
for a in [[2, 80], [30, 80], [2, 4], [30, 4]] { screw(a[0], a[1], 0); }
pop();

// ---------------------------------------------------------------- on the roof
// Railings along all edges.
for r in [[0, 138, 252, ROOF], [136, 236, 240, TOP], [370, 190, 230, TOP]] {
    push(); move(r[0], r[3], r[2]);
    box(grid, 0, 0, 0, r[1], 2, 2); box(grid, 0, 8, 0, r[1], 1.5, 1.5);
    push(); repeat((r[1] / 7).to_int(), 7, 0, 0); box(grid, 0, 0, 0, 1.5, 9, 1.5); pop();
    pop();
}
push(); move(6, ROOF, 90); box(grid, 0, 0, 0, 2, 2, 164); box(grid, 0, 8, 0, 1.5, 1.5, 164);
repeat(23, 0, 0, 7); box(grid, 0, 0, 0, 1.5, 9, 1.5); pop();
push(); move(524, TOP, 92); box(grid, 0, 0, 0, 2, 2, 140); box(grid, 0, 8, 0, 1.5, 1.5, 140);
repeat(20, 0, 0, 7); box(grid, 0, 0, 0, 1.5, 9, 1.5); pop();

// Trusses holding the canopy: from its front edge up to a ridge, and down behind.
for i in 0..5 {
    let x = 140 + i * 57;
    line(steel, x, TOP + 1, FRONT + 2, x, 256, 232, 1.5);
    line(steel, x + 6, TOP + 1, FRONT + 2, x + 6, 256, 232, 1.1);
    for k in 1..9 {
        let t = k / 9.0;
        line(steel, x, TOP + 1 + 71 * t, FRONT + 2 + 80 * t, x + 6, TOP + 1 + 71 * t, FRONT + 2 + 80 * t, 0.9);
        if k % 2 == 0 { line(steel, x + 3, TOP + 1 + 71 * t, FRONT + 2 + 80 * t, x + 3, TOP, FRONT + 14 + 80 * t, 0.9); }
    }
    line(steel, x + 3, 256, 232, x + 3, TOP, 244, 1.4);
    if i < 4 { line(steel, x + 3, 256, 232, x + 60, 218, 191, 0.9); line(steel, x + 60, 256, 232, x + 3, 218, 191, 0.9); }
}
box(steel, 140, 255, 231, 234, 2, 2); box(steel, 140, 218, 190, 234, 1.5, 1.5);

// Mast with the long tilted girder and light tubes.
for x in [262, 304] { box(steel, x, ROOF, 262, 4, 118, 4); }
tower(grid, 276, ROOF, 258, 14, 150, 14);
girder(grid, 172, 238, 500, 296, 256, 7, 7, false);
girder(steel, 226, 252, 372, 276, 254, 6, 9, true);
line(tube, 232, 304, 252, 350, 325, 252, 1.3);
line(tube, 258, 264, 250, 372, 283, 250, 1.3);
for a in [[232, 304, 246, 246], [350, 325, 364, 275], [262, 288, 270, 250], [330, 321, 344, 272]] {
    line(grid, a[0], a[1], 253, a[2], a[3], 255, 1);
}
line(grid, 232, 304, 254, 350, 325, 254, 1);
line(grid, 258, 264, 252, 372, 283, 252, 1);
for a in [[272, 320, 14], [288, 320, 18], [300, 288, 26], [176, 246, 16], [212, 252, 14], [452, 294, 14], [468, 297, 18], [480, 299, 12]] {
    beacon(a[0], a[1] - 2, 257, a[2] - 2);
}
box(ember, 488, 298, 254, 8, 6, 1); box(black, 490, 300, 253, 4, 2, 2);

// Lit tube low over the left roof.
girder(grid, 24, 190, 200, 214, 246, 0, 22, true);
line(tube, 24, 190, 244, 200, 214, 244, 1.2);
for x in [30, 74, 118] { line(grid, x, ROOF, 250, x + 8, 190 + (x - 16) * 0.136, 246, 1.2); }

// Ladders up to nowhere.
ladder(grid, 106, ROOF, 256, 12, 156, 7);
ladder(grid, 92, ROOF, 260, 10, 74, 6);
ladder(grid, 126, ROOF, 258, 11, 88, 6);
box(grid, 92, 230, 256, 46, 1.5, 6);
for a in [[124, 270, 14], [131, 256, 18], [136, 262, 10]] { box(grid, 116, a[1] - 2, 257, a[0] - 114, 1.5, 1.5); beacon(a[0], a[1] - 2, 257, a[2]); }

// Towers in the haze.
tower(grid, 52, ROOF, 300, 28, 112, 28);
for k in 0..4 { box(tube, 51, 212 + k * 7, 299, 30, 3, 30); box(black, 53, 212 + k * 7, 301, 26, 3, 26); }
tower(grid, 10, ROOF, 312, 24, 52, 26);
tower(grid, 172, ROOF, 306, 26, 158, 20);
for i in 0..46 {
    let y = rand(180, 318); let s = rand(4, 15);
    box(grid, rand(162, 196), y, rand(300, 316), s, rand(2, 12), rand(4, 14));
}
for i in 0..26 { box(if rand(0, 1) < 0.25 { ember } else { panel }, rand(170, 198), rand(190, 326), 305, 1.6, 1.6, 2); }
box(ember, 200, 296, 302, 9, 12, 3); box(grid, 190, 300, 304, 14, 2, 2);
for t in [[422, 88], [466, 66]] {
    tower(black, t[0], ROOF, 286, 28, t[1], 22);
    for k in 0..3 { box(ember, t[0] + 16, ROOF + t[1] - 13 + k * 4, 284, 10, 1.6, 2); }
    box(dimred, t[0] + 1, ROOF + t[1] - 20, 284, 4, 7, 2); box(dimred, t[0] + 23, ROOF + t[1] - 24, 284, 4, 7, 2);
}
for x in [532, 544] { box(black, x, TOP - 14, 262, 2, 106, 2); }

// Chain and cables.
for i in 0..46 {
    let t = i / 45.0;
    let y = 278 + 14 * t - 22 * t * (1 - t);
    ring(grid, 372 + 186 * t, y, 262, 2.8, 1.4, if i % 2 == 0 { 1 } else { 2 });
}
tube(grid, [[4, 178, 258], [90, 214, 258], [200, 238, 258], [276, 256, 258]], 0.9);
tube(grid, [[304, 280, 262], [380, 252, 258], [450, 250, 288]], 0.9);

// ---------------------------------------------------------------- scene
light(#{ elevation: -40, sun: 0, horizon: "#3f9aa2", zenith: "#07272e", sky: 0.7,
         fog: 0.045, exposure: 0.72, bloom: 0.1 });
view("front",  280, 72, -78,  288, 126, 236);
view("bench",  210, 52, 120,  300, 66, 236);
view("stop",   30, 60, 20,    130, 78, 190);
view("right",  330, 60, 90,   500, 108, 226);
view("roof",   110, 214, 30,  320, 226, 260);
