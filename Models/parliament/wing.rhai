// The northern (right) wing of the Parliament, 16 x 13 x 7.2 m. The left one is its mirror image
// (wing_left.rhai). x = 0 joins the middle part.
import "parts" as p;

fn wing() {
    let F = 26; let D = 250;   // face of the wall, depth of the wing
    // walls, floors, cross walls
    box(wall, 0, 0, F, 640, 262, 16); box(wall, 0, 0, F + D - 16, 640, 262, 16);
    box(wall, 632, 0, F, 8, 262, D);
    p::gallery(0, F, 640, 78);
    box(wall, 0, 0, F + 79, 640, 96, 12);
    for y in [96, 194, 252] { box(slab, 0, y, F + 8, 640, 10, D - 16); }
    for x in [0, 184, 320, 504] { box(wall, x, 0, F + 79, 12, 262, D - 90);
        box(wall, x, 96, F + 10, 12, 166, 72); }
    // doors through the cross walls
    for x in [0, 184, 320, 504] { box(air, x - 1, 0, F + 130, 14, 76, 40); box(air, x - 1, 106, F + 130, 14, 70, 40); }
    for x in [96, 416] { arch(air, x, 0, F + 78, 40, 56, 14); }
    p::bands(0, F, 640);
    for i in 0..10 { p::bay(i * 64, F, i); }
    // blocks standing out of the wing
    box(air, 193, 0, F - 8, 126, 262, 30); box(air, 513, 0, F - 8, 126, 262, 30);
    p::block_mass(192, 10, D + 26, 340); p::block_mass(511, 10, D + 26, 340);
    p::gallery(208, 10, 96, 90); p::gallery(527, 10, 96, 90);
    p::floodlight(0, F - 12, 192, 250); p::floodlight(320, F - 12, 192, 250);
    p::floodlight(188, 0, 134, 330); p::floodlight(508, 0, 132, 330);
    for i in [0, 1, 2, 5, 6, 7] { p::bay_openings(i * 64, F, i); }
    // roof with dormers
    for part in [[0, 192], [320, 192]] {
        p::saddle(roof, part[0], 262, F + 6, part[1], D - 12, 88, 7);
        for i in 0..3 { p::dormer(part[0] + 32 + i * 64, 272, F + 12); }
        for i in 0..4 { p::pinnacle(part[0] + 2 + i * 62.6, 279, F, 3, 34); }
    }
    p::block_details(192, 10, D + 26, 340, 1); p::block_details(511, 10, D + 26, 340, 4);
    // lamps at the foot of the piers
    for i in 0..10 { box(iron, i * 64 - 4, 0, 1, 8, 3, 6); box(lamp, i * 64 - 3, 3, 2, 6, 1.5, 4); }
}
