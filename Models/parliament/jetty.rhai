// Wooden landing stage, 3 x 6 m, 35 cm above the water (y = 80 here); steps up to the quay and
// down into the water. z = 260 touches the quay wall.
import "parts" as p;
model(130, 190, 260);
p::materials();
material("plank", "#6e5238", #{ vary: 0.14, shades: 5, tint: "#5a4430", grain: 0.12, base: "wood" });
material("post",  "#49372a", #{ vary: 0.12, shades: 3, grain: 0.12, base: "wood" });
material("rope",  "#b8a47c", #{ vary: 0.1, shades: 2, base: "wood" });
for z in [46, 110, 174, 238] { for x in [8, 121] { cylinder(post, x, 0, z, 5, 108); cone(post, x, 108, z, 5, 2, 4); } box(post, 4, 72, z - 4, 122, 8, 8); }
for i in 0..22 { box(plank, 2, 80, 40 + i * 10, 126, 5, 9); }
for i in 0..5 { box(plank, 14, 85 + i * 6, 208 + i * 10.5, 102, 6, 52 - i * 10.5); }
for i in 0..8 { box(plank, 24, 74 - i * 6, 34 - i * 5, 82, 5, 9); }
box(post, 22, 20, 0, 5, 58, 40); box(post, 103, 20, 0, 5, 58, 40);
for x in [8, 121] { tube(rope, [[x, 100, 46], [x, 90, 78], [x, 100, 110], [x, 90, 142], [x, 100, 174]], 1.3); }
cylinder(iron, 8, 108, 46, 1.2, 40); ellipsoid(lamp, 8, 152, 46, 4, 6, 4); cone(iron, 8, 157, 46, 5, 0.5, 5);
view("front", -120, 200, -120, 65, 80, 130);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.3, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
