// 20 m of motorway: asphalt on a deck with two girders, concrete barriers along both edges.
// The road's surface is at y = 36.
import "road" as r;
model(400, 72, 800);
r::road_materials();
box(deck, 0, 22, 0, 400, 12, 800); box(edge, 0, 22, 0, 6, 12, 800); box(edge, 394, 22, 0, 6, 12, 800);
for x in [80, 280] { box(deck, x, 0, 0, 40, 22, 800); }
box(asphalt, 18, 34, 0, 364, 2, 800);
for x in [34, 361] { box(paint, x, 35, 0, 5, 1, 800); }
for i in 0..4 { box(paint, 198, 35, 50 + i * 200, 4, 1, 100); }
prism(edge, [[0, 34], [22, 34], [20, 40], [13, 46], [11, 63], [5, 63], [3, 46], [0, 40]], 0, 800);
prism(edge, [[400, 34], [378, 34], [380, 40], [387, 46], [389, 63], [395, 63], [397, 46], [400, 40]], 0, 800);
for i in 0..4 { for x in [11, 387] { box(cat, x, 56, 100 + i * 200, 2, 3, 3); } }
view("drive", 200, 100, -60, 200, 40, 400);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.3, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
