// Materials of the motorway over the river. Its deck is 10 m wide; x = 200 is the middle.
fn road_materials() {
    material("deck",    "#8a8983", #{ vary: 0.03, shades: 1, grain: 0.09, base: "bridge" });
    material("edge",    "#a3a19a", #{ vary: 0.03, shades: 1, grain: 0.07, base: "bridge" });
    material("asphalt", "#55565a", #{ vary: 0.02, shades: 1, grain: 0.22, base: "asphalt" });
    material("paint",   "#eeeee6", #{ vary: 0.02, shades: 1, emissive: 0.22, grain: 0.05, base: "asphalt" });
    material("rail",    "#9aa1a8", #{ vary: 0.02, shades: 1, gloss: 0.6, base: "sheetsteel" });
    material("mast",    "#4b5157", #{ vary: 0.02, shades: 1, gloss: 0.4, base: "sheetsteel" });
    material("ledlamp", "#fff0d2", #{ emissive: 14, base: "sheetsteel" });
    material("cat",     "#ffb030", #{ emissive: 3, base: "asphalt" });
}
