import "parts" as p;
import "wing" as w;
model(656, 560, 300);
p::materials();
w::wing();
view("front", 300, 200, -560, 330, 190, 100);
view("close", 60, 60, -160, 190, 130, 20);
light(#{ elevation: 5, azimuth: -120, sun: 0.1, sky: 0.16, horizon: "#c08aa8", zenith: "#50619c", fog: 0.002, exposure: 0.95, bloom: 0.08 });
