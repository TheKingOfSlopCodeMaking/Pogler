// Gothic cathedral interior, 9 x 8 x 15 m. Reference for the language: Docs/Modeling.md
//
// Plan: the nave runs along z between two rows of pillars, an aisle on either side, the altar
// under the rose window at the far end. x = 180 is the axis; everything is mirrored there.

let W = 360; let H = 330; let D = 600; let MID = 180;
let ROW = 114;        // pillar row (and 246)
let WALL = 22;        // inner face of the outer wall
let BAY = 80; let FIRST = 60; let BAYS = 6;
let SPRING = 166;     // aisle vaults and arcade arches start here
let HIGH = 232;       // nave vault starts here
let END = 566;        // inner face of the end wall
model(W, H, D);

// ---------------------------------------------------------------- materials
material("stone",  "#c6bca4", #{ vary: 0.13, shades: 7, tint: "#a9ab98", grain: 0.05 });
material("trim",   "#a99a80", #{ vary: 0.12, shades: 4, tint: "#93806a", grain: 0.07 });
material("deep",   "#6e6150", #{ vary: 0.15, shades: 3, grain: 0.08 });
material("gold",   "#cda553", #{ gloss: 0.55, base: "metal", vary: 0.1, shades: 3, grain: 0.05 });
material("iron",   "#1d1c20", #{ gloss: 0.25, base: "metal" });
material("wood",   "#6b2a1c", #{ vary: 0.15, shades: 5, base: "wood", gloss: 0.12 });
material("marble", "#cfd2d6", #{ vary: 0.05, shades: 4, gloss: 0.55, grain: 0.02 });
material("grey",   "#8a92a0", #{ vary: 0.08, shades: 3, gloss: 0.55, grain: 0.02 });
material("slate",  "#39414f", #{ vary: 0.1, shades: 3, gloss: 0.6, grain: 0.03 });
material("robe",   "#0c0b0d", #{ vary: 0.1, shades: 2 });
material("sash",   "#e01818", #{ emissive: 0.5 });
material("wax",    "#efe2c4", #{ vary: 0.05, shades: 2 });
material("flame",  "#ffc07c", #{ emissive: 7 });
material("ember",  "#ff5030", #{ emissive: 5 });
material("glass",  "#fff3dc", #{ emissive: 5.5 });
material("pale",   "#cfe6d0", #{ emissive: 2.2 });
material("blue",   "#3c62d8", #{ emissive: 1.6 });
material("red",    "#d8433a", #{ emissive: 1.6 });
material("leaf",   "#2f5a34", #{ vary: 0.25, shades: 4 });
material("teal",   "#3f8a80", #{ vary: 0.2, shades: 3 });
material("bloom",  "#b42a22", #{ vary: 0.2, shades: 3 });

name("ashlar", blocks(stone, 9, 6, 9));
name("fine", blocks(stone, 4, 3, 4));
name("dressed", blocks(trim, 7, 5, 7));

// ---------------------------------------------------------------- small things
// A figure in a robe, h voxels high, facing -z.
fn saint(x, y, z, paint, halo) {
    lathe(paint, x, y, z, [[4.2, 0], [3.4, 4], [2.6, 12], [3.4, 17], [3.0, 19], [1.2, 20]], #{ flutes: 7, depth: 0.7 });
    sphere(paint, x, y + 22.5, z, 2.1);
    line(paint, x - 3, y + 16, z - 1, x - 0.5, y + 12, z - 4, 1.0);
    line(paint, x + 3, y + 16, z - 1, x + 0.5, y + 13, z - 4, 1.0);
    if halo { ring(gold, x, y + 23, z + 1.5, 4.6, 3.4, 1); }
}

// Leaves around a capital.
fn crown(x, y, z, r, n) {
    push(); move(x, y, z); radial(n, "y", 0, 0);
    line(trim, r - 3, 0, 0, r, 5, 0, 1.5, 1.1);
    line(trim, r, 5, 0, r + 1.6, 7, 0, 1.1, 0.8);
    sphere(stone, r + 1.4, 7, 0, 1.3);
    pop();
}

fn pillar(x, z) {
    // Foot.
    lathe(dressed, x, 1, z, [[17, 0], [17, 4], [15, 5], [15, 9], [13, 11], [14, 13], [11, 16]], #{ sides: 8 });
    // Clustered shaft.
    lathe(ashlar, x, 14, z, [[9, 0], [9, 90]]);
    push(); move(x, 14, z); radial(8, "y", 0, 0);
    cylinder(ashlar, 8.6, 0, 0, 2.7, 90);
    pop();
    lathe(gold, x, 84, z, [[12.2, 0], [12.2, 2]], #{ sides: 0, flutes: 8, depth: 1 });
    // First capital, a ledge for the statues.
    lathe(dressed, x, 98, z, [[10, 0], [11.5, 3], [11.5, 5]]);
    crown(x, 102, z, 13, 16);
    lathe(dressed, x, 104, z, [[11, 0], [16, 6], [18, 7], [18, 10], [16, 11]], #{ sides: 8 });
    // Storey of statues under little canopies.
    lathe(fine, x, 114, z, [[8, 0], [8, 40]], #{ sides: 8 });
    push(); move(x, 0, z); radial(4, "y", 0, 0);
    saint(0, 115, -12, stone, true);
    pop();
    push(); move(x, 0, z); rotate("y", 45); radial(4, "y", 0, 0);
    cylinder(fine, 13, 115, 0, 1.8, 30);
    sphere(gold, 13, 146, 0, 1.8);
    line(trim, 13, 146, 0, 13, 152, 0, 1.6, 0.6);
    pop();
    push(); move(x, 0, z); radial(4, "y", 0, 0);
    ring(gold, 0, 141, -14.5, 6.5, 5.2, 1);
    pop();
    // Second capital and the shaft that carries the high vault.
    crown(x, 150, z, 12, 16);
    lathe(dressed, x, 152, z, [[9, 0], [15, 6], [17, 7], [17, 10], [14, 12], [12, 14]], #{ sides: 8 });
}

fn lantern(x, y, z, top) {
    for h in range(y + 17, top, 3) { box(iron, x - 0.5, h, z - 0.5, 1, 2, 1); }
    ring(iron, x, y + 15, z - 0.5, 2.6, 1.6, 1);
    lathe(iron, x, y, z, [[1, -4], [4, -1], [4, 0]], #{ sides: 6 });
    lathe(ember, x, y, z, [[2, 0], [2, 7]]);
    push(); move(x, y, z); radial(6, "y", 0, 0); box(iron, 3, 0, -0.5, 1, 8, 1); pop();
    lathe(iron, x, y + 8, z, [[6.5, 0], [5, 2], [2, 5], [1, 7]], #{ sides: 6 });
}

fn candle(x, y, z, h) {
    box(wax, x, y, z, 2, h, 2);
    box(flame, x + 0.5, y + h, z + 0.5, 1, 2, 1);
}

fn candle_table(x, z) {
    box(iron, x, 13, z, 24, 1, 12);
    for a in [[0, 0], [23, 0], [0, 11], [23, 11]] { box(iron, x + a[0], 1, z + a[1], 1, 12, 1); }
    for i in 0..7 { for k in 0..3 {
        candle(x + 1 + i * 3 + rand(0, 1), 14, z + 1 + k * 4, 2 + rand(0, 5));
    } }
}

fn candle_stand(x, z) {
    lathe(iron, x, 1, z, [[4, 0], [1, 2], [1, 26], [3, 28], [3, 29]]);
    candle(x - 1, 30, z - 1, 5);
}

fn monk(x, z, sitting) {
    let y = if sitting { 7 } else { 1 };
    lathe(robe, x, y, z, [[3.6, 0], [3.2, 9], [3.0, 12], [1.6, 14]], #{ sides: 8 });
    lathe(sash, x, y + 7, z, [[3.5, 0], [3.5, 1]], #{ sides: 8 });
    lathe(robe, x, y + 13, z, [[2.2, 0], [2.2, 4], [1.2, 5]], #{ sides: 8 });
}

fn flowers(x, z, r) {
    blob(leaf, x, 2, z, r, 4, r * 0.7, 0.8, 0.35);
    for i in 0..(r * 2.5).to_int() {
        let a = rand(0, 6.28); let q = rand(0.2, 1.1) * r;
        sphere(if rand(0, 1) < 0.5 { bloom } else { teal }, x + q * cos(a), rand(3, 8), z + q * sin(a) * 0.7, rand(1.0, 2.0));
    }
}

fn pew(x, z, w) {
    box(wood, x, 1, z, w, 1, 9);
    box(wood, x, 6, z, w, 1.5, 7);
    box(wood, x, 2, z + 7, w, 14, 1.5);
    box(wood, x - 0.5, 16, z + 6, w + 1, 1, 3);
    for i in 0..3 { box(deep, x + 4 + i * (w - 6) / 3, 3, z + 8.4, (w - 6) / 3 - 3, 10, 0.6); }
    for e in [x - 1, x + w - 1] {
        box(wood, e, 1, z - 1, 2, 11, 10);
        box(wood, e, 1, z + 6, 2, 18, 3);
        sphere(wood, e + 1, 20, z + 7.5, 1.6);
    }
}

// Tall window with two lights and a round eye, in the xy plane; its opening is w wide.
fn window(x, y, z, w, spring, paint) {
    arch(paint, x, y, z + 6, w, spring, 1);
    arch(dressed, x, y, z - 1, w, spring, 10, #{ frame: 3, stone: 7 });
    box(trim, x - 0.75, y, z + 4, 1.5, spring + w * 0.4, 3);
    for i in 1..(spring / 14).to_int() + 1 { box(trim, x - w / 2, y + i * 14, z + 5, w, 1, 2); }
    ring(trim, x, y + spring + w * 0.36, z + 4, w * 0.24, w * 0.24 - 1.5, 3);
    box(dressed, x - w / 2 - 4, y - 4, z - 3, w + 8, 4, 10);
}

// ---------------------------------------------------------------- floor
box(blocks(grey, 0, 0, 0), 0, 0, 0, W, 1, D);
box(checker(marble, grey, 20, 0, 20), WALL, 0, 12, W - 2 * WALL, 1, END - 12);
push(); mirror("x", MID);
for b in 0..7 {                                  // inlaid squares in the aisles
    let z = 20 + b * BAY;
    box(slate, 32, 0, z + 2, 66, 1, 66);
    box(marble, 35, 0, z + 5, 60, 1, 60);
    push(); move(65, 0, z + 35); rotate("y", 45);
    box(slate, -22, 0, -22, 44, 1, 44); box(marble, -19, 0, -19, 38, 1, 38);
    box(slate, -12, 0, -12, 24, 1, 24); box(grey, -9, 0, -9, 18, 1, 18);
    pop();
}
box(slate, 160, 0, 12, 2, 1, 500);               // the middle path
pop();
box(veins(marble, grey, 26), 162, 0, 12, 36, 1, 500);

// ---------------------------------------------------------------- walls
push(); mirror("x", MID);
box(ashlar, 0, 0, 0, WALL, 226, D);              // outer wall
box(ashlar, ROW - 7, SPRING, 0, 14, H - SPRING - 8, D); // wall over the pillars
box(dressed, ROW + 6, 222, 0, 4, 3, END);        // string courses
box(gold, ROW + 7, 225, 0, 2, 1, END);
box(dressed, WALL - 1, 46, 0, 3, 3, END);
pop();
box(ashlar, 0, 0, 0, W, H - 8, 12);
box(ashlar, 0, 0, END, W, H - 8, D - END);
box(ashlar, 0, H - 14, 0, W, 6, D);              // over the vaults

push(); mirror("x", MID);
// Arches between the pillars.
push(); move(ROW, SPRING, FIRST + BAY / 2); repeat(BAYS, 0, 0, BAY); rotate("y", 90);
arch(air, 0, -1, -9, 58, 1, 18, #{ point: 0.8 });
arch(dressed, 0, 0, -8.5, 56, 0, 17, #{ point: 0.8, frame: 4, stone: 6 });
arch(ashlar, 0, 0, -6, 48, 0, 12, #{ point: 0.8, frame: 4, stone: 6 });
arch(air, 0, -1, -9, 48, 1, 18, #{ point: 0.8 });
pop();
push(); move(ROW, SPRING, FIRST - BAY / 2); rotate("y", 90);
arch(air, 0, -1, -9, 54, 1, 18, #{ point: 0.8 });
pop();
// High windows.
push(); move(ROW, 0, FIRST - BAY / 2); repeat(BAYS + 1, 0, 0, BAY); rotate("y", -90);
arch(air, 0, 238, -9, 30, 34, 18);
window(0, 238, -4, 30, 34, pale);
pop();
// Aisle windows, from the second bay on; blind arches with a saint before that.
push(); move(WALL, 0, FIRST + BAY * 3 / 2); repeat(BAYS - 1, 0, 0, BAY); rotate("y", -90);
arch(air, 0, 60, -1, 30, 74, 12);
window(0, 60, 1, 30, 74, glass);
pop();
push(); move(WALL, 0, FIRST + BAY / 2); rotate("y", -90);
arch(air, 0, 50, -1, 34, 70, 9);
arch(dressed, 0, 50, -3, 34, 70, 4, #{ frame: 4, stone: 7 });
lathe(dressed, 0, 40, 0, [[2, 0], [9, 9], [10, 12]], #{ sides: 8 });
scale(1.7, 1.7, 1.7); saint(0, 31, 0, trim, true);
pop();

// ---------------------------------------------------------------- pillars, half pillars
for i in 0..BAYS { pillar(ROW, FIRST + i * BAY); }
for i in 0..BAYS + 1 {
    let z = FIRST + i * BAY;
    if z < END - 10 {
        push(); move(WALL, 0, z);
        lathe(dressed, 0, 1, 0, [[14, 0], [14, 6], [11, 10], [9, 14]], #{ sides: 8 });
        for q in [[8, 0], [4, 7], [4, -7], [0, 11], [0, -11]] { cylinder(ashlar, q[0], 14, q[1], 3, 142); }
        lathe(gold, 0, 84, 0, [[12, 0], [12, 1.5]]);
        crown(0, 150, 0, 11, 14);
        lathe(dressed, 0, 152, 0, [[9, 0], [14, 6], [16, 8], [16, 11], [12, 14]], #{ sides: 8 });
        // A saint on a bracket.
        lathe(dressed, 12, 96, 0, [[1, 0], [3, 4], [6, 9], [7, 10], [7, 12]], #{ sides: 8 });
        rotate("y", -90);
        saint(0, 108, -12, stone, true);
        lathe(trim, 0, 136, -12, [[6, 0], [6, 3], [3, 5], [1, 12]], #{ sides: 6 });
        pop();
        // The high shaft on the nave side.
        push(); move(ROW, 0, z);
        for q in [[7, 0], [6, 5], [6, -5]] { cylinder(ashlar, q[0], 164, q[1], 2.6, HIGH - 164); }
        lathe(dressed, 7, HIGH - 8, 0, [[3, 0], [7, 5], [8, 6], [8, 8]], #{ sides: 8 });
        lathe(gold, 7, HIGH - 9, 0, [[6, 0], [6, 1]]);
        pop();
    }
}

// ---------------------------------------------------------------- vaults of the aisle
let lines = blocks(stone, 0, 2, 7);
for i in -1..BAYS + 1 {
    let z = FIRST + i * BAY;
    vault(ashlar, WALL, SPRING, z, ROW - WALL, BAY, 54, 5, 0.9);
    rib(dressed, [WALL, SPRING, z], [ROW, SPRING, z + BAY], 52, 2.2, 0.75);
    rib(dressed, [ROW, SPRING, z], [WALL, SPRING, z + BAY], 52, 2.2, 0.75);
    rib(dressed, [WALL, SPRING, z], [ROW, SPRING, z], 52, 3.2, 0.9);
    sphere(gold, (WALL + ROW) / 2, SPRING + 51, z + BAY / 2, 3.5);
    crown((WALL + ROW) / 2, SPRING + 45, z + BAY / 2, 5, 8);
}
pop();

// ---------------------------------------------------------------- high vault
for i in -1..BAYS + 1 {
    let z = FIRST + i * BAY;
    let l = ROW + 7; let r = W - ROW - 7;
    vault(ashlar, l, HIGH, z, r - l, BAY, 76, 5, 0.85);
    rib(dressed, [l, HIGH, z], [r, HIGH, z + BAY], 74, 2.6, 0.7);
    rib(dressed, [r, HIGH, z], [l, HIGH, z + BAY], 74, 2.6, 0.7);
    rib(dressed, [l, HIGH, z], [r, HIGH, z], 74, 4, 0.85);
    push(); move(MID, HIGH + 72, z + BAY / 2);
    crown(0, -8, 0, 7, 12); sphere(gold, 0, -3, 0, 4);
    pop();
}
line(dressed, MID, HIGH + 74, 12, MID, HIGH + 74, END, 2);

// ---------------------------------------------------------------- the end wall
push(); move(MID, 0, END);
for w in [[0, 26, 112], [-36, 20, 98], [36, 20, 98]] {
    arch(air, w[0], 40, -1, w[1], w[2], 16);
    window(w[0], 40, 2, w[1], w[2], glass);
}
disc(air, 0, 212, -1, 27, 16);                    // the rose
disc(glass, 0, 212, 9, 27, 1);
ring(dressed, 0, 212, -3, 36, 27, 8, 24);
ring(trim, 0, 212, -5, 41, 37, 6, 32);
push(); move(0, 212, 0); radial(12, "z", 0, 0);
box(trim, -0.8, 7, 5, 1.6, 20, 4);
ring(trim, 0, 20, 5, 5.5, 4, 4);
disc(blue, 0, 20, 8, 2.2, 1);
sphere(trim, 0, 39, -4, 3);
pop();
ring(trim, 0, 212, 4, 8, 6, 5); disc(red, 0, 212, 8, 4, 1);
for x in [-24, 0, 24] {
    arch(air, x, 268, -1, if x == 0 { 18 } else { 8 }, 14, 16);
    arch(glass, x, 268, 8, if x == 0 { 18 } else { 8 }, 14, 1);
    arch(dressed, x, 268, -2, if x == 0 { 18 } else { 8 }, 14, 6, #{ frame: 2.5, stone: 5 });
}
box(dressed, -60, 162, -5, 120, 4, 6);
box(gold, -60, 166, -4, 120, 1, 4);
pop();

// ---------------------------------------------------------------- altar
for i in 0..5 { box(blocks(marble, 18, 2, 18), 122 - i, i * 2, 498 + i * 6, 116 + 2 * i, 3, END - 498 - i * 6); }
box(bloom, 170, 1, 497, 20, 1, 5);
push(); move(MID, 11, 544);
box(dressed, -26, 0, -8, 52, 12, 16);
box(marble, -28, 12, -10, 56, 2, 20);
for i in 0..7 { candle(-25 + i * 8, 14, -8, 5 + i % 3 * 2); }
push(); mirror("x", 0);
for i in 0..4 {                                   // the carved tower behind it
    lathe(fine, 9 - i, 12 + i * 22, 6, [[7 - i, 0], [5 - i, 4], [5 - i, 16], [8 - i, 20], [8 - i, 22]], #{ flutes: 6, depth: 1 });
    tube(gold, [[14 - i, 14 + i * 22, 2], [20 - i * 2, 22 + i * 22, 1], [13 - i, 28 + i * 22, 0], [17 - i * 2, 34 + i * 22, 2]], 0.9);
    line(trim, 14 - i, 14 + i * 22, 6, 18 - i * 2, 36 + i * 22, 6, 2, 0.8);
}
tube(gold, [[2, 100, 6], [14, 104, 6], [17, 116, 6], [9, 126, 6]], 1.2);
pop();
box(ashlar, -6, 12, 4, 12, 88, 6);
scale(2, 2, 2); saint(0, 44, 1, stone, true);
pop();

// ---------------------------------------------------------------- the hanging ring
push(); move(MID, 226, 330);
rotate("x", 90);
ring(dressed, 0, 0, -3, 40, 34, 6, 24);
radial(12, "z", 0, 0); sphere(gold, 0, 40, 0, 3);
pop();
push(); move(MID, 0, 330); radial(12, "y", 0, 0);
box(wax, 36, 229, -1, 2, 5, 2); box(flame, 36.5, 234, -0.5, 1, 3, 1);
pop();
push(); move(MID, 0, 330); radial(4, "y", 45, 0);
for i in 0..19 { sphere(iron, 37 - i * 1.9, 230 + i * 3.8, 0, 1.2); }
pop();

// ---------------------------------------------------------------- pews, people, lights
push(); mirror("x", MID);
for i in 0..20 { pew(MID - 58, 150 + i * 16, 38); }
for i in 0..BAYS { lantern(66, 130, FIRST + BAY / 2 + i * BAY, 214); }
pop();
for i in 0..20 { for k in 0..8 {
    if rand(0, 1) < 0.62 {
        let x = if k < 4 { MID - 53 + k * 9 } else { MID + 25 + (k - 4) * 9 };
        monk(x + rand(-1, 1), 153 + i * 16, true);
    }
} }
for p in [[180, 96], [150, 66], [88, 84], [74, 96], [62, 150], [290, 90], [300, 104], [276, 150], [310, 170],
          [52, 230], [60, 236], [304, 260], [176, 470], [188, 474], [60, 330], [296, 350], [180, 190]] { monk(p[0], p[1], false); }

candle_table(222, 104); candle_table(38, 176); candle_table(300, 208);
for p in [[140, 106], [84, 130], [276, 128], [92, 210], [268, 216], [84, 290], [276, 296], [140, 490], [220, 490]] { candle_stand(p[0], p[1]); }
push(); mirror("x", MID);
for i in 0..BAYS {
    let z = FIRST + i * BAY;
    flowers(ROW - 22, z + 14, 9); flowers(ROW - 20, z - 12, 7);
    flowers(WALL + 20, z + 22, 8);
}
// Holy water by the first pillars.
lathe(marble, ROW + 24, 1, FIRST + BAY - 14, [[5, 0], [2, 3], [2, 11], [8, 15], [9, 18]], #{ sides: 12 });
lathe(teal, ROW + 24, 18, FIRST + BAY - 14, [[7, 0], [7, 1]]);
pop();

view("nave",   180, 58, 15,  180, 150, 500);
view("aisle",  66, 44, 30,   80, 90, 420);
view("altar",  180, 60, 400, 180, 150, 566);
view("vault",  180, 40, 210, 180, 290, 440);
view("detail", 160, 118, 92, 114, 130, 140);

// The sky is not seen from inside; its horizon colour is the haze in the air.
light(#{ elevation: -30, sun: 0, horizon: "#d8d2c4", zenith: "#101218", sky: 0.62, fog: 0.016, exposure: 0.78, bloom: 0.07 });
