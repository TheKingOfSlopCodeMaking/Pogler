import "parts" as p;
import "wing" as w;
model(656, 560, 300);
p::materials();
// The wing outside of the model on the right, its mirror image inside.
mirror("x", 656); move(656, 0, 0);
w::wing();
view("front", 356, 200, -560, 326, 190, 100);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.16, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
