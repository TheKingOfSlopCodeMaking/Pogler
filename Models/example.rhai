// A small street corner, 3 x 2.5 x 3 m: the example from Docs/Modeling.md.
// Open it with  NovaSandbox --model Models/example.rhai , change something, save: it rebuilds.

model(120, 100, 120);                                    // size in voxels (2.5 cm); y is up

// Materials. Afterwards each name is a paint that shapes can be made of.
material("stone", "#b9ab8e", #{ vary: 0.12, tint: "#9da08c" });
material("dark",  "#4b4640");
material("wood",  "#6b4426", #{ vary: 0.15, base: "wood" });
material("iron",  "#26282c", #{ gloss: 0.4, grain: 0.02, base: "metal" });
material("lamp",  "#ffcf70", #{ emissive: 12.0 });
name("wall", blocks(stone, 14, 7, 14, #{ joint: dark }));   // cut stones with dark joints

// Pavement and a wall with a pointed doorway.
box(checker(stone, dark, 12, 1, 12), 0, 0, 0, 120, 3, 120);
box(wall, 0, 3, 90, 120, 70, 12);
arch(air, 60, 3, 90, 30, 30, 12);                        // cut the opening ...
arch(stone, 60, 3, 87, 30, 30, 3, #{ frame: 5 });        // ... and frame it

// Two fluted columns, mirrored around the middle.
push();
mirror("x", 60);
lathe(stone, 30, 3, 80, [[7, 0], [7, 4], [5, 6], [5, 52], [8, 58], [8, 62]], #{ flutes: 8, depth: 1 });
pop();

// A bench: three slats on two legs.
push();
move(84, 3, 40);
repeat(3, 5, 0, 0);
box(wood, 0, 12, 0, 4, 2, 40);
pop();
box(iron, 84, 3, 44, 14, 12, 3);
box(iron, 84, 3, 73, 14, 12, 3);

// A lamp post.
cylinder(iron, 30, 3, 40, 2, 60);
line(iron, 30, 62, 40, 42, 66, 40, 1);
sphere(lamp, 42, 61, 40, 4);

light(#{ elevation: 12, azimuth: -60, sun: 1.2, sky: 0.4, horizon: "#e8a878", zenith: "#3b4a78" });
view("front", 60, 40, -40, 60, 30, 80);
view("bench", 20, 45, 10, 90, 15, 60);
