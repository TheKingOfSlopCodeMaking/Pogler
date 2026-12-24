# Modeling

Detailed models are built from 2.5 cm voxels in the **model workshop**. There are two ways in, and
both end in the same kind of model:

- **Scripts** (`*.rhai`): text that describes the model ("a fluted column here, eight times along
  the nave"). This is how large, detailed models are made, by an AI assistant or by hand.
  [Models/cathedral.rhai](../Models/cathedral.rhai) (9 x 8.2 x 15 m, 16 million voxels) and
  [Models/bus_stop.rhai](../Models/bus_stop.rhai) (a neon bus stop at night, 14 x 8.5 x 8.5 m) are two;
  [Models/example.rhai](../Models/example.rhai) is a small one to start from.
- **The click editor**: pencil, box, line, sphere, paint, fill with the mouse. Saved as `*.nvm`.
  A script's model can be touched up by clicking too; the result is saved as a `.nvm` next to it.

## The workshop

```powershell
.\build\release\bin\NovaSandbox.exe --model Models\cathedral.rhai
.\build\release\bin\NovaSandbox.exe --model Models\mine.nvm      # a new file starts empty
```

The model stands on an empty floor in the light it asks for. `--view NAME` starts at one of its
views. A script is rebuilt whenever a script in its folder is saved, so keep the text editor open
next to the game. Mistakes appear in the Model panel; the last good model stays.

| Input | Does |
|---|---|
| right mouse + W A S D, Q / E | look and move |
| left mouse | use the tool |
| 1 Pencil, 2 Erase, 3 Box, 4 Line, 5 Sphere, 6 Paint, 7 Fill, 8 Pick | choose the tool |
| R / F | bigger / smaller brush |
| Ctrl + left mouse | remove instead of add |
| Alt + left mouse | pick the color under the mouse |
| mouse wheel while dragging | height of a box |
| Esc | cancel a drag |
| Ctrl+Z, Ctrl+Y | undo, redo |
| Ctrl+S or F5 | save |

The Model panel (F1 shows or hides the panels) also has: round or square brush, mirroring
left-right and front-back, the palette (name, color, glow, gloss, grain, and which material a color
*behaves like*: masonry, brick, concrete, wood, metal), views, the model's size, and
**Break it (test the physics)**, which turns the tools into the game's explosion and laser;
**Restore the model** puts it back together.

Closing with unsaved clicked edits writes them to `<name>.unsaved.nvm`.

## Models in the game

```powershell
.\build\release\bin\NovaSandbox.exe --place Models\cathedral.rhai 1 16 --view-radius 28
```

`--place FILE X Z` (meters, repeatable) stands the middle of the model on the highest ground under
it, on a stone foundation. The model is then part of the world: it can be blown up and it
collapses. A saved world stores only what changed; which models stand where is kept in
`<world>.models` next to the world file, so keep the model files where they are. Models use the
game's light, not the light of their script; for glowing models start with `--time 0` (midnight)
or press **N**. The default view radius (12.8 m) is shorter than the
cathedral, hence `--view-radius`.

## Scenes

A scene file (`Scenes/*.scene`, text) puts models, ground, a river, a boat and a character together:

```powershell
.\build\release\bin\NovaSandbox.exe --scene Scenes\hills.scene
```

The first line is `NOVA-SCENE 1`, `#` starts a comment, lengths are meters, paths are relative to the file.

| Line | Meaning |
|---|---|
| `time H`, `clouds 0..1`, `fog F` | hour of the day, cloud cover, fog density |
| `bottom Y` | lowest loaded height |
| `river X0 Z0 X1 Z1 LEVEL BED` | open water: its surface and the bed below it |
| `ground X0 Z0 X1 Z1 TOP MATERIAL` | a block of ground up to `TOP` |
| `hills X0 Z0 X1 Z1 BASE HILLS SCALE SEED` | a hilly landscape: height of the plain, of the hills above it, distance from hill to hill |
| `clearing X Z RADIUS` | a flat place in the hills |
| `area X0 Z0 X1 Z1 HEIGHT` | room to build in, up to that height |
| `model FILE X Y Z` | a model; X, Z are its middle, Y its lowest voxel |
| `object SPEC` | something the in-game editor can take hold of (see below) |
| `camera X Y Z YAW PITCH` | start of the free camera |
| `hero FILE X Z HEADING` | the character, on the highest ground there (degrees, 0 = +z, 90 = +x) |
| `boat FILE X Z HEADING` | the boat, on the river; needs a hero |
| `launcher FILE X Z HEADING` | a rocket launcher lying there, to be picked up with E; needs a hero |
| `car FILE X Z HEADING` | the car, on the highest ground there, to be driven with E; needs a hero |

What the in-game editor builds is one line each, in a scene after `object`, in the chat after `-object`:

- `model NAME X Y Z YAW PITCH ROLL`: a model from `Models/`, without `.rhai` (`highway/lamp`)
- `relief X Y Z YAW PITCH ROLL WIDTH DEPTH BASE HILLS SCALE SEED`: a hilly platform
- `road PIERS LAMPS X Y Z  X Y Z ...`: a motorway through points of its surface; PIERS and LAMPS are 0 or 1

A new file in `Models/` appears in the editor's list by itself after a restart.

The character and the boat appear as soon as the ground around them is loaded. `Models/hero.rhai`
holds the character's parts in cells of 24 voxels; `HeroRig.cpp` joins and moves them.
`Models/rocket_launcher.rhai` has two cells of 24 voxels: the launcher (its bore along z at x = 12,
y = 14, the muzzle at z = 41) and the rocket (tail at z = 8). Its `fire_*`, `smoke_*` and `spray`
materials color the cubes of the effects. Grips and muzzle are constants in `RocketLauncher.h`: move
them together with the model.

`Models/lamborghini.rhai` is a car for the physics too: its nose points to +z, the wheels are found by
their materials, and mass, center of mass and strength come from the voxels. All parts of the body must
touch each other (what does not falls off with the first dent), and nothing but the wheels may reach
lower than 5 voxels. A test checks both.

`ground` boxes and models must meet below the river's surface: a hollow there stays dry until something
nearby is blasted, then the river runs into it.

Leave no gaps under paving and no lamp on a single voxel: such parts are overloaded from the start
and fall at the first hit nearby.

## The language

Scripts are [Rhai](https://rhai.rs) (variables with `let`, `for i in 0..5 { }`, `if`, `fn`), plus
the functions below. Numbers are voxels (40 = 1 m) and may be fractions. **x** is right, **y** up,
**z** away. A model is at most 1024 voxels along an edge and 256 Mi voxels in all.

```rhai
model(120, 100, 120);
material("stone", "#b9ab8e", #{ vary: 0.12 });
material("lamp", "#ffcf70", #{ emissive: 12.0 });
name("wall", blocks(stone, 14, 7, 14));
box(wall, 0, 0, 90, 120, 70, 12);
arch(air, 60, 0, 90, 30, 30, 12);
sphere(lamp, 60, 50, 86, 4);
```

### Paints

| Function | Makes |
|---|---|
| `material(name, "#rrggbb"[, options])` | a color; afterwards `name` can be used as a paint |
| `name(name, value)` | a name for any value, also visible inside functions (`let` is not) |
| `blocks(paint, w, h, d[, #{ joint: paint, offset: 0.5 }])` | cut stones, each in one shade; rows shifted by `offset` |
| `checker(a, b, w, h, d)` | a chessboard |
| `mix(a, b, share[, patch])` | `share` of `b` in `a`, voxel by voxel or in patches of that size |
| `veins(a, b, scale)` | marble: veins of `b` in `a` |
| `layers([[paint, height], ...])` | repeating horizontal layers |
| `air` | removes |

Material options: `vary` (brightness spread, 0.08), `shades` (number of shades, 4), `tint` (second
color the shades lean to), `emissive` (glow, 0; lights its surroundings), `gloss` (0 to 1,
reflections), `grain` (surface speckle, 0.1), `base` (how it behaves: `"masonry"`, `"brick"`,
`"concrete"`, `"wood"`, `"metal"`; for bridges `"bridge"`, `"asphalt"`, `"sheetsteel"`; for vehicles
`"chassis"`, `"glass"`, `"machinery"`, `"machinery_light"`, `"rubber"`, `"upholstery"`; the full list
with its numbers is `ModelBaseMaterials()` in `Materials.cpp`). A model has at most 255 colors, **each shade counts**.

### Shapes

The paint comes first. Boxes start at their lowest corner, round shapes at their center (cylinders,
cones and lathes: center of the base), arches at the middle of their foot.

| Function | Notes |
|---|---|
| `box(p, x, y, z, w, h, d)` | |
| `sphere(p, x, y, z, r)`, `ellipsoid(p, x, y, z, rx, ry, rz)` | |
| `cylinder(p, x, y, z, r, h)`, `cone(p, x, y, z, r0, r1, h)` | upright; `rotate` for others |
| `line(p, x0, y0, z0, x1, y1, z1, r[, r1])` | a round rod |
| `lathe(p, x, y, z, [[radius, height], ...][, options])` | turned shape; `sides` (0 = round), `flutes`, `depth` (of the flutes), `wall` (hollow) |
| `arch(p, x, y, z, w, spring, depth[, options])` | opening: straight up to `spring`, then an arch; `point` (0.5 round, 1 pointed), `frame` (only a border of that width), `stone` |
| `disc(p, x, y, z, r, depth)`, `ring(p, x, y, z, outer, inner, depth[, stones])` | facing z |
| `vault(p, x, y, z, w, d, rise, shell[, point])`, `barrel(p, x, y, z, w, d, rise, shell, point)` | cross vault, barrel vault |
| `rib(p, [x, y, z], [x, y, z], rise, r, point)` | an arched rod between two points |
| `tube(p, [[x, y, z], ...], r)` | a smooth pipe through the points |
| `prism(p, [[x, y], ...], z, depth)` | an outline pushed along z |
| `text(p, "BUS 12", x, y, z, scale, depth)` | pixel letters |
| `blob(p, x, y, z, rx, ry, rz, rough, holes)` | rocks, bushes |
| `hills(p, x, y, z, w, h, d, scale)` | ground |

### Placement

These apply to everything drawn after them, until `pop()`.

| Function | Notes |
|---|---|
| `push()`, `pop()` | remember and return to the placement (also mode and chance) |
| `move(x, y, z)`, `rotate("x"\|"y"\|"z", degrees)`, `scale(x, y, z)` | |
| `mirror(axis, at)` | draws everything twice, mirrored at that position |
| `repeat(n, dx, dy, dz)` | n copies, each moved further |
| `radial(n, axis, a, b)` | n copies around an axis through (a, b) |
| `mode("set"\|"add"\|"paint")` | replace; only into empty voxels; only recolor filled ones |
| `chance(share)` | only that share of the voxels |

### Scene

| Function | Notes |
|---|---|
| `view(name, x, y, z, tx, ty, tz)` | a camera position and what it looks at |
| `light(#{ ... })` | `elevation`, `azimuth` (degrees), `sun`, `sky` (strength), `horizon`, `zenith` (colors), `fog`, `exposure`, `bloom` |
| `rand(a, b)`, `noise(x, y)` | repeatable: the same script always gives the same model |
| `import "parts" as parts;` | another script in the same folder |

Scripts have no access to files other than scripts beside them, nor to the system, and stop with
an error if they run away.

### Tips

- Detail comes from paints first: `blocks` with `vary` and `tint` turns a flat wall into masonry.
- Build one bay or one column as a function, then `mirror` and `repeat` it.
- Later shapes replace earlier ones: fill first, cut with `air`, then decorate.
- Everything must touch something that stands: blow it up once to see what was only hanging.

## Files

- `*.rhai`: text.
- `*.nvm`: magic, version, checksum, size, light, palette, views, run-length coded voxels; layout in
  [file.rs](../Rust/voxel_model/src/file.rs). A damaged file is refused as a whole.
