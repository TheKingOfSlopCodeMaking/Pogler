// A street lamp on the barrier of the motorway, 6.5 m; the arm reaches to high x.
import "road" as r;
model(84, 262, 14);
r::road_materials();
box(mast, 0, 0, 1, 12, 4, 12); cylinder(mast, 6, 0, 7, 3.2, 120); cylinder(mast, 6, 120, 7, 2.6, 130);
tube(mast, [[6, 248, 7], [14, 254, 7], [40, 257, 7], [70, 258, 7]], 1.8);
box(mast, 50, 256, 3, 32, 4, 8); box(ledlamp, 53, 254.5, 4, 26, 2, 6);
view("side", 40, 130, -260, 40, 130, 0);
