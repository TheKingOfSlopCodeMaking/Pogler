# ThirdParty

Nothing is vendored here. CMake `FetchContent` fetches the C/C++ dependencies at configure time (pinned
versions in `cmake/NovaDependencies.cmake` and `cmake/NovaPhysX.cmake`) into `build/<config>/_deps/`, Cargo the Rust ones.

NVIDIA DLSS (`cmake/NovaDlss.cmake`) is the one part that is not open source. Its license comes with the download;
the build puts it next to the program as `nvngx_LICENSE.txt`, and it goes with every release that has the `nvngx_*.dll` files.

`LICENSES.txt` holds their licenses and goes with every binary release.
