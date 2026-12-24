// A dark town house beside the Parliament.
model(360, 420, 200);
material("plaster", "#4a4650", #{ vary: 0.08, shades: 4, grain: 0.08 });
material("edge", "#615b62", #{ vary: 0.06, shades: 3 });
material("tiles", "#2e2529", #{ vary: 0.12, shades: 4, base: "brick" });
material("night", "#10151d", #{ gloss: 0.6 });
material("warm", "#ffbe6a", #{ vary: 0.2, shades: 3, emissive: 1.1 });
box(plaster, 0, 0, 0, 360, 300, 200); box(air, 12, 6, 12, 336, 290, 176);
for y in [78, 150, 222] { box(edge, 8, y, 8, 344, 8, 184); box(edge, -1, y, -1, 362, 5, 3); }
box(edge, 0, 294, 0, 360, 8, 200);
for f in 0..4 { for i in 0..9 { let x = 20 + i * 38; let y = 20 + f * 72;
    box(edge, x - 2, y - 3, 0, 24, 46, 2); box(if (i * 7 + f * 5) % 9 < 2 { warm } else { night }, x, y, 0, 20, 40, 4); box(edge, x + 9, y, 0, 2, 40, 2); } }
for i in 0..60 { box(tiles, 0, 302 + i, i * 1.5, 360, 1, 8); box(tiles, 0, 302 + i, 192 - i * 1.5, 360, 1, 8); box(plaster, 0, 302 + i, i * 1.5, 8, 1, 200 - i * 3); box(plaster, 352, 302 + i, i * 1.5, 8, 1, 200 - i * 3); }
for x in [60, 250] { box(plaster, x, 330, 90, 22, 60, 22); box(edge, x - 2, 388, 88, 26, 4, 26); }
view("front", 180, 200, -400, 180, 180, 100);
