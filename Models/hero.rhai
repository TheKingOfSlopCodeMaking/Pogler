// The character, taken apart: every part stands in its own cell of 24 voxels, turned to high z, its
// joint at x = 12 of the cell, z = 12. HeroRig.cpp knows the heights of the joints. 1.75 m tall.
// Cells: head, torso, upper arm, forearm with hand, thigh, shin with boot, hammer.
model(168, 34, 24);
material("skin",  "#f0c3a4", #{ vary: 0.012, shades: 2 });
material("lips",  "#a5624f", #{});
material("beard", "#6b4a38", #{ vary: 0.12, shades: 3 });
material("eye",   "#f3f1ec", #{});
material("pupil", "#22262b", #{});
material("shirt", "#b03a32", #{ vary: 0.06, shades: 3, grain: 0.05 });
material("plaid", "#5e1c1b", #{ vary: 0.05, shades: 2 });
material("vest",  "#4d5a66", #{ vary: 0.05, shades: 3 });
material("jeans", "#43608f", #{ vary: 0.07, shades: 4, grain: 0.05 });
material("belt",  "#3a2618", #{});
material("brass", "#c79a3e", #{ gloss: 0.6 });
material("boot",  "#4b3020", #{ vary: 0.08, shades: 3 });
material("sole",  "#1d1b1a", #{});
material("glove", "#b58a4a", #{ vary: 0.06, shades: 3 });
material("handle", "#a8743e", #{ vary: 0.1, shades: 3, grain: 0.1, base: "wood" });
material("steel", "#8d949b", #{ vary: 0.05, shades: 3, gloss: 0.7, base: "metal" });
let checks = checker(shirt, plaid, 3, 3, 3);

// 0 head: neck joint at y = 2; bald, 9 wide, 11 deep
cylinder(skin, 12, 0, 12, 2.8, 5);
ellipsoid(skin, 12, 9.5, 12, 4.7, 5.8, 5.4); ellipsoid(skin, 12, 6, 13, 3.8, 3.4, 4.2);
push(); mode("paint"); ellipsoid(beard, 12, 4.8, 14, 4.6, 2.6, 4.2); box(beard, 9, 6.6, 15, 6, 1, 4); pop();
box(lips, 10.5, 5.6, 16.6, 3, 1, 1);
box(skin, 11.4, 7.6, 16.6, 1.6, 2.4, 2);
for s in [-1, 1] { box(eye, 12 + s * 2.2 - 0.9, 9, 16, 2, 1, 1.2); box(pupil, 12 + s * 2.0 - 0.5, 9, 16.3, 1, 1, 1.2); box(beard, 12 + s * 2.2 - 1, 10.4, 16, 2.2, 1, 1.4); box(skin, 12 + s * 4.7 - 0.8, 7.5, 11, 1.6, 3, 2.4); }

// 1 torso: hip joint at y = 4, neck at 28, shoulders at 24
let x = 36;
for y in 0..27 { let w = if y < 5 { 6.4 } else if y < 12 { 5.8 } else { 5.8 + (y - 12) * 0.13 }; let d = if y > 14 { 4.6 } else { 4.1 };
    ellipsoid(if y < 4 { jeans } else { checks }, x, y + 0.5, 12, w + 0.6, 0.6, d + 0.4); box(if y < 4 { jeans } else { checks }, x - w + 1.2, y, 12 - d + 0.6, 2 * w - 2.4, 1, 2 * d - 1.2); }
box(checks, x - 6, 24, 9, 12, 2.5, 6.5); cylinder(skin, x, 25, 12, 2.8, 4);
box(belt, x - 6.4, 4, 8, 12.8, 2, 8); box(belt, x - 5, 4, 7.4, 10, 2, 9.4); box(brass, x - 1.5, 4, 16, 3, 2, 1);
// vest, open in front
push(); mode("paint"); box(vest, x - 9, 6, 6, 18, 21, 7); box(vest, x - 9, 6, 12, 5.5, 21, 8); box(vest, x + 3.5, 6, 12, 5.5, 21, 8); pop();
box(vest, x + 3.6, 17, 16, 3, 4, 1); box(vest, x - 6.6, 17, 16, 3, 4, 1);

// 2 upper arm: shoulder joint at y = 14, elbow at 2
x = 60; for y in 1..15 { ellipsoid(checks, x, y + 0.5, 12, 2.7, 0.8, 2.9); } ellipsoid(checks, x, 14, 12, 2.9, 2.8, 3); ellipsoid(checks, x, 2, 12, 2.4, 2.2, 2.4);
// 3 forearm: elbow at y = 18, grip of the hand at 4
x = 84; for y in 6..18 { ellipsoid(if y > 13 { checks } else { skin }, x, y + 0.5, 12, 2.2 + (y - 6) * 0.03, 0.8, 2.3); } ellipsoid(checks, x, 18, 12, 2.4, 2.2, 2.4);
box(glove, x - 2.2, 1.6, 9.8, 4.4, 6, 4.6); box(glove, x - 2, 2.6, 14, 4, 2.6, 1.4);
// 4 thigh: hip at y = 20, knee at 3
x = 108; for y in 2..21 { let r = 2.9 + (y - 2) * 0.045; ellipsoid(jeans, x, y + 0.5, 12, r, 0.8, r + 0.3); } ellipsoid(jeans, x, 20, 12, 3.6, 2.6, 3.8); ellipsoid(jeans, x, 3, 12, 2.8, 2.6, 3);
// 5 shin: knee at y = 18, sole at 0
x = 132; for y in 5..19 { let r = 2.4 + (y - 5) * 0.04; ellipsoid(jeans, x, y + 0.5, 12, r, 0.8, r + 0.2); } ellipsoid(jeans, x, 18, 12, 2.8, 2.4, 2.9);
box(boot, x - 2.8, 1, 9, 5.6, 7, 6); box(boot, x - 2.8, 1, 14, 5.6, 3, 5); box(boot, x - 2.2, 4, 14, 4.4, 1, 3); box(sole, x - 3, 0, 8.6, 6, 1, 11);
// 6 hammer: 40 cm; held at y = 4
x = 156; cylinder(handle, x, 0, 12, 0.9, 16); box(handle, x - 1, 0, 11, 2, 4, 2);
box(steel, x - 1.6, 12, 7.5, 3.2, 3.4, 9); box(steel, x - 2, 11.6, 15, 4, 4.2, 2.4); box(steel, x - 1, 13, 5.6, 2, 1.4, 2.4);
view("front", 84, 30, 130, 84, 14, 12);
