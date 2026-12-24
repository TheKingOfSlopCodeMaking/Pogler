import "parts" as p;
import "quay_parts" as q;
model(400, 230, 200);
p::materials(); q::quay_materials();
q::bank_wall(); q::terrace_wall(0, 400); q::uplights(20, 8);
box(paving, 0, 134, 174, 400, 6, 26); box(quay, 0, 80, 172, 400, 54, 28);
for x in [4, 200] { box(trim, x - 8, 80, 154, 16, 64, 24); box(trim, x - 10, 140, 152, 20, 24, 24); sphere(trim, x, 170, 164, 8); }
q::street_lamp(100, 34); q::street_lamp(300, 34);
// a bench
for x in [178, 218] { box(iron, x, 80, 126, 3, 18, 16); }
for i in 0..4 { box(frame, 170, 98, 126 + i * 4.5, 60, 2, 3.5); box(frame, 170, 102 + i * 5, 143, 60, 3.5, 2); }
view("front", 200, 150, -260, 200, 100, 100);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.16, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
