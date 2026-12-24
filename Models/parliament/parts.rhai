// Pieces of the Parliament (Budapest) shared by its models. Seen from the river (low z).
// Voxels: 40 = 1 m. A bay is 64 wide.

fn materials() {
    material("stone",  "#cbbfa6", #{ vary: 0.07, shades: 5, tint: "#b9a98a", grain: 0.06 });
    material("trim",   "#ddcfae", #{ vary: 0.05, shades: 3, grain: 0.05, emissive: 0.07 });
    material("joint",  "#8f8570", #{});
    // Stone in the light of the lamps at its foot.
        material("lit1",   "#ffb556", #{ vary: 0.05, shades: 3, emissive: 0.85 });
    material("lit2",   "#f7b766", #{ vary: 0.07, shades: 3, emissive: 0.50 });
    material("lit3",   "#ecb874", #{ vary: 0.07, shades: 3, emissive: 0.32 });
    material("lit4",   "#e0b783", #{ vary: 0.07, shades: 3, emissive: 0.20 });
    material("lit5",   "#d4b592", #{ vary: 0.07, shades: 3, emissive: 0.11 });
    name("lights2", blocks(lit2, 26, 11, 26)); name("lights3", blocks(lit3, 26, 11, 26));
    name("lights4", blocks(lit4, 26, 11, 26)); name("lights5", blocks(lit5, 26, 11, 26));
    material("glow",   "#ffb648", #{ emissive: 2.6 });
    material("lamp",   "#ffd992", #{ emissive: 8 });
    material("pane",   "#ffc261", #{ vary: 0.2, shades: 3, emissive: 1.3, gloss: 0.4 });
    material("dark",   "#1c2430", #{ vary: 0.2, shades: 3, gloss: 0.6 });
    material("frame",  "#4a3a2c", #{ base: "wood" });
    material("roof",   "#6b4634", #{ vary: 0.1, shades: 4, tint: "#59382c", grain: 0.08, base: "brick" });
    material("ridge",  "#3b2a24", #{ vary: 0.1, shades: 2, base: "metal" });
    material("copper", "#7a4a38", #{ vary: 0.08, shades: 4, tint: "#5e382e", gloss: 0.25, grain: 0.05, base: "metal" });
    material("coplit", "#a05c3c", #{ vary: 0.08, shades: 3, emissive: 0.22, gloss: 0.25, base: "metal" });
    material("coplit2", "#8c523a", #{ vary: 0.08, shades: 3, emissive: 0.12, gloss: 0.25, base: "metal" });
    material("coplit3", "#804c38", #{ vary: 0.08, shades: 3, emissive: 0.05, gloss: 0.25, base: "metal" });
    material("gold",   "#e0a63a", #{ gloss: 0.6, emissive: 0.15, base: "metal" });
    material("slab",   "#a59a85", #{ vary: 0.06, shades: 3, grain: 0.06, base: "concrete" });
    material("iron",   "#20262a", #{ gloss: 0.3, base: "metal" });
    material("red",    "#c8202c", #{ emissive: 0.1, base: "wood" });
    material("white",  "#f0eee8", #{ emissive: 0.1, base: "wood" });
    material("green",  "#2c7a44", #{ emissive: 0.1, base: "wood" });
    name("wall", blocks(stone, 26, 11, 26, #{ joint: joint, offset: 0.5 }));
}

// Slender stone pinnacle with a crocketed spire.
fn pinnacle(x, y, z, r, h) {
    box(trim, x - r, y, z - r, 2 * r, h * 0.4, 2 * r);
    box(trim, x - r - 1, y + h * 0.4 - 1, z - r - 1, 2 * r + 2, 2, 2 * r + 2);
    cone(trim, x, y + h * 0.4, z, r + 0.5, 0.6, h * 0.6);
}

// Roof with its ridge along x, a shell t thick, gable ends closed.
fn saddle(p, x, y, z, w, d, h, t) {
    for i in 0..h {
        let s = i * d * 0.5 / h;
        box(p, x, y + i, z + s, w, 1, t); box(p, x, y + i, z + d - s - t, w, 1, t);
        box(stone, x, y + i, z + s + t, 8, 1, d - 2 * s - 2 * t); box(stone, x + w - 8, y + i, z + s + t, 8, 1, d - 2 * s - 2 * t);
    }
    box(ridge, x, y + h - 2, z + d / 2 - 2, w, 4, 4);
}

// Steep hipped roof, a shell t thick, flat on top.
fn hip(p, x, y, z, w, d, h, inset, t) {
    for i in 0..h {
        let s = i * inset / h.to_float();
        let a = w - 2 * s; let b = d - 2 * s;
        box(p, x + s, y + i, z + s, a, 1, t); box(p, x + s, y + i, z + d - s - t, a, 1, t);
        box(p, x + s, y + i, z + s, t, 1, b); box(p, x + w - s - t, y + i, z + s, t, 1, b);
    }
    box(ridge, x + inset - 1, y + h - 2, z + inset - 1, w - 2 * inset + 2, 4, d - 2 * inset + 2);
}

// Pointed window with a frame, panes and a mullion. z = face of the wall.
fn lancet(x, y, z, w, spring, lit) {
    arch(trim, x, y - 2, z - 2, w + 8, spring + 2, 3, #{ point: 0.85, frame: 4 });
    arch(air, x, y, z - 2, w, spring, 9, #{ point: 0.85 });
    arch(if lit { pane } else { dark }, x, y, z + 6, w, spring, 3, #{ point: 0.85 });
    box(frame, x - 0.5, y, z + 5, 1, spring + w * 0.6, 1);
    for i in range(12, spring, 14) { box(frame, x - w / 2, y + i, z + 5, w, 1, 1); }
    box(trim, x - w / 2 - 5, y - 5, z - 4, w + 10, 3, 5);
}

fn small_window(x, y, z, w, h, lit) {
    box(trim, x - w / 2 - 2, y - 2, z - 1, w + 4, h + 4, 2);
    box(air, x - w / 2, y, z - 1, w, h, 8);
    box(if lit { pane } else { dark }, x - w / 2, y, z + 6, w, h, 3);
    box(frame, x - 0.5, y, z + 5, 1, h, 1); box(frame, x - w / 2, y + h * 0.6, z + 5, w, 1, 1);
}

// Light from lamps on the ground: pools on the wall, fading upwards. Paints what is there already.
fn floodlight(x, z, w, h) {
    push(); mode("paint");
    box(lights5, x, 0, z, w, h, 14);
    box(lights4, x, 0, z, w, min(h, 256), 14);
    box(lights3, x, 0, z, w, min(h, 197), 14);
    box(lights2, x, 0, z, w, min(h, 101), 14);
    pop();
}

// The arcade of the ground floor: a glowing gallery behind round arches. x = left end of the bay.
fn arcade(x, z) {
    arch(trim, x + 32, 0, z - 2, 54, 58, 4, #{ frame: 5, point: 0.5 });
    arch(air, x + 32, 0, z - 2, 44, 58, 22, #{ point: 0.5 });
    push(); mode("paint"); arch(lit1, x + 32, 0, z - 2, 58, 58, 20, #{ frame: 7, point: 0.5 }); pop();
    // the soffit and the back wall shine, a lantern hangs in between
    cylinder(iron, x + 32, 74, z + 34, 0.7, 20);
    ellipsoid(lamp, x + 32, 70, z + 34, 4, 6, 4);
    box(iron, x + 27, 76, z + 29, 10, 1.5, 10);
}
fn gallery(x, z, w, depth) {
    box(air, x, 0, z + 18, w, 96, depth - 18);
    box(lit1, x, 0, z + depth, w, 96, 1);
    box(slab, x, -4, z, w, 4, depth);
    push(); mode("paint"); box(lit2, x, 95, z + 16, w, 2, depth - 16); pop();
}

// A bay of a wing: arcade, tall gothic windows, small windows, cornice, pinnacle, dormer.
fn bay(x, z, n) {
    // half columns between the bays
    cylinder(trim, x, 0, z, 4, 262); box(trim, x - 6, 0, z - 5, 12, 10, 10);
    for y in [98, 196, 252] { box(trim, x - 6, y, z - 6, 12, 5, 10); }
}
fn bay_openings(x, z, n) {
    arcade(x, z);
    lancet(x + 19, 118, z, 15, 44, (n * 7) % 5 < 2); lancet(x + 45, 118, z, 15, 44, (n * 7 + 3) % 5 < 2);
    ring(trim, x + 32, 184, z - 1, 8, 5, 3, 0);
    small_window(x + 19, 214, z, 12, 24, (n * 5) % 7 < 2); small_window(x + 45, 214, z, 12, 24, (n * 5 + 4) % 7 < 2);
}
fn bands(x, z, w) {
    for y in [[102, 5, 5], [198, 4, 4], [258, 4, 4]] {
        box(trim, x, y[0], z - y[1], w, 4, y[2] + 2); box(trim, x, y[0] + 4, z - y[1] + 2, w, 3, y[2]);
    }
    push(); move(x, 250, z - 3); repeat((w / 8).to_int(), 8, 0, 0); box(trim, 1, 0, 0, 4, 8, 4); pop(); // corbels
    // parapet
    box(trim, x, 265, z - 3, w, 2, 6);
    push(); move(x, 267, z - 1); repeat((w / 8).to_int(), 8, 0, 0); box(trim, 1, 0, 0, 3, 9, 3); pop();
    box(trim, x, 276, z - 2, w, 3, 5);
}
fn dormer(x, y, z) {
    for i in 0..34 { let s = i * 16.0 / 34.0; box(roof, x - 16 + s, y + i, z, 32 - 2 * s, 1, 40); }
    prism(trim, [[x - 17, y], [x + 17, y], [x, y + 36]], z - 2, 3);
    prism(roof, [[x - 13, y], [x + 13, y], [x, y + 28]], z - 3, 3);
    arch(dark, x, y + 3, z - 4, 8, 8, 2, #{ point: 0.9 });
    box(gold, x - 0.7, y + 35, z - 1, 1.5, 7, 1.5);
}

// Octagonal corner turret with a dark spire.
fn turret(x, z, r, h, spire) {
    lathe(trim, x, 0, z, [[r + 2, 0], [r + 2, 14], [r, 16], [r, h - 12], [r + 3, h - 6], [r + 3, h]], #{ sides: 8, wall: 6 });
    for y in [100, 198, 258] { lathe(trim, x, y, z, [[r + 2, 0], [r + 2, 5]], #{ sides: 8 }); }
    lathe(ridge, x, h, z, [[r + 2, 0], [r - 1, spire * 0.12], [r * 0.45, spire * 0.55], [0.8, spire]], #{ sides: 8 });
    push(); radial(8, "y", x, z); pinnacle(x + r + 1, h, z, 1.5, 16); pop();
    sphere(gold, x, h + spire, z, 2); box(gold, x - 0.5, h + spire, z - 0.5, 1, 12, 1);
}

// Block taller than the wing, 128 wide and d deep, with corner turrets, a steep roof and a flag.
fn block_mass(x, z, d, h) {
    box(wall, x, 0, z, 128, h, 16); box(wall, x, 0, z + d - 16, 128, h, 16);
    box(wall, x, 0, z, 16, h, d); box(wall, x + 112, 0, z, 16, h, d);
    for y in [96, 194, 252, h - 10] { box(slab, x + 8, y, z + 8, 112, 10, d - 16); }
    bands(x, z, 128);
    box(trim, x - 3, h - 6, z - 5, 134, 5, 8); box(trim, x - 1, h - 1, z - 3, 130, 3, 6);
}
fn block_details(x, z, d, h, n) {
    bay_openings(x, z, n); bay_openings(x + 64, z, n + 3);
    for i in 0..3 { lancet(x + 28 + i * 36, 282, z, 13, h - 324, i == 1); }
    hip(roof, x + 4, h, z + 4, 120, d - 8, 92, 38, 6);
    dormer(x + 38, h + 2, z + 8); dormer(x + 90, h + 2, z + 8);
    turret(x + 2, z + 2, 11, h + 18, 78); turret(x + 126, z + 2, 11, h + 18, 78);
    turret(x + 2, z + d - 4, 11, h + 18, 78); turret(x + 126, z + d - 4, 11, h + 18, 78);
    let top = h + 92;
    cylinder(trim, x + 64, top, z + d / 2, 1.2, 76); sphere(gold, x + 64, top + 77, z + d / 2, 2.2);
    for i in 0..30 { let s = (i * 0.35).sin() * 2.0;
        box(green, x + 65 + i, top + 52, z + d / 2 + s, 1, 7, 1.5); box(white, x + 65 + i, top + 59, z + d / 2 + s, 1, 7, 1.5);
        box(red, x + 65 + i, top + 66, z + d / 2 + s, 1, 7, 1.5); }
}
