# Atmosphere, day/night cycle, sun and moon: design

Status: phases **A–F implemented**, **G (clouds) in progress**; see section 7 and the `planning.md` journal. Originally written 2026-12-02, on the second computer.
Scope: a physically based sky and atmosphere for local 3D Tiles (the Iberia CDB tileset): a sun, a moon, stars, and a day/night cycle driven by a real date and time.
Clouds are out of scope for phases A–F, but the design leaves room for them (section 9). The cloud plan, integrating SunshineClouds2, is section 11 (phase G).

---

## 1. Why the world is "sideways" today, and what to do about it

### 1.1 The current frame
- `CesiumGeoreference` has rotation −90° about X, so **engine space = ECEF rotated −90° about X**:
  - engine +Y = ECEF +Z, which is Earth's rotation axis (the North Pole);
  - engine X/Z = the equatorial plane.
- The camera stays at the engine origin. Moving the georeference's ECEF origin shifts the tiles instead (floating origin).
- `GeoFlyCamera` builds an East/North/Up basis with `georeference.get_tx_ecef_to_engine().basis`, and orients itself and the sun in that basis.

Everything Godot draws "with Y up" therefore thinks the **equatorial plane** is the horizon. At Bilbao (43.26° N), the local up vector is tilted 46.7° away from engine +Y. That is why the default `ProceduralSkyMaterial` looks sideways: its horizon line, ground colour and sun-disk elevation are all measured from engine Y.

### 1.2 Things in Godot that assume +Y is up
| Feature | Effect in the ECEF-aligned frame |
|---|---|
| `Sky` / `ProceduralSkyMaterial` / `PhysicalSkyMaterial` | Horizon and gradient are tilted by the latitude |
| `Environment` height fog (`fog_height`, `fog_height_density`) | Fog layers are tilted |
| Volumetric fog height falloff | Same |
| Default gravity (`Vector3.DOWN`), `CharacterBody3D.up_direction` | Wrong unless overridden |
| Editor grid, gizmos, "align with view", most camera controllers and addons | Tilted |
| `DirectionalLight3D` | **Works in any frame** (it's only a direction) |
| Shadows (PSSM) | Work in any frame |

### 1.3 Options
**A. Local East-Up-South (EUS) frame at the origin (recommended).**
- Make the georeference transform **ECEF → local tangent frame at the current origin**: engine **X = East, Y = Up, Z = South**, so −Z = North. That is Godot's right-handed Y-up, −Z-forward convention.
- cesium-native already has the maths: `CesiumGeospatial::LocalHorizontalCoordinateSystem(origin, LocalDirection::East, LocalDirection::Up, LocalDirection::South)`. Cesium for Unreal uses the same class.
- With this frame, every Y-up feature in 1.2 is correct at the origin. Godot's built-in skies work immediately, and custom shaders can assume `up = (0,1,0)` near the camera.

**B. Keep the ECEF-aligned frame and pass an `up` uniform to every shader.**
- This works for custom shaders only. Everything in 1.2 stays broken, and every future feature pays the cost.
- **Not recommended.**

### 1.4 The curvature problem: rebasing the rotation
A tangent frame is only exactly "up" at its origin. When the camera flies away, its local up tilts relative to engine Y by `distance / R`, so 10 km gives 0.09° and 100 km gives 0.9°. The fix is to **re-base the rotation** together with the position:

- Fully re-orient whenever the origin moves, which is what the current GeoFlyCamera already does every frame for the position. Changing the georeference's transform is one node update: the tiles are children, so no per-tile work is needed **if** the tiles hold a transform relative to an ECEF-aligned parent.
  - Today each `Cesium3DTile` gets an absolute basis from `ecef_to_engine`. Refactor so the rotation lives **once** on the georeference/tileset node, and tiles store only `rotation = identity-in-ECEF` plus a double-precision offset.
  - Then a rotation re-base costs the same as today's origin move.
  - This refactor is the core C++ change in phase A.
- **Do the maths in double.** Compute `R_ecef→eus(origin)` and the tile offsets `(anchorEcef − originEcef)` in double, then convert to float. Never let float ECEF coordinates (about 6.4e6 m, where 1 float ulp ≈ 0.5 m) reach the GPU.
- Replace the three `ecefX/Y/Z` setters, which re-place all tiles three times each frame, with one `set_origin_ecef(Vector3d)` or `set_origin_llh(lat, lon, h)`.
- The camera must apply the inverse of the rotation change, so the view doesn't jump. `GeoFlyCamera` stores lat/lon/heading/pitch geodetically, so it simply recomputes its basis in the new frame.

**Space view (high altitude).** Above ~100 km, "local up" matters less. The same frame still works: the planet is simply below the camera. The sky shader must handle the camera being **outside** the atmosphere (section 3.4).

---

## 2. The physics we need

| Phenomenon | Model |
|---|---|
| Blue sky, red sunsets | **Rayleigh** scattering: β_R = (5.802, 13.558, 33.1)·1e-6 /m at sea level, scale height 8 km |
| Haze, bright halo around the sun | **Mie** scattering: β_M,s ≈ 3.996e-6 /m, absorption ≈ 4.4e-6 /m, scale height 1.2 km, Cornette-Shanks phase with g ≈ 0.8 |
| Deep blue zenith at twilight, correct colour after sunset | **Ozone** absorption: (0.65, 1.881, 0.085)·1e-6 /m, a tent profile centred at 25 km, 30 km wide |
| Bright, not-too-dark sky; correct look from space | **Multiple scattering** (the main thing simple shaders like the current addon one miss) |
| Distant mountains turning blue/grey | **Aerial perspective**: in-scatter and transmittance between the camera and every visible surface |
| Sun colour at the ground (white at noon, orange at sunset) | Sun irradiance × **transmittance** from the surface towards the sun |
| Earth's shadow at twilight (dark band rising opposite the sun) | Planet shadowing of the sun inside the integrals |

**Planet geometry**
- Use a **sphere**: bottom radius 6360 km and top 6460 km (Hillaire's values), or better:
  - bottom = the **WGS84 geocentric radius at the camera's sub-point**, about 6368 km at Bilbao;
  - top = bottom + 100 km.
- The ellipsoid's error is irrelevant to scattering appearance.
- **Altitude** in the shader must come from the CPU, computed in double: `height` from the camera's geodetic position.
  - Computing `length(cam − planetCentre) − R` in float has about 0.5 m of error. That is OK for the sky but causes flicker at ground level.
  - Pass `planet_center_engine` (double → float, used only for directions) **and** `camera_altitude_m` separately.

**Units**
- Work in **metres**, the same as the tiles.
- Do radiance in physical units relative to the **solar illuminance at the top of the atmosphere**, E_sun ≈ 1.2e5 lux (Hillaire uses ~1.474 for normalised sun radiance).
- These units go together with Godot's physical light units (section 5).

---

## 3. Rendering technique: Hillaire 2020 (recommended)

The reference is Sébastien Hillaire, *A Scalable and Production Ready Sky and Atmosphere Rendering Technique* (EGSR 2020). It is what Unreal's SkyAtmosphere uses.

- **Why Hillaire:**
  - it is real-time, so the sun, time of day and atmosphere parameters can change every frame;
  - it works from ground level to space;
  - its multiple scattering is cheap and good;
  - its LUTs are small.
- **Why not Bruneton (2008/2017):** it has the same quality but needs heavy 4D precomputation and is awkward to change at runtime.

### 3.1 The LUTs
| LUT | Size | Depends on | Recomputed |
|---|---|---|---|
| Transmittance | 256×64 RGBA16F | atmosphere params | when params change (≈ once) |
| Multiple scattering | 32×32 RGBA16F | atmosphere params, ground albedo | when params change |
| Sky-view (lat-long around the camera, horizon-biased) | 192×108 RGBA16F | camera altitude, sun direction | every frame (cheap) or when altitude/sun change |
| Aerial perspective (camera froxels) | 32×32×32 RGBA16F | camera position, view, sun | every frame |

### 3.2 Where each piece goes in Godot 4.7 (Forward+ renderer)
1. **LUT generation** uses compute shaders through `RenderingDevice`. There are two places to run them:
   - a `CompositorEffect` (`EFFECT_CALLBACK_TYPE_PRE_OPAQUE`), which runs on the render thread with access to the scene buffers. Use it for the sky-view and aerial-perspective LUTs.
   - a plain `RenderingServer.call_on_render_thread` for the one-off LUTs. Share them with materials through `Texture2DRD` / `Texture3DRD`.
   - The addon's `AtmosphereTexture.glsl` already uses `#[compute]`, so that path is known to work here.
   - Compute shaders mean **no Compatibility renderer**. This is acceptable: tiles at this scale need Forward+ anyway.
2. **The sky background** is a custom `shader_type sky` on `Environment.sky`:
   - Inside the atmosphere, sample the sky-view LUT with `EYEDIR` (convert to a local frame: zenith = up at the camera).
   - Outside the atmosphere, ray-march, or ray-sphere intersect, against the top-of-atmosphere shell (the space view).
   - Add the sun disk (angular radius 0.2666°, with limb darkening) multiplied by transmittance.
   - Add the moon disk and the stars (section 4).
   - The sky shader also renders Godot's **radiance cubemap** (`AT_CUBEMAP_PASS`), which gives ambient light and reflections. Use `Sky.process_mode = PROCESS_MODE_INCREMENTAL` (or `REALTIME` with `radiance_size` ≤ 256). The sun/moon disk should be skipped in the cubemap pass, or clamped, to avoid fireflies in reflections.
   - Read the sun from `LIGHT0_DIRECTION` (Godot passes DirectionalLight data to sky shaders), so the sky and the light can never disagree.
3. **Aerial perspective on the tiles** is a **post-process `CompositorEffect`** (`EFFECT_CALLBACK_TYPE_POST_TRANSPARENT`, or pre-transparent so water and other transparents get it once):
   - read depth and reconstruct the world position (Godot 4.3+ uses **reversed-Z**);
   - sample the froxel LUT (or, for far pixels beyond the froxel range, ray-march with the transmittance LUT);
   - output `color * transmittance + inscatter`.
   - This keeps tile materials unchanged: StandardMaterial3D stays as created by the loader.
   - Alternative: add a `fog()` contribution per material. **Reject** it: it touches every material and can't do wavelength-dependent transmittance.
4. **Godot's built-in fog** must be **off** (`fog_enabled = false`, no volumetric fog). Otherwise it double-counts.

### 3.3 Camera clip planes
- The camera needs a **near/far that depends on altitude**:
  - ground: near 0.5 m, far ~500 km (the horizon from 1.5 km is ~140 km; mountains need more);
  - space view: near ~100 m, far ~2·R.
- Reversed-Z float depth makes this fine. Update it every frame in the camera script.

### 3.4 Camera outside the atmosphere (space view)
- The sky-view LUT is only valid inside the atmosphere. Above the top, clamp the ray start to the entry point of the top-of-atmosphere sphere (Hillaire section 5.6), or ray-march directly.
- The globe's tiles already render the planet, and aerial perspective gives the bright limb.
- With nothing drawn, the background is black space plus stars.

### 3.5 What to do with the existing addon atmosphere
`visuals/atmosphere.gdshader`, `atmosphere_manager.gd`, `AtmosphereTexture.glsl`, `mat_atmosphere.tres` and `post-process.tscn` are a **single-scattering full-screen-quad post-process** in the style of Sebastian Lague's coding adventure. It has:
- no multiple scattering;
- no ozone;
- no transmittance-correct sun colour;
- no sky/radiance integration;
- an hard-coded `ScreenWidth/Height`;
- dependencies on `camera.last_hit_distance`.

**Replace it.** Keep it only as a reference until the new system renders, then delete it (and update `AbstractCesiumCamera.gd`, which loads it).

---

## 4. Sun, moon and stars: astronomy

All of this is CPU code: GDScript is fine, C++ is better for reuse and speed. It produces **directions in ECEF**, which are converted to engine space with `ecef_to_engine.basis`, the same as the camera script does today.

### 4.1 Time
- A `CelestialClock` node holds:
  - the **UTC instant** as a **double** Julian Date (or Unix seconds as a double). **Float is not enough**: 1 float ulp of JD ≈ 0.25 days;
  - `time_scale` (1× real time, 60×, 3600× for time-lapse) and `paused`;
  - setters for `date_time_utc` (ISO string) and "local solar time" convenience;
  - a `time_changed` signal.
- Timescales:
  - UT1 ≈ UTC (within 0.9 s, which is fine);
  - TT = UTC + ~69.2 s (used by the ephemerides; the difference is negligible for visuals but cheap to include).
- **Earth rotation:** GMST (IAU 1982 formula) or ERA (IAU 2000). Ignore precession, nutation and polar motion: errors are under 1 arcminute for decades around J2000. **ECI → ECEF = rotate about Z by −GMST.**

### 4.2 Sun position
- Use the **NOAA / Meeus chapter 25 low-precision algorithm**: ~0.01° accuracy. It gives the apparent right ascension and declination, which convert to an ECI unit vector and then to ECEF with GMST.
- The sun is effectively at infinity, so its parallax (8.8″) can be ignored: **one sun direction for the whole planet**. This is correct for the space view too, because the terminator appears where `N·L = 0` on the globe.
- Validate against the NOAA solar calculator for Bilbao (43.263 N, 2.935 W):
  - 2026-06-21 12:00 UTC: elevation ≈ 70°, azimuth ≈ 170°;
  - 2026-12-21 08:30 UTC: near sunrise.
- Add these as a headless test (like `smoke_local_tileset.gd`), with a tolerance of 0.1°.

### 4.3 Moon position and phase
- Use **Meeus chapter 47, truncated** (or Paul Schlyter's simplified series): ~0.1–0.3° accuracy. It gives geocentric RA/Dec **and distance** (356,000–407,000 km).
- **Topocentric parallax is up to ~1°**, two moon diameters, so it matters:
  - compute the moon's **ECEF position**;
  - subtract the camera's ECEF position in double;
  - normalise the result.
- **Phase:**
  - elongation ψ = angle(sun, moon) as seen from Earth;
  - illuminated fraction k = (1 − cos ψ)/2 (more precisely, use the phase angle at the moon);
  - the bright-limb direction = the sun direction projected onto the sky plane at the moon.
- **Rendering:**
  - draw the moon in the sky shader as a lit sphere impostor (angular radius ≈ 0.26°, varying with distance);
  - light it with the real sun direction, which gives the phase and the terminator for free;
  - use an albedo texture (a public-domain NASA LRO map, or procedural) and an optional earthshine term (~1e-4 of sunlit);
  - multiply by atmospheric transmittance so it reddens near the horizon.
- **Moonlight:**
  - a second `DirectionalLight3D` with illuminance ≈ 0.25 lux × phase function (Lambertian-sphere approximation, or k^≈3 for the opposition surge);
  - make it **non-shadowing**, or use cheap shadows;
  - disable it when the moon is below the horizon;
  - its colour = sun colour × lunar albedo tint × transmittance.

### 4.4 Stars
- Build a cubemap (or an equirectangular HDR) of stars **in equatorial coordinates (ECI/J2000)**:
  - generate it from the Yale Bright Star Catalogue (~9,100 stars, public domain) or HYG;
  - each star gets intensity from its magnitude (relative flux = 10^(−0.4·m)) and colour from its B−V index.
- In the sky shader, rotate `EYEDIR` by the uniform `ECI → engine` (= ecef_to_engine · Rz(GMST)) and sample.
- The stars disappear by day automatically: their radiance sits under the sky's in-scatter, and auto-exposure does the rest. Multiply by transmittance for horizon extinction.
- A Milky Way texture is optional, in the same frame.
- Planets (Venus, Jupiter) are optional later: Meeus or VSOP87 truncated.

### 4.5 Scene graph proposal
```
World (Node3D)
├─ WorldEnvironment          sky = AtmosphereSky (sky shader), fog off, tonemap, CameraAttributesPhysical
├─ CelestialClock            UTC time, time scale → signals
├─ SunLight (DirectionalLight3D)    driven by Atmosphere from CelestialClock
├─ MoonLight (DirectionalLight3D)   same
├─ Atmosphere (Node)         owns params resource, LUT compute, CompositorEffect, updates lights & sky uniforms
├─ CesiumGeoreference        (EUS frame, section 1)
│   └─ Cesium3DTileset
└─ GeoFlyCamera              sets near/far by altitude, gives camera ECEF/LLH to Atmosphere
```
- `AtmosphereParameters` (Resource): radii, Rayleigh/Mie/ozone coefficients, Mie g, ground albedo, sun illuminance, sun angular radius, the moon/stars textures, and exposure tuning.
- The defaults should reproduce Earth. Later variants (hazy, polluted city) are just other resources.
- Ship it in the addon (`godot3dtiles/addons/cesium_godot/atmosphere/`) and replace `visuals/`.

---

## 5. Lighting, exposure and the day/night cycle

This is where most time-of-day implementations fail: the dynamic range is huge.

| Situation | Illuminance at the ground | Approx. EV100 |
|---|---|---|
| Sun at noon | 100–120,000 lux | 15–16 |
| Overcast / sun at 5° | ~10,000 lux | 12 |
| Sunset (sun at 0°) | ~400 lux | 7 |
| Civil twilight end (−6°) | ~3 lux | 1 |
| Full moon | ~0.25 lux | −2 |
| Starlight only | ~0.001 lux | −7 |

**Recommendations**
1. **Enable physical light units**: `rendering/lights_and_shadows/use_physical_light_units = true`.
   - Sun `light_intensity_lux` = E_sun × transmittance(camera altitude, sun zenith), evaluated on the CPU. Read back the transmittance LUT once into an `Image`, or evaluate the same integral analytically in C++.
   - Sun `light_color` = the transmittance colour, normalised. This gives orange at sunset, consistent with the sky.
   - Sky shader output is in the same units, so the sky and the light agree with no hand-tuning.
2. **Auto exposure**: `CameraAttributesPhysical` with `auto_exposure_enabled`:
   - clamp `auto_exposure_min_exposure_value ≈ −4` (so night stays dark and doesn't turn into grey day);
   - clamp `max ≈ 16`;
   - set the adaptation speed to ~1–2 s.
   - Optionally use an artist "night exposure bias" curve driven by sun elevation. Real eyes adapt less than cameras do.
3. **Night look**: an optional Purkinje-style shift (desaturate, blue tint below ~1 lux) in the post-process. It is purely artistic, so keep it as a toggle.
4. **Turning the sun off**:
   - below −2° (sun elevation at the **camera**), fade `light_energy` to 0 and disable its shadows;
   - the sky keeps its twilight colours from the LUT (the Earth's shadow is in the integrals);
   - switch the "primary" shadow-casting light to the moon at night if desired.
5. **Shadows**:
   - DirectionalLight PSSM with `directional_shadow_max_distance` of a few km (the terrain is too big for shadows to be useful beyond that);
   - sun `light_angular_distance = 0.53` for soft penumbrae;
   - at the space view, disable shadows.
6. **Ambient**:
   - comes from the sky radiance cubemap (`ambient_light_source = SKY`, `reflected_light_source = SKY`);
   - refresh the radiance when the sun moves more than ~0.5° or the altitude changes more than ~10%; otherwise use incremental updates to save cost;
   - `ambient_light_sky_contribution = 1`;
   - **no** SDFGI or VoxelGI at this scale.
7. **Terminator on the globe (space view)**: directional `N·L` already produces it, because tile normals follow the curvature. Tiles without normals need `generate_missing_normals_smooth` on, otherwise the night side lights up.
8. **Ocean**: the CDB ocean tiles have **no material** and render white, so they will look wrong under any atmosphere. Give tiles with no material a water `StandardMaterial3D` (dark blue, low roughness, so it picks up sky reflections), or detect them by layer. This is a separate small task, but it is needed before judging the atmosphere visually.

---

## 6. Precision checklist
- [ ] All ECEF and astronomy maths in **double** on the CPU; only directions, small offsets and altitudes go to the GPU.
- [ ] Planet centre in engine space: pass the direction × distance, but use `camera_altitude` (CPU, double) for any height inside the atmosphere integrals.
- [ ] Julian Date / time in double.
- [ ] For depth reconstruction in the aerial-perspective pass, use the view-space position (small numbers), not the world position, then rotate into the planet frame.
- [ ] Reversed-Z, plus near/far that depend on altitude.

---

## 7. Implementation plan (phases)

Status (2026-12-02): **A–F are done** (see the `planning.md` journal); **G (clouds, section 11) is in progress**.

**A. Frame fix (C++)**: prerequisite for everything else. *Done.*
1. Georeference transform = ECEF → EUS at the origin (`LocalHorizontalCoordinateSystem`), computed in double.
2. Tiles keep their rotation relative to an ECEF-aligned parent; the rotation lives once on the georeference.
3. A single `set_origin_ecef()` / `set_origin_llh()` call; drop the per-axis setters (or keep them as wrappers).
4. Update `GeoFlyCamera`: the ENU basis is now ≈ identity at the origin, and the camera keeps lat/lon/heading/pitch.
5. **Check:** with the stock `ProceduralSkyMaterial`, the horizon is level over Bilbao and also after flying 200 km east.

**B. Clock, sun, moon and stars (CPU)**: *done.*
1. `CelestialClock`, sun ephemeris, moon ephemeris, GMST.
2. Drive `SunLight` and `MoonLight` with the stock `PhysicalSkyMaterial`. This gives a quick visual day/night cycle before any custom shader.
3. Headless test: compare sun and moon az/el with reference values (NOAA, JPL Horizons) for a few dates.
4. HUD: show the UTC time, sun elevation/azimuth and moon phase; keys to change the time scale.

**C. Atmosphere LUTs and the sky shader**: *done.*
1. Transmittance and multiple-scattering compute shaders, shown on screen as a debug view.
2. Sky-view LUT, then the `sky` shader (sun disk, moon impostor, stars).
3. Radiance cubemap update policy.
4. **Check:** compare screenshots at sun elevations of 60°, 10°, 0°, −4° and −12° against the reference images in Hillaire's paper or Unreal's SkyAtmosphere.

**D. Aerial perspective**: *done, but per-pixel ray march instead of froxels (~0.03 ms at 720p); the space view moved to F.*
1. Froxel LUT plus a `CompositorEffect` post-process over depth.
2. Far-pixel ray-march fallback and the space view.
3. **Check:** mountains 50 km away go blue; the 900 km view shows the limb glow; nothing is visibly double-fogged.

**E. Exposure and night**: *done, but with our own pre-exposure driven by the measured sky irradiance instead of `CameraAttributesPhysical`.* Physical light units, auto exposure clamps, the moon as a light, the night look, tuning across a full 24-hour time-lapse.

**F. Space view polish**: *done (per-pixel sky ray march above the atmosphere, cap-average exposure, auto clip planes).* Camera outside the atmosphere, near/far switching, star brightness against the bright planet.

**G. Volumetric clouds**: integrate SunshineClouds2 with the fixes for a georeferenced globe. Full plan in **section 11**. Starts after F.

**H. Later**: the ocean material, city lights at night, eclipses (free if the moon occludes the sun in the shader; correct moonlight is harder), planets.

---

## 8. Performance budget (Forward+, 1080p, mid-range GPU)
| Pass | Target |
|---|---|
| Transmittance and multiple-scattering LUTs | once (< 2 ms total, off-frame) |
| Sky-view LUT | 0.05–0.1 ms |
| Aerial-perspective froxels | 0.05–0.1 ms |
| Sky shader (background) | 0.1–0.2 ms |
| AP post-process | 0.2–0.3 ms |
| Radiance cubemap update (incremental) | amortised < 0.3 ms |

The whole atmosphere should stay **under 1 ms**. Tile streaming and draw calls remain the real cost.

---

## 9. Leaving room for clouds later (implemented by section 11)
- Keep the **transmittance LUT and sun/moon light colour** in one place (`Atmosphere`), because volumetric clouds need both: the light reaching the cloud top, and the ambient from the sky-view LUT.
- Run the AP post-process **after** a future cloud pass, or composite clouds into it, so distant clouds also get aerial perspective.
- The froxel volume's resolution and range should be adjustable, because clouds at 2–10 km reuse it.
- Weather drives the Mie density and ground albedo, so expose them as runtime parameters now.

---

## 10. References
- S. Hillaire, *A Scalable and Production Ready Sky and Atmosphere Rendering Technique*, EGSR 2020, with the reference implementation at `github.com/sebh/UnrealEngineSkyAtmosphere`.
- E. Bruneton, *Precomputed Atmospheric Scattering*, 2008 / the 2017 reimplementation, at `github.com/ebruneton/precomputed_atmospheric_scattering`.
- J. Meeus, *Astronomical Algorithms*, 2nd ed., chapters 12 (sidereal time), 25 (sun) and 47–48 (moon, illuminated fraction).
- NOAA Solar Calculator (for validation); JPL Horizons (for moon validation).
- Yale Bright Star Catalogue (BSC5), public domain.
- cesium-native `CesiumGeospatial/LocalHorizontalCoordinateSystem.h` (present in `cesium_godot/native`).
- Godot docs: *Sky shaders*, *The Compositor*, *Physical light and camera units*, *Using compute shaders*.
- SunshineClouds2 (David House, MIT): `github.com/Bonkahe/SunshineClouds2`. Evaluated at commit `a73a80b` (2026-09-05).

---

## 11. Phase G: volumetric clouds (SunshineClouds2 integration)

Decision (2026-12-02): use **SunshineClouds2** (v2), not SunshineClouds v1. Apply every fix needed for a georeferenced, curved, floating-origin world with our physical lighting. Start once **phase F is complete**, because F settles the same assumptions: a fixed altitude range, and the camera outside the atmosphere. Estimate: **3–5 days** for G1–G7; G8 (ground shadows) is extra.

### 11.1 What v2 is

- A `CompositorEffect` (`SunshineCloudsGD`, `SunshineClouds.gd`, about 1200 lines), the same mechanism as our `AerialPerspectiveEffect`.
- Compute shaders, imported as `RDShaderFile`:
  - `SunshineCloudsPreCompute.glsl` (pre-pass);
  - `SunshineCloudsCompute.glsl` (main ray march, about 1000 lines);
  - `SunshineCloudsPostCompute.glsl` (composite, with MSAA variants);
  - `SunshineCloudsDisplay.glsl` (raster display);
  - `CloudsInc.comp` (shared include).
- The ray march runs at reduced resolution (`resolution_scale`: native/half/quarter/eighth) and accumulates over several frames.
- **Noise:** five layers: an extra-large 2D pattern or painted mask, plus large, medium and small 3D noise, curl noise, a height gradient and blue-noise dither.
  - Each layer has its own world position (`*_clouds_position`), and there is an `origin_offset`.
- **Driver node** (`SunshineCloudsDriverGD`, `SunshineCloudsDriver.gd`):
  - tracks `DirectionalLight3D`s, each with its own shadow-step count, plus point lights;
  - samples an optional `Environment` for ambient light;
  - moves the noise with the wind;
  - can read back density at sample points (`SamplePointsBuffer`).
- An editor dock (`Dock/`, about 1000 lines) for painting cloud masks, and `SunshineCloudEffector` nodes (local density changes).
- **Assumptions that break here:**
  - world **Y is altitude** (`cloud_floor` 1.5 km to `cloud_ceiling` 25 km, flat slab);
  - lights are ordinary Godot lights (colour × energy);
  - it has its own simple atmosphere fog (`sampleAllAtmospherics`, fixed 40 km height);
  - its paths are hard-coded to `res://addons/SunshineClouds2/` (75 occurrences);
  - frame-to-frame blending (temporal accumulation) assumes a world-fixed scene with a moving camera.

### 11.2 Folder and how we change it

> **Decision changed (2026-12-02):** the v2 sources are **not** copied into the repo. We port only the pieces we need, one at a time, into our own files. This replaces the earlier "copy as-is and mark with CESIUM-PATCH" plan.

- Our code lives in `godot3dtiles/addons/cesium_godot/clouds/`:
  - `cloud_shaders.gd`: GLSL strings, compiled at runtime like the atmosphere LUTs;
  - `volumetric_clouds_effect.gd` (`VolumetricCloudsEffect`, a `CompositorEffect`);
  - `volumetric_clouds.gd` (`VolumetricClouds`, the node users add).
- Attribution:
  - `clouds/LICENSE_SunshineClouds2.txt` (MIT, David House);
  - a header in `cloud_shaders.gd` that names the ported functions (`sampleScene`, `sampleLighting`, the `main` march and its accumulation scheme; commit `a73a80b`).
- No v2 file is imported or loaded: no `.tres`, `.png`, `plugin.cfg` or dock.
  - The noise textures are **regenerated at runtime** with `FastNoiseLite` from v2's noise settings: three cellular 128³ textures and a simplex 1024² coverage map.
  - The height gradient is rebuilt from the values in v2's `HeightGradient.tres`.
  - The curl and blue-noise textures are not used (yet).
- Left out on purpose:
  - v2's own atmospherics (replaced by ours);
  - point lights and effectors;
  - the reflection sample and the MSAA variants;
  - the radial blur;
  - the painted mask and the editor dock.
- The G-steps below still set the order of work, with two changes:
  - G1 ("copy as-is") becomes "port the minimum and get a first image";
  - G2 and G3 are folded into that first port, so Earth-fixed noise and spherical shells are there from the start. Retrofitting them into a flat-slab port would mean rewriting it twice.

### 11.3 Steps

**G1. Copy as-is and get a baseline** (half a day). **Done as a selective port, together with G2 and G3 (see `planning.md`).**
1. Copy the files, rewrite the paths, load v2's `ExampleScene` from the new location: no errors in the editor or at runtime.
2. Add the effect to the CDB test scene's compositor **after** `AerialPerspectiveEffect` (order matters, see G4). Use the driver with our Sun and Moon lights.
3. Expected to look wrong (clouds stick to the camera, a flat slab); this is the reference. Record GPU time at native, half and quarter resolution (`--no-vsync`), in `planning.md`.
4. Headless and the Compatibility renderer: the effect must stay inactive with no errors (no RenderingDevice). Smoke tests must still PASS.

**G2. Earth-fixed cloud space (no cloud sticking to the camera)** (1 day). **Done** (`VolumetricClouds._process`, reprojection in `VolumetricCloudsEffect`).
- Problem: the camera is always at the engine origin and the engine frame turns as the origin moves. A noise lookup at the engine position therefore moves with the camera.
- New `CloudBridge` node (`cloud_bridge.gd`), our code, run after `GeoCamera` and before rendering. Every frame it computes:
  - `engine_to_cloud` (mat3): from engine axes to the cloud frame. The cloud frame is **ECEF-aligned**; we have `georeference.get_ecef_to_engine_basis()`, and its transpose gives this.
  - `camera_cloud_position` (vec3): the camera's ECEF position, computed in double precision on the CPU and **wrapped by each noise layer's repeat length** (each layer has its own scale, so one wrapped offset per layer). The GPU only ever sees small numbers.
- In the shaders: `cloud_pos = camera_cloud_position_layer + engine_to_cloud * engine_pos`. Feed this through v2's existing `*_clouds_position` / `origin_offset` where possible; patch the noise lookups only where it's needed.
- The 3D noise is the same in every direction, so ECEF axes are fine for it. The **2D extra-large pattern / painted mask** needs a horizontal map:
  - use a local tangent plane at a fixed **anchor** (the scene's start latitude/longitude, chosen once);
  - project `cloud_pos` onto that plane's east/north axes;
  - document that masks are painted in that anchor plane, and are only valid within a few hundred km of it.
- **Wind:** expose it as east/north (m/s) at the camera and convert to ECEF every frame. Animation time comes from the `CelestialClock` (not `TIME`), so a time-lapse moves the clouds consistently and pausing the clock freezes them.
- **Frame-to-frame blending:** v2 reprojects using the previous frame's view. Feed it the camera's previous pose in cloud space (previous engine→cloud rotation and wrapped camera position) instead of engine space. Otherwise every origin move looks like a camera jump and smears the clouds. When a wrap boundary is crossed (the offset jumps), clear the accumulation for that frame.
- **Check:**
  - `--fly=3000` for 30 s: clouds pass by and the camera passes under them, with no swimming or smearing;
  - a pure rotation shows no ghosting;
  - after 200 km the clouds you flew past are still where they were (fly back and screenshot the same spot).

**G3. A curved cloud layer** (1 day) **Done** (ray/shell intersections in `cloud_shaders.gd`).
- Use the same convention as the aerial perspective: the planet centre is at `(0, -(R + h_cam), 0)` in engine space, with R = `Atmosphere.bottom_radius_km` (the same radius as the sky).
- Altitude of a sample = `length(P - centre) - R`; this replaces every `worldPosition.y` / `curPos.y` use. Seen in `SunshineCloudsCompute.glsl` around lines 158, 183, 213, 273, 699 and 818; re-check them after updating upstream.
- Replace the flat-slab ray entry/exit and early-out tests (`curPos.y` vs floor/ceiling, `raydirection.y`) with **ray / sphere-shell intersections**, using shells R + floor and R + ceiling:
  - camera below the layer: march from the inner-shell hit to the outer-shell hit, and stop at the ground (sphere R) or at the scene depth;
  - camera inside the layer: march from the camera to the outer exit;
  - camera above the layer: march from the outer-shell entry.
- The height gradient is sampled from that altitude. The lighting ray march towards the light also uses spherical altitude, so the low sun lights the cloud bases correctly over the curved Earth.
- **Step distances:** keep v2's min/max step, but start the march at the shell entry rather than at the camera. Long grazing rays near the horizon need a distance-based step increase (`lod_bias`), plus a fade at `max_cloud_distance` (export; ~150 km from the ground) to avoid noise flicker.
- **Check:**
  - from 1.5 km, the layer curves down at the horizon, with no flat sheet cutting the sky;
  - from inside the layer (camera at 3 km), clouds all around;
  - from above (camera at 12 km), a cloud deck below, and the terrain correctly hidden or shown through gaps.

**G4. Lighting and haze from our atmosphere** (1 day)
- **Lights:** the driver is no longer fed `DirectionalLight3D` colour × energy. `CloudBridge` passes the sun and moon directly:
  - direction from `CelestialLights`;
  - colour = illuminance (lux) × `Atmosphere.exposure` × the **transmittance at the cloud's altitude**, not at the camera;
  - best: bind our transmittance LUT to the cloud compute and look it up per light-march sample; a CPU value at mid-layer is the fallback;
  - the moon is the second directional light (moonlit clouds at night); its shadow-step count can be lower.
- **Ambient:**
  - from the sky: the sky-view LUT at the zenith (top of the cloud) and the ground albedo × irradiance (base of the cloud), both × exposure;
  - add airglow at night;
  - replaces v2's `ambience_sample_environment` and its fixed ambient colours.
- **Haze:**
  - turn off v2's own atmosphere (`atmospheric_density = 0`, or a patch to compile out `sampleAllAtmospherics`);
  - in v2's composite pass, apply **our** aerial perspective between the camera and the clouds' weighted average depth (density-weighted mean distance, which v2 already tracks in its data texture);
  - reuse the AP integration GLSL by moving `integrate_segment` into `atmosphere_lut_shaders.gd`, so the clouds and the terrain match.
- **Order of effects:** `AerialPerspectiveEffect` (terrain, depth-based) first, then the clouds (they composite over terrain that is already hazed, and carry their own haze). Both run `PRE_TRANSPARENT`, which follows the order in the compositor's effect array. `Atmosphere` currently *appends* its effect at runtime, so `CloudBridge` must explicitly put the cloud effect right after it (not rely on which node becomes ready first).
- **Check:**
  - noon: white tops and grey bases;
  - sunset: orange bases, lit from below at a 2° sun;
  - after sunset: tops still lit while the ground is dark (the Earth's shadow on the clouds);
  - full-moon night: dim blue-grey clouds;
  - distant clouds fade into the horizon haze with the same colour as the terrain haze.

**G5. Clouds affecting the scene** (half a day)
- **Sun/moon light at the camera:** the light should dim when the camera (or the ground under it) is in a cloud's shadow.
  - Use v2's `SamplePointsBuffer` readback: sample the optical depth along the sun direction from a point under the camera, asynchronously, the same way the sky irradiance readback works.
  - Multiply the `CelestialLights` energy by `exp(-optical_depth)`, smoothed over time.
- **Ambient and exposure:** feed a cloud-cover factor (average coverage in the upper hemisphere, from the coverage settings or a coarse sample) into `Atmosphere.estimate_scene_illuminance()` and the sky ambient, so overcast scenes get darker and flatter.
- **The ambient/reflection cubemap** does not see the clouds (they're a post effect). Accept this, compensated by the cover factor. A later option: draw a cheap cloud-cover term into the sky shader's cubemap pass from a 2D coverage texture.
- **Check:** with coverage 0 → 1, the ground lighting falls smoothly, the exposure rises, and there's no popping.

**G6. Space view** (half a day; F must already be done)
- Camera above the cloud ceiling, up to orbit: rays enter the outer shell from above (G3 handles this).
- At large distances drop the small/medium noise (LOD from distance), and keep the extra-large and large layers so the cloud deck reads from orbit.
- The cloud deck at the planet's edge must line up with the sky shader's planet/limb from phase F (same R).
- **Check:** the 600 km view shows cloud patterns on the planet, the planet's edge has no gap or doubling, and no NaNs or flicker.

**G7. Controls, tests, docs** (half a day)
- `CloudBridge` exports: `coverage`, `density`, `cloud_floor_m` / `cloud_ceiling_m` (above the ellipsoid), `wind_east_north` (m/s), `anchor_latitude` / `anchor_longitude`, `max_cloud_distance`, `quality` (maps to `resolution_scale` / steps). The remaining v2 settings stay on its resource.
- Test camera: `--clouds=0..1` (coverage) and `--no-clouds`.
- **Screenshots, coverage 0.3 / 0.7:** noon, sunset, civil twilight, full moon, at 1.5 km, 12 km and 600 km, plus a fly-through.
- **Performance targets, 1080p, half resolution:** ≤ 2.5 ms in total for the clouds; with the atmosphere, ≤ 3.5 ms. Record actual numbers.
- Smoke tests and the astronomy test still PASS (clouds inactive when headless).
- Docs:
  - README: add a "Clouds" subsection under "Sky, sun, moon and stars", covering setup, exports, limits and credit to SunshineClouds2 (MIT);
  - `planning.md`: a journal entry per step;
  - migration list: the `clouds/` folder, `cloud_bridge.gd`, the patched shared GLSL.

**G8. Cloud shadows on the ground** (optional, later; 1–2 days)
- Godot's `DirectionalLight3D` has no light projector, so shadows need the terrain materials.
- Every frame (or every N frames), render a **2D cloud shadow map**: a top-down sun-direction optical depth over the area around the camera (e.g. 40 × 40 km, 512²), as a small compute pass reusing the cloud density function.
- Tile materials are created in C++ (`CesiumGDModelLoader`). Add an option there to use a `ShaderMaterial` (StandardMaterial3D look plus one global-uniform texture lookup). The material is shared, so the cost is small.
- Alternative without the C++ change: a full-screen pass that darkens lit pixels by depth + shadow map (less correct, since it also darkens the ambient light).

### 11.4 Risks and open questions

- **Upstream updates:** v2 is actively developed (last commit 2026-09). The marked patches plus `PATCHES.md` keep merges manageable; budget ~half a day per upstream update.
- **Painted masks** only work in the anchor tangent plane (G2). A globe-wide mask (lat/lon texture) would replace the anchor plane later.
- **Precision:** cloud positions relative to the camera stay below ~200 km, and the wrapped offsets stay below the noise repeat length, so float32 is enough.
- **Temporal artefacts** at fast speed (>1 km/s) or during time-lapse (fast-moving shadow boundaries): lower `accumulation_decay` by speed.
- **MSAA / XR:** v2 supports multiple views and MSAA variants; our AP effect handles views but has not been tested with MSAA; check in G4.
- **Editor (`@tool`):** v2 runs in the editor. Our cloud frame depends on the georeference and `GeoCamera`, which don't run in the editor. Either feed the editor viewport camera, or disable the clouds in the editor (decide in G1).
