// A sign across the motorway. It is read from high z, driving towards low z.
import "road" as r;
model(400, 250, 30);
r::road_materials();
material("sign", "#0b5a34", #{ shades: 1, vary: 0.02, emissive: 0.35, grain: 0.02, base: "sheetsteel" });
material("white", "#f4f6f2", #{ shades: 1, vary: 0.02, emissive: 1.3, base: "sheetsteel" });
material("warn", "#ff3b22", #{ shades: 1, vary: 0.02, emissive: 3, base: "sheetsteel" });
for x in [0, 388] { box(mast, x, 0, 8, 12, 240, 12); }
for y in [160, 232] { box(mast, 0, y, 10, 400, 6, 8); }
for i in 0..19 { line(mast, 10 + i * 20, 163, 14, 20 + i * 20, 234, 14, 1.6); line(mast, 20 + i * 20, 234, 14, 30 + i * 20, 163, 14, 1.6); }
box(sign, 60, 150, 18, 280, 92, 4); box(white, 64, 154, 21.5, 272, 2, 1); box(white, 64, 236, 21.5, 272, 2, 1); box(white, 64, 154, 21.5, 2, 84, 1); box(white, 334, 154, 21.5, 2, 84, 1);
push(); move(200, 0, 22); rotate("y", 180); text(white, "IRON WALL", -106, 199, -1, 4, 2); text(warn, "150 M", -58, 162, -1, 4, 2); pop();
view("drive", 200, 80, 420, 200, 150, 0);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.3, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
