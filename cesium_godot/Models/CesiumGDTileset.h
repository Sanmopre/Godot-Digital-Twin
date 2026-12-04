#ifndef CESIUM_GD_TILESET_H
#define CESIUM_GD_TILESET_H

#if defined(CESIUM_GD_MODULE)
#include "scene/3d/node_3d.h"
#elif defined(CESIUM_GD_EXT)
#include "godot_cpp/core/property_info.hpp"
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/variant/callable.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
using namespace godot;
#endif

#include "Cesium3DTilesSelection/Tileset.h"
#include <atomic>
#include <unordered_set>
#include <memory>
#include "Utils/TileRayData.h"


namespace Cesium3DTilesSelection {
	class Tileset;
	class Tile;
	class TilesetExternals;
}

class OpaqueTilesetOptions;


class CesiumGeoreference;

class Cesium3DTile;

enum class EBoundingType {
	None,
	Sphere,
	Box,
	Region,
	RegionWithLooseFittingHeights,
	CellVolume,
	CylinderRegion
};

class Cesium3DTileset : public Node3D
{
	GDCLASS(Cesium3DTileset, Node3D)

public:
	Cesium3DTileset();
	~Cesium3DTileset();
#pragma region Public Editor Methods

	void set_maximum_screen_space_error(real_t error);

	real_t get_maximum_screen_space_error() const;
	
	void set_maximum_simultaneous_tile_loads(uint32_t count);

	uint32_t get_maximum_simultaneous_tile_loads() const;

	void set_preload_ancestors(bool preload);

	bool get_preload_ancestors() const;

	void set_preload_siblings(bool preload);

	bool get_preload_siblings() const;

	void set_loading_descendant_limit(uint32_t limit);

	uint32_t get_loading_descendant_limit() const;

	void set_forbid_holes(bool forbidHoles);

	bool get_forbid_holes() const;

	void set_enable_frustum_culling(bool enable);
	bool get_enable_frustum_culling() const;

	void set_enable_fog_culling(bool enable);
	bool get_enable_fog_culling() const;

	void set_maximum_cached_megabytes(int64_t megabytes);
	int64_t get_maximum_cached_megabytes() const;

	void set_url(const String& url);

	const String& get_url() const;

	void set_generate_missing_normals_smooth(bool shouldGenerate);

	bool get_generate_missing_normals_smooth() const;

	
	void set_create_physics_meshes(bool shouldCreate);

	bool get_create_physics_meshes() const;
	/// Build ray-query data for the tile meshes on the load workers, for raycast(). Unlike the physics
	/// meshes, it costs the main thread nothing when tiles load.
	void set_build_ray_data(bool build);
	bool get_build_ray_data() const;
	/// First hit of the segment from -> to (global coordinates) with the tiles shown now (with ray data),
	/// skipping the tiles in `exclude`. {position, normal, node (the MeshInstance3D), surface (of node's mesh),
	/// tile} or {} for no hit.
	Dictionary raycast(const Vector3& from, const Vector3& to, const Array& exclude);

	void set_ignore_khr_materials_unlit(bool ignore);

	bool get_ignore_khr_materials_unlit() const;

	bool get_show_hierarchy() const;

	enum InstancingMode {
		INSTANCING_MULTIMESH = 0, // one shared mesh per model, MultiMesh per cell
		INSTANCING_FLATTEN = 1, // bake every instance into the tile mesh
	};

	/// Read on worker threads too; applies to tiles loaded after the change.
	void set_instancing_mode(int32_t mode);
	int32_t get_instancing_mode() const;

	void set_instancing_cell_size(double size);
	double get_instancing_cell_size() const;

	/// Material for surfaces whose glTF material has extras.water == true. Applies to
	/// tiles loaded after the change.
	void set_water_material(const Ref<Material>& material);
	Ref<Material> get_water_material() const;
	/// Multiplies the emission of light materials (glTF material extras.light, e.g. airport lights) on top of
	/// their KHR_materials_emissive_strength. Applies to the lights loaded already too, e.g. for a night boost.
	void set_light_emission_scale(double scale);
	double get_light_emission_scale() const;
	/// Draws each lamp of a light material also as a sprite at least a few pixels wide (tiles loaded after a change).
	void set_light_sprites(bool enabled);
	bool get_light_sprites() const;
	/// Instance ids of the light materials created (main thread; freed ones are dropped on rescale).
	std::vector<uint64_t>& light_materials() { return m_lightMaterials; }
	/// The light sprites' shader, created on first use (main thread).
	Ref<Shader> light_sprite_shader();

	void set_show_hierarchy(bool show);

#pragma endregion

	/// Selects and shows tiles for one camera (the viewport's current camera FOV, placed at
	/// the georeference origin when georeferenced).
	void update_tileset(const Transform3D& cameraTransform);

	/// Selects and shows tiles for several cameras at once (Array of Camera3D): each camera's
	/// own position, orientation, projection (perspective or off-axis frustum) and viewport
	/// size. The tiles shown are those needed by any of them. Call once per frame.
	void update_tileset_views(const Array& cameras);

	/// Timings (ms) and counts of the last update_tileset call, for profiling:
	/// view_ms (traversal), load_ms (loadTiles: main-thread tile creation and unloading),
	/// nodes_ms (showing/hiding tile nodes), origin_ms (last origin shift),
	/// tiles_rendered, tiles_created (tiles prepared on the main thread), load_queue.
	Dictionary get_frame_stats() const;

	/// Called by GodotPrepareRenderResources (main thread) per created tile.
	/// Main-thread creation of one tile: total, and its parts (meshes, multimeshes, collision).
	void count_tile_created(double milliseconds, double meshMs = 0.0, double multimeshMs = 0.0, double collisionMs = 0.0);

	void set_debug_boundig_volumes_func(const Callable& onTileDrawn);
	
	bool is_initial_loading_finished() const;


	void free_tile(Cesium3DTile* tileInstance, uint64_t tileHash);
	
	bool is_georeferenced(CesiumGeoreference** outRef) const;

	void move_origin(const glm::dvec3& ecefOrigin);

	void set_for_each_tile_func(const Callable& onTileFunc);

	CesiumGeoreference* get_georeference_node() const;
	
	void _enter_tree() override;

	PackedStringArray _get_configuration_warnings() const override;

private:
	void ensure_tileset_loaded(bool isGeoreferenced);
	void select_tiles(const std::vector<Cesium3DTilesSelection::ViewState>& views);

	void recreate_tileset();

	void load_tileset();

	Cesium3DTilesSelection::TilesetExternals create_tileset_externals();

	/// Shows the tile's node (adds it to the tree). Returns false if the tile has no node yet.
	bool render_tile_as_node(const Cesium3DTilesSelection::Tile& tile);

	void despawn_tile(const Cesium3DTilesSelection::Tile& tile);

	void despawn_tile_deferred(const Cesium3DTilesSelection::Tile& tile);

	bool try_get_tile_from_instance_id(const ObjectID& objectId, Cesium3DTile** outNode);

	void process_tile_chunk(const std::vector<Cesium3DTilesSelection::Tile*>& tilesView, int32_t offset, int32_t size);

	void register_tile(Cesium3DTile *instance, size_t hash);

	
	std::unique_ptr<Cesium3DTilesSelection::Tileset> m_activeTileset = nullptr;


	OpaqueTilesetOptions* m_tilesetConfig;

	bool m_createPhysicsMeshes = true;
	bool m_buildRayData = false;
	/// The shown tiles with ray data, in tileset space; rebuilt at the first raycast of a frame, or after the
	/// tiles changed or moved.
	struct RayTarget {
		Cesium3DTile* tile = nullptr;
		uint64_t id = 0;
		std::shared_ptr<const TileRayData> data;
		Transform3D toLocal;
		bool translationOnly = true;
	};
	std::vector<RayTarget> m_rayTargets;
	uint64_t m_rayTargetsFrame = UINT64_MAX;
	bool m_rayTargetsDirty = true;
	void update_ray_targets();

	bool m_ignoreKhrMaterialsUnlit = false;

	std::atomic<int32_t> m_instancingMode{ INSTANCING_MULTIMESH };

	std::atomic<double> m_instancingCellSize{ 0.0 };

	Ref<Material> m_waterMaterial;
	double m_lightEmissionScale = 1.0;
	bool m_lightSprites = true;
	Ref<Shader> m_lightSpriteShader;
	std::vector<uint64_t> m_lightMaterials;

	String m_url{};


	bool m_initialLoadingFinished;

	bool m_showHierarchy = false;

	// Last reported traversal stats: rendered, visited, culled
	uint32_t m_lastStats[3] = { UINT32_MAX, UINT32_MAX, UINT32_MAX };
	/// Tiles whose node was shown by the last selection. A tile that stays selected needs no work: it leaves the
	/// render list (and so this set) before cesium-native can unload it, and is despawned through tilesFadingOut.
	std::unordered_set<const Cesium3DTilesSelection::Tile*> m_shownTiles;
	std::unordered_set<const Cesium3DTilesSelection::Tile*> m_shownScratch;

	struct FrameStats {
		double viewMs = 0.0;
		double loadMs = 0.0;
		double nodesMs = 0.0;
		double originMs = 0.0;
		double createMs = 0.0;
		double meshMs = 0.0;
		double multimeshMs = 0.0;
		double collisionMs = 0.0;
		double maxTileMs = 0.0; // the slowest single tile
		int64_t tilesRendered = 0;
		int64_t tilesCreated = 0;
		int64_t loadQueue = 0;
	};
	FrameStats m_frameStats;
	FrameStats m_pendingStats; // tiles created during the current loadTiles


	CesiumGeoreference* m_georeference = nullptr;


	Callable m_debugVolumesFunction;

	Callable m_forEachTileFunction;
protected:
	static void _bind_methods();
};

#endif
