// The river bank: quay wall, promenade (1 m above the water), lit wall of the terrace (2.5 m).
// Models are 400 wide; y = 0 is 1 m below the water, z = 0 the edge of the quay.
fn quay_materials() {
    material("quay",  "#5b564c", #{ vary: 0.1, shades: 5, tint: "#474a40", grain: 0.1 });
    material("seam",  "#2f2d28", #{});
    material("moss",  "#3c4630", #{ vary: 0.15, shades: 3, grain: 0.1 });
    material("cap",   "#8f8772", #{ vary: 0.06, shades: 3, grain: 0.06 });
    material("pave",  "#77705f", #{ vary: 0.08, shades: 4, grain: 0.08 });
    material("grass", "#37482a", #{ vary: 0.2, shades: 4, grain: 0.15, base: "dirt" });
    name("bank", blocks(quay, 34, 16, 24, #{ joint: seam, offset: 0.5 }));
    name("paving", blocks(pave, 24, 40, 24, #{ joint: seam, offset: 0.5 }));
    name("terrace1", blocks(lit2, 30, 12, 20, #{ joint: lit4, offset: 0.5 }));
    name("terrace2", blocks(lit3, 30, 12, 20, #{ joint: lit5, offset: 0.5 }));
}
fn bank_wall() {
    box(bank, 0, 0, 0, 400, 80, 30); box(cap, 0, 74, -0, 400, 6, 22); box(paving, 0, 74, 22, 400, 6, 138);
    push(); mode("paint"); chance(0.5); box(moss, 0, 0, 0, 400, 50, 2); chance(0.9); box(moss, 0, 0, 0, 400, 42, 2); chance(1.0); pop();
    // mooring rings
    for x in [100, 300] { ring(iron, x, 58, -0, 6, 4, 2, 0); }
}
fn terrace_wall(x, w) {
    box(terrace2, x, 80, 160, w, 54, 14); box(terrace1, x, 80, 160, w, 28, 14);
    box(trim, x, 134, 157, w, 6, 20);
    for i in 0..(w / 8).to_int() { box(trim, x + i * 8 + 2, 140, 164, 4, 18, 4); }
    box(trim, x, 158, 161, w, 5, 10);
}
fn street_lamp(x, z) {
    lathe(iron, x, 80, z, [[5, 0], [5, 6], [2.5, 12], [1.6, 20], [1.4, 104], [3, 108]], #{ sides: 8 });
    box(iron, x - 12, 180, z - 1, 24, 2, 2);
    for a in [-12, 12] { box(iron, x + a - 2, 180, z - 2, 4, 4, 4); ellipsoid(lamp, x + a, 188, z, 4, 6, 4); cone(iron, x + a, 193, z, 4, 0.5, 5); }
    box(iron, x - 2.5, 182, z - 2.5, 5, 11, 5); ellipsoid(lamp, x, 198, z, 4.5, 7, 4.5); cone(iron, x, 204, z, 4.5, 0.5, 6);
}
fn uplights(x, n) { for i in 0..n { box(iron, x + i * 50, 80, 152, 10, 3, 6); box(lamp, x + 1 + i * 50, 83, 153, 8, 1.5, 4); } }
