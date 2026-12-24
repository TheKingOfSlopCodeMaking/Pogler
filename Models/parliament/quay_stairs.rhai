import "parts" as p;
import "quay_parts" as q;
model(400, 230, 200);
p::materials(); q::quay_materials();
q::bank_wall(); q::terrace_wall(0, 90); q::terrace_wall(310, 90); q::uplights(10, 2); q::uplights(330, 2);
box(paving, 0, 134, 174, 400, 6, 26); box(quay, 0, 80, 172, 400, 54, 28);
for i in 0..10 { box(cap, 100, 80 + i * 6, 70 + i * 10, 200, 6, 130 - i * 10); }
for x in [90, 294] {
    for i in 0..10 { box(terrace2, x, 80, 66 + i * 10, 16, 14 + i * 6, 134 - i * 10); box(trim, x - 1, 92 + i * 6, 66 + i * 10, 18, 4, 11); }
    box(trim, x - 4, 80, 52, 24, 40, 24); box(trim, x - 6, 118, 50, 28, 5, 28);
    // stone lions, roughly
    ellipsoid(trim, x + 8, 130, 68, 7, 7, 12); ellipsoid(trim, x + 8, 139, 56, 6, 8, 7); box(trim, x + 3, 123, 46, 3, 5, 12); box(trim, x + 10, 123, 46, 3, 5, 12);
}
q::street_lamp(40, 34); q::street_lamp(360, 34);
view("front", 200, 150, -260, 200, 100, 100);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.16, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
