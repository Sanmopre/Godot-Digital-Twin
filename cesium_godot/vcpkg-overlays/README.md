# vcpkg overlay ports

Overlays for ports in the vcpkg revision that cesium-native pins
(via ezvcpkg). They are passed to cesium-native's configure step as
`-DVCPKG_OVERLAY_PORTS=<this dir>/ports` by `CesiumBuildUtils.py`.

| Port | Why |
|---|---|
| `ktx` | The pinned port downloads MSYS2 `bash` / `msys2-runtime` package versions that the MSYS2 mirrors have removed (HTTP 404). The overlay uses the bash, getopt and dos2unix that ship with Git for Windows instead. Otherwise identical to upstream. |

Related: the `fmt` (and other) ports call `vcpkg_fixup_pkgconfig`, which also
tries to download pkg-config from MSYS2. `CesiumBuildUtils.py` sets
`PKG_CONFIG` to the `pkgconf` executable from `pip install pkgconf` (and adds
it to `VCPKG_KEEP_ENV_VARS`) to avoid that download.

Remove these overlays when upgrading cesium-native to a release whose vcpkg
baseline no longer has the problem.
