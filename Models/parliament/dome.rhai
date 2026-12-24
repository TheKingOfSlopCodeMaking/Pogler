// The dome of the Parliament with its 16-sided drum and spire, 7.6 x 14.5 m. Stands on center.rhai.
import "parts" as p;
model(304, 590, 304);
p::materials();
let M = 152;
fn around(n) { push(); radial(n, "y", 152, 152); }

// lower gallery with arches
lathe(stone, M, 0, M, [[146, 0], [146, 6], [140, 8], [140, 46], [147, 52], [147, 58]], #{ sides: 16, wall: 12 });
lathe(slab, M, 50, M, [[140, 0], [140, 8]], #{ sides: 16, wall: 30 });
// drum
lathe(stone, M, 0, M, [[124, 0], [124, 168], [131, 176], [131, 184]], #{ sides: 16, wall: 12 });
push(); mode("paint");
lathe(lit4, M, 0, M, [[150, 0], [150, 60]], #{ sides: 16, wall: 24 });
lathe(lit3, M, 58, M, [[134, 0], [134, 50]], #{ sides: 16, wall: 16 });
lathe(lit4, M, 108, M, [[134, 0], [134, 40]], #{ sides: 16, wall: 16 });
lathe(lit5, M, 148, M, [[134, 0], [134, 40]], #{ sides: 16, wall: 16 });
pop();
around(16); rotate("y", 0);
    // one side each: small gallery window, tall gothic window under a gable
    arch(air, M, 10, M - 146, 26, 18, 20, #{ point: 0.6 }); arch(pane, M, 10, M - 134, 26, 18, 2, #{ point: 0.6 });
    arch(trim, M, 66, M - 127, 32, 64, 4, #{ point: 0.9, frame: 4 });
    arch(air, M, 68, M - 128, 23, 62, 12, #{ point: 0.9 });
    arch(pane, M, 68, M - 118, 23, 62, 3, #{ point: 0.9 });
    box(frame, M - 0.7, 68, M - 120, 1.5, 78, 2); box(frame, M - 11, 90, M - 120, 22, 1, 2); box(frame, M - 11, 112, M - 120, 22, 1, 2);
    prism(trim, [[M - 21, 166], [M + 21, 166], [M, 212]], M - 130, 6);
    disc(dark, M, 180, M - 131, 5, 2);
    box(gold, M - 0.7, 210, M - 128, 1.5, 9, 1.5);
pop();
// buttresses on the corners, with pinnacles
push(); radial(16, "y", M, M); rotate("y", 0);
pop();
for i in 0..16 {
    let a = (i + 0.5) * 6.2831853 / 16.0; let c = a.cos(); let s = a.sin();
    let x = M + c * 126; let z = M + s * 126; let X = M + c * 142; let Z = M + s * 142;
    cylinder(trim, x, 0, z, 6, 188); p::pinnacle(x, 186, z, 5, 58);
    cylinder(trim, X, 0, Z, 5, 58); p::pinnacle(X, 58, Z, 4, 48);
    line(trim, X, 70, Z, x, 118, z, 2.5);
}
// dome: copper shell with ribs
let profile = [[118, 0], [117, 14], [112, 40], [102, 70], [88, 98], [70, 124], [48, 146], [28, 162], [18, 170]];
lathe(copper, M, 182, M, profile, #{ sides: 16, wall: 7 });
push(); mode("paint");
lathe(coplit3, M, 182, M, [[121, 0], [119, 14], [114, 40], [104, 70], [90, 98]], #{ sides: 16, wall: 5 });
lathe(coplit2, M, 182, M, [[121, 0], [119, 14], [114, 40], [109, 54]], #{ sides: 16, wall: 5 });
lathe(coplit, M, 182, M, [[121, 0], [119, 14], [117, 24]], #{ sides: 16, wall: 5 });
pop();
for i in 0..16 {
    let a = (i + 0.5) * 6.2831853 / 16.0; let c = a.cos(); let s = a.sin();
    let pts = []; for q in profile { pts.push([M + c * (q[0] + 1), 182 + q[1], M + s * (q[0] + 1)]); }
    tube(ridge, pts, 2.6);
    let b = i * 6.2831853 / 16.0;
    for h in [[111, 34], [96, 72]] { sphere(gold, M + b.cos() * (h[0] - 1), 182 + h[1], M + b.sin() * (h[0] - 1), 3); }
}
lathe(trim, M, 180, M, [[122, 0], [122, 5]], #{ sides: 16, wall: 14 });
// lantern
lathe(trim, M, 350, M, [[24, 0], [24, 5], [18, 7], [18, 48], [23, 53], [23, 57]], #{ sides: 8, wall: 6 });
push(); radial(8, "y", M, M); arch(air, M, 360, M - 20, 8, 24, 8, #{ point: 0.8 }); arch(lamp, M, 360, M - 14, 8, 24, 2, #{ point: 0.8 });
    p::pinnacle(M + 21, 405, M, 2, 26); pop();
lathe(ridge, M, 406, M, [[19, 0], [12, 14], [7, 50], [3.5, 100], [1, 150]], #{ sides: 8 });
for y in [440, 480, 520] { lathe(gold, M, y, M, [[9 - (y - 440) * 0.06, 0], [9 - (y - 440) * 0.06, 2]], #{ sides: 8 }); }
sphere(gold, M, 556, M, 4); box(gold, M - 1, 556, M - 1, 2, 26, 2); box(gold, M - 5, 570, M - 1, 10, 2, 2);
view("front", 152, 280, -420, 152, 280, 152);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.16, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
