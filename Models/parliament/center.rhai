// The middle of the Parliament: loggia, two towers and the round hall that carries the dome
// (dome.rhai stands on it at y = 340). 18 x 17.5 x 9.5 m.
import "parts" as p;
model(720, 700, 380);
p::materials();

let F = 26; let D = 330; let M = 360; let Z = 195;  // wall, depth, middle in x and z

// ---- masses
box(wall, 0, 0, F, 720, 262, 16); box(wall, 0, 0, F + D - 16, 720, 262, 16);
box(wall, 0, 0, F, 12, 262, D); box(wall, 708, 0, F, 12, 262, D);
for y in [96, 194, 252] { box(slab, 0, y, F + 8, 720, 10, D - 16); }
box(wall, 0, 0, F + 79, 720, 96, 12);
p::gallery(12, F, 130, 78); p::gallery(578, F, 130, 78);
p::bands(0, F, 144); p::bands(576, F, 144);
for x in [16, 80, 640, 704] { p::bay(x, F, 0); }

// the middle block with the loggia, 304 wide
box(air, 208, 0, 0, 304, 330, F + 60);
box(wall, 208, 0, 12, 304, 336, 16); box(wall, 208, 0, 12, 14, 336, 120); box(wall, 498, 0, 12, 14, 336, 120);
box(wall, 208, 0, F + 100, 304, 336, 12);
box(wall, 208, 262, F + D - 60, 304, 74, 12);
for y in [70, 150, 262, 326] { box(slab, 216, y, 20, 288, 10, 120); }
box(slab, 216, 326, 130, 288, 10, 200);

// ---- the round hall below the dome
cylinder(wall, M, 0, Z, 140, 340); cylinder(air, M, 0, Z, 124, 340);
cylinder(slab, M, 0, Z, 124, 1);
push(); radial(8, "y", M, Z);
 arch(air, M, 0, Z - 145, 44, 80, 26); lathe(trim, M + 112, 0, Z, [[7, 0], [7, 8], [5, 10], [5, 180], [8, 190], [8, 196]], #{ flutes: 8, depth: 0.8 }); 
box(lamp, M + 100, 120, Z - 2, 4, 8, 4); box(iron, M + 104, 118, Z - 1, 6, 2, 2);
arch(trim, M, 110, Z - 128, 40, 60, 4, #{ frame: 5 }); arch(pane, M, 112, Z - 126, 30, 58, 3);
pop();
lathe(lit3, M, 196, Z, [[124, 0], [124, 8]], #{ wall: 6 });
cylinder(air, M, 190, Z, 116, 20);
for r in [[60, red], [44, gold], [41, red]] { cylinder(r[1], M, 0, Z, r[0], 1.5); }
push(); radial(16, "y", M, Z); box(gold, M + 62, 0, Z - 1, 50, 1.5, 2); pop();

// ---- light, then openings
p::floodlight(0, F - 12, 140, 262); p::floodlight(580, F - 12, 140, 262); p::floodlight(204, 0, 312, 336);
p::bay_openings(16, F, 1); p::bay_openings(80, F, 2); p::bay_openings(576, F, 4); p::bay_openings(640, F, 0);

for i in 0..7 {
    let x = 234 + i * 42;
    // ground floor: doors into a lit hall; then two rows of small windows
    arch(trim, x, 0, 9, 36, 38, 4, #{ frame: 4, point: 0.5 }); arch(air, x, 0, 8, 28, 38, 22, #{ point: 0.5 });
    p::small_window(x - 9, 84, 12, 11, 22, i % 3 == 1); p::small_window(x + 9, 84, 12, 11, 22, i % 3 == 0);
    p::small_window(x - 9, 118, 12, 11, 22, i % 4 == 2); p::small_window(x + 9, 118, 12, 11, 22, i % 2 == 0);
    // loggia: big round arches, golden inside
    arch(trim, x, 162, 9, 42, 44, 5, #{ frame: 5, point: 0.5 });
    arch(air, x, 162, 8, 32, 44, 22, #{ point: 0.5 });
    push(); mode("paint"); arch(lit1, x, 160, 9, 44, 46, 20, #{ frame: 6, point: 0.5 }); pop();
    push(); move(x - 16, 162, 13); repeat(6, 6, 0, 0); box(trim, 0, 0, 0, 2.5, 11, 3); pop();
    box(trim, x - 18, 173, 11, 36, 3, 6);
    p::lancet(x, 278, 12, 14, 24, i % 2 == 0);
}
for i in 0..8 { let x = 213 + i * 42;
    cylinder(trim, x, 0, 11, 3.5, 336); box(trim, x - 5, 0, 6, 10, 8, 8); box(trim, x - 5, 150, 5, 10, 6, 8);
    p::pinnacle(x, 336, 13, 4, 56);
    box(iron, x - 4, 0, 0, 8, 3, 5); box(lamp, x - 3, 3, 1, 6, 1.5, 3); }
// inside the loggia and the entrance hall
box(air, 222, 160, 28, 276, 102, 26); box(lit1, 222, 160, 54, 276, 96, 1); box(slab, 222, 150, 28, 276, 10, 28);
box(air, 222, 0, 28, 276, 70, 26); box(lit1, 222, 0, 54, 276, 70, 2);
arch(trim, M, 0, 51, 66, 32, 4, #{ frame: 6 }); arch(air, M, 0, 50, 54, 32, 26);
for i in 0..7 { let x = 234 + i * 42; ellipsoid(lamp, x, 236, 40, 5, 7, 5); cylinder(iron, x, 242, 40, 0.7, 20);
    ellipsoid(lamp, x, 58, 40, 3, 4, 3); cylinder(iron, x, 61, 40, 0.7, 9); }
for y in [[146, 5], [262, 5], [328, 6]] { box(trim, 206, y[0], 12 - y[1], 308, 5, y[1] + 2); }
push(); move(206, 320, 9); repeat(38, 8, 0, 0); box(trim, 1, 0, 0, 4, 8, 3); pop();
// gable with the coat of arms in the middle
prism(trim, [[M - 44, 334], [M + 44, 334], [M, 404]], 8, 8); prism(wall, [[M - 36, 338], [M + 36, 338], [M, 394]], 7, 3);
push(); mode("paint"); prism(lit4, [[M - 44, 334], [M + 44, 334], [M, 404]], 6, 6); pop();
disc(gold, M, 358, 6, 11, 2); box(red, M - 6, 351, 5, 12, 13, 2); for y in [353, 357, 361] { box(white, M - 6, y, 4, 6, 1.5, 2); }
box(white, M + 2.2, 353, 4, 1.4, 9, 2); box(white, M + 0.5, 358, 4, 5, 1.4, 2);
p::pinnacle(M, 400, 12, 3, 30);

// ---- roofs: a shell leaning on the drum
push();
for i in 0..96 { let s = i * 0.8;
    box(roof, 208, 336 + i, 20 + s, 304, 1, 7); box(roof, 208, 336 + i, F + D - 27 - s, 304, 1, 7);
    box(roof, 208, 336 + i, 20 + s, 7, 1, D - 20 - 2 * s); box(roof, 505, 336 + i, 20 + s, 7, 1, D - 20 - 2 * s); }
pop();
cylinder(wall, M, 336, Z, 140, 4); cylinder(air, M, 340, Z, 139, 100);
for i in 0..6 { if i != 2 && i != 3 { p::dormer(236 + i * 50, 346, 26); } }
for part in [0, 584] { p::saddle(roof, part, 262, F + 6, 136, D - 12, 96, 7);
    p::dormer(part + 36, 272, F + 12); p::dormer(part + 100, 272, F + 12);
    for i in 0..3 { p::pinnacle(part + 4 + i * 62, 279, F, 3, 34); } }

// ---- the two towers
for x in [176, 544] {
    let z = 44;
    box(wall, x - 32, 0, z - 34, 64, 440, 68); box(air, x - 20, 8, z - 22, 40, 420, 44);
    for y in [96, 194, 262, 340] { box(slab, x - 22, y, z - 24, 44, 8, 48); }
    push(); mode("paint");
    box(lights4, x - 34, 0, z - 36, 68, 440, 10); box(lights3, x - 34, 0, z - 36, 68, 300, 10); box(lights2, x - 34, 0, z - 36, 68, 101, 10);
    box(lights5, x - 34, 0, z - 36, 8, 440, 70); box(lights5, x + 26, 0, z - 36, 8, 440, 70); pop();
    for a in [[-32, -34], [32, -34], [-32, 34], [32, 34]] {
        lathe(trim, x + a[0], 0, z + a[1], [[7, 0], [7, 20], [5, 22], [5, 440]], #{ sides: 8 });
        p::pinnacle(x + a[0], 440, z + a[1], 5, 74); }
    for y in [102, 198, 258, 336, 434] { box(trim, x - 36, y, z - 39, 72, 5, 78); }
    for y in [116, 270] { p::lancet(x, y, z - 34, 16, 48, y == 270); }
    p::small_window(x, 214, z - 34, 16, 28, false); arch(air, x, 12, z - 35, 26, 50, 8, #{ point: 0.8 }); arch(pane, x, 12, z - 28, 26, 50, 2, #{ point: 0.8 });
    for y in [350] { for o in [-14, 14] { p::lancet(x + o, y, z - 34, 14, 54, true); } }
    // octagon, gallery, spire
    lathe(trim, x, 440, z, [[27, 0], [25, 6], [25, 84], [30, 90], [30, 95]], #{ sides: 8, wall: 6 });
    push(); mode("paint"); lathe(lit5, x, 440, z, [[27, 0], [25, 6], [25, 84], [30, 90]], #{ sides: 8, wall: 4 }); pop();
    push(); radial(4, "y", x, z); arch(air, x, 452, z - 27, 12, 48, 12, #{ point: 0.9 }); arch(pane, x, 452, z - 20, 12, 48, 2, #{ point: 0.9 }); pop();
    push(); radial(8, "y", x, z); p::pinnacle(x + 28, 535, z, 2.5, 46); pop();
    lathe(trim, x, 535, z, [[24, 0], [15, 40], [8, 90], [1, 146]], #{ sides: 8, wall: 6 });
    push(); radial(8, "y", x, z); for i in 0..11 { sphere(trim, x + 23 - i * 2.1, 540 + i * 13, z, 1.8); } pop();
    sphere(gold, x, 682, z, 3); box(gold, x - 0.7, 682, z - 0.7, 1.5, 16, 1.5); box(gold, x - 3, 690, z - 0.7, 7, 1.5, 1.5);
}
view("front", 360, 260, -620, 360, 300, 100);
view("close", 260, 70, -190, 380, 190, 60);
view("hall", 360, 60, 290, 360, 110, 60);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.16, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
