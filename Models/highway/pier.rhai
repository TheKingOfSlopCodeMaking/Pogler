// A pier for the motorway: from the bed of the river up to the girders.
import "road" as r;
model(280, 152, 64);
r::road_materials();
for x in [30, 190] { box(deck, x, 0, 4, 60, 136, 56); }
box(edge, 0, 130, 0, 280, 22, 64); box(deck, 90, 0, 14, 100, 30, 36);
view("side", 140, 110, -200, 140, 76, 0);
