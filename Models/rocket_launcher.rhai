// Shoulder-fired rocket launcher, 1 m long, and its rocket. RocketLauncher.cpp knows the layout:
// two cells of 24 voxels side by side, both pointing to high z, their axis at x = 12 of the cell, y = 14.
// Cell 0: the launcher; it rests on the shoulder at z = 18, trigger grip at z = 27, front grip at z = 34,
// muzzle at z = 41. Cell 1: the rocket, its tail at z = 8. The glowing paints and the smoke are not
// built into anything: they are the colors of the rocket's fire.
model(48, 24, 48);
material("olive",  "#5b6440", #{ vary: 0.07, shades: 4, grain: 0.06, base: "metal" });
material("dark",   "#2b2e2a", #{ vary: 0.05, shades: 3, gloss: 0.3, base: "metal" });
material("steel",  "#80868a", #{ vary: 0.05, shades: 2, gloss: 0.6, base: "metal" });
material("wood",   "#8a5430", #{ vary: 0.12, shades: 4, grain: 0.12, base: "wood" });
material("strap",  "#3d3a2c", #{ shades: 1 });
material("yellow", "#d8ac2c", #{ shades: 1 });
material("red",    "#a8281f", #{ vary: 0.05, shades: 2, gloss: 0.3 });
material("lens",   "#6fd3e6", #{ shades: 1, gloss: 0.9 });
material("fire_white",  "#fff3c8", #{ vary: 0.0, shades: 1, emissive: 26.0 });
material("fire_yellow", "#ffc040", #{ vary: 0.0, shades: 1, emissive: 15.0 });
material("fire_orange", "#ff7a1c", #{ vary: 0.0, shades: 1, emissive: 8.0 });
material("fire_red",    "#d4320e", #{ vary: 0.0, shades: 1, emissive: 3.5 });
material("smoke_dark",  "#6b6661", #{ vary: 0.1, shades: 1 });
material("smoke_grey",  "#98938c", #{ vary: 0.1, shades: 1 });
material("smoke_light", "#c9c5bd", #{ vary: 0.08, shades: 1 });
material("spray",       "#dbe9ee", #{ vary: 0.04, shades: 1 });

// A rod along z.
fn rod(paint, x, y, z, r, length) { push(); move(x, y, z); rotate("x", 90); cylinder(paint, 0, 0, 0, r, length); pop(); }
fn taper(paint, x, y, z, r0, r1, length) { push(); move(x, y, z); rotate("x", 90); cone(paint, 0, 0, 0, r0, r1, length); pop(); }

// Cell 0: tube with a flared tail, wooden heat shield, bands.
let x = 12; let y = 14;
rod(olive, x, y, 5, 2.6, 36);
taper(dark, x, y, 0, 4.4, 2.6, 6);
rod(wood, x, y, 13, 3.3, 11);
for z in [12, 24] { rod(dark, x, y, z, 3.5, 1.2); }
rod(dark, x, y, 38.5, 3.3, 2.5);
rod(yellow, x, y, 36, 2.9, 1);
rod(air, x, y, 24, 1.6, 20); taper(air, x, y, 0, 3.4, 1.6, 5);
// grips and trigger
box(wood, x - 1, y - 9, 26, 2, 6, 3); box(dark, x - 1, y - 4, 25, 2, 2, 7);
box(steel, x - 0.5, y - 6, 29.5, 1, 2, 1); box(dark, x - 0.5, y - 7, 29, 1, 1, 3); box(dark, x - 0.5, y - 6, 31, 1, 3, 1);
box(wood, x - 1, y - 9, 33, 2, 6, 3); box(dark, x - 1, y - 4, 32.5, 2, 2, 4);
// sights: a scope on the left, iron ones on top
box(dark, x - 5, y + 1, 26, 2, 2, 2); rod(dark, x - 4.5, y + 3.5, 23, 1.6, 9); rod(lens, x - 4.5, y + 3.5, 32, 1.1, 1); rod(steel, x - 4.5, y + 3.5, 22, 1.1, 1);
box(steel, x - 0.5, y + 2, 36, 1, 4, 1); box(steel, x - 0.5, y + 2, 20, 1, 3, 1);
// sling
tube(strap, [[x + 3, y - 1, 10], [x + 3.4, y - 6, 16], [x + 3.4, y - 7, 24], [x + 3, y - 1, 37]], 0.6);

// Cell 1: rocket, 27 voxels: motor with fins, body, warhead.
x = 36;
taper(steel, x, y, 8, 1.9, 1.2, 2);
rod(olive, x, y, 10, 1.4, 14);
for a in 0..4 { push(); move(x, y, 0); rotate("z", 45 + a * 90); box(dark, -0.5, 1, 10, 1, 3, 4); pop(); }
rod(yellow, x, y, 18, 1.7, 1);
taper(olive, x, y, 22, 1.5, 3.5, 3); rod(olive, x, y, 25, 3.5, 3); rod(red, x, y, 28, 3.5, 1);
taper(olive, x, y, 29, 3.4, 1.2, 6); taper(steel, x, y, 34, 1.2, 0.6, 2);
view("side", -30, 26, 22, 22, 13, 22);
view("front", 60, 34, 84, 24, 13, 22);
light(#{ elevation: 35, azimuth: -140, sun: 2.6, sky: 0.9, exposure: 0.9, bloom: 0.05 });
