// The quay where the motorway begins: its deck goes over the promenade, up to the terrace. No lamps,
// bench or balustrade in the way.
import "parts" as p;
import "quay_parts" as q;
model(400, 146, 200);
p::materials(); q::quay_materials();
q::bank_wall();
box(terrace2, 0, 80, 160, 400, 54, 14); box(terrace1, 0, 80, 160, 400, 28, 14);
box(paving, 0, 134, 174, 400, 6, 26); box(quay, 0, 80, 172, 400, 54, 28);
view("front", 200, 150, -260, 200, 100, 100);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.16, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
