// The end of the motorway: an iron wall, 10 m wide, 4.5 m high and 40 cm thick, on a concrete block
// that stands on the bed of the river. Its face looks to high z. The road's surface is at y = 196.
import "road" as r;
model(400, 376, 120);
r::road_materials();
material("iron",  "#5a5552", #{ vary: 0.1, shades: 4, tint: "#6e4a36", gloss: 0.25, grain: 0.14, base: "metal" });
material("seam",  "#2a2725", #{ shades: 1, vary: 0.02, base: "metal" });
material("rivet", "#85807a", #{ shades: 1, vary: 0.02, gloss: 0.5, base: "metal" });
material("yellow", "#f2b705", #{ shades: 1, vary: 0.02, emissive: 0.4, base: "metal" });
material("dark",  "#141414", #{ shades: 1, vary: 0.02, base: "metal" });
material("red",   "#ff2a1a", #{ shades: 1, vary: 0.02, emissive: 6, base: "metal" });
box(deck, 0, 0, 0, 400, 196, 120); box(edge, 0, 192, 0, 400, 4, 120);
box(blocks(iron, 80, 60, 40, #{ joint: seam }), 0, 196, 78, 400, 180, 16);
box(iron, 0, 368, 74, 400, 8, 24);
for x in 0..6 { for y in 0..12 { for s in [4, -4] { let px = x * 80 + s; if px > 2 && px < 398 { box(rivet, px - 1.5, 202 + y * 15, 93.5, 3, 3, 1.5); } } } }
for x in 0..5 { prism(iron, [[40 + x * 80, 196], [52 + x * 80, 196], [52 + x * 80, 364], [40 + x * 80, 364]], 58, 20); }
push(); mode("paint");
for i in -2..22 { for h in 0..28 { box(if i % 2 == 0 { yellow } else { dark }, i * 20 + h, 214 + h, 92, 20, 1, 3); } }
pop();
for x in [30, 370] { box(red, x - 5, 354, 94, 10, 6, 2); }
view("drive", 200, 240, 520, 200, 270, 90);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.3, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
