# ThirdParty

Nothing is vendored here. CMake `FetchContent` fetches the C/C++ dependencies at configure time (pinned
versions in `cmake/NovaDependencies.cmake` and `cmake/NovaPhysX.cmake`) into `build/<config>/_deps/`, Cargo the Rust ones.

`LICENSES.txt` holds their licenses and goes with every binary release.
