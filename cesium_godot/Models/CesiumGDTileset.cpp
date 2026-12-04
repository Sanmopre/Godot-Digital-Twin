#include "Cesium3DTilesSelection/BoundingVolume.h"
#include "Cesium3DTilesSelection/ViewState.h"
#include "CesiumGeometry/Transforms.h"
#include <limits>
#include <vector>
#include "CesiumGeometry/BoundingCylinderRegion.h"
#include "CesiumGeometry/BoundingSphere.h"
#include "CesiumGeometry/OrientedBoundingBox.h"
#include "CesiumGeospatial/BoundingRegion.h"
#include "CesiumGeospatial/BoundingRegionWithLooseFittingHeights.h"
#include "CesiumGeospatial/S2CellBoundingVolume.h"
#include "CesiumUtility/IntrusivePointer.h"
#include "Models/GeoreferencedNode.h"
#include "glm/ext/matrix_double4x4.hpp"
#include "glm/ext/vector_double3.hpp"
#include "godot_cpp/classes/geometry_instance3d.hpp"
#include "godot_cpp/variant/basis.hpp"
#include "godot_cpp/variant/callable.hpp"
#include "godot_cpp/variant/dictionary.hpp"
#include "godot_cpp/variant/quaternion.hpp"
#include "godot_cpp/variant/transform3d.hpp"
#include <chrono>
#include <cstdint>
#include <type_traits>
#define SPDLOG_COMPILED_LIB
#include "Models/CesiumGlobe.h"
#define SPDLOG_FMT_EXTERNAL

#include "missing_functions.hpp"
#include "Cesium3DTilesSelection/Tile.h"
#include "Cesium3DTilesSelection/TileContent.h"
#include "CesiumGDTileset.h"
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include "../CesiumGDModelLoader.h"
#include <algorithm>

#if defined(CESIUM_GD_EXT)
#include "godot_cpp/core/property_info.hpp"
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/collision_object3d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/core/error_macros.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/print_string.hpp>
using namespace godot;
#elif defined(CESIUM_GD_MODULE)
#include "scene/3d/mesh_instance_3d.h"
#include "scene/3d/physics/collision_object_3d.h"
#include "scene/3d/camera_3d.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"
#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "scene/3d/physics/collision_shape_3d.h"
#include "core/error/error_macros.h"
#endif


#include "Models/Cesium3DTile.h"
#include "Cesium3DTilesSelection/Tileset.h"
#include "Cesium3DTilesSelection/TilesetExternals.h"
#include "ThreadPoolTaskProcessor.h"
#include "../Utils/CesiumMathUtils.h"
#include "../Implementations/GodotFileAssetAccessor.h"
#include "../Implementations/GodotPrepareRenderResources.h"
#include "Cesium3DTilesContent/registerAllTileContentTypes.h"
#include "../Utils/CesiumVariantHash.h"
#include <glm/gtc/quaternion.hpp>
#include "CesiumAsync/GunzipAssetAccessor.h"


static int32_t tileCount = 0;

namespace {
double ms_since(std::chrono::steady_clock::time_point start) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}
}

constexpr real_t LOADING_LIMIT_SECONDS = 5.0;
constexpr const char* URL_P_NAME = "url";

constexpr const char* MAXIMUM_SCREEN_SPACE_DESC = "The maximum number of pixels of error when rendering this tileset.\nThis is used to select an appropriate level-of-detail.\n\nWhen a tileset uses the older layer.json / quantized-mesh format rather than 3D Tiles, this value is effectively divided by 8.0.\nSo the default value of 16.0 corresponds to the standard value for quantized-mesh terrain of 2.0";
constexpr const char* MAXIMUM_SIMULTANEOUS_TILE_LOADS_DESC = "The maximum number of tiles that may simultaneously be in the process of loading.";
constexpr const char* PRELOAD_ANCESTORS_DESC = "Indicates whether the ancestors of rendered tiles should be preloaded.\nSetting this to true optimizes the zoom-out experience and provides more detail in newly-exposed areas when panning.\nThe down side is that it requires loading more tiles";
constexpr const char* PRELOAD_SIBLINGS_DESC = "Indicates whether the siblings of rendered tiles should bepreloaded.\nSetting this to true causes tiles with the same parent as arendered tile to be loaded, even if they are culled.\nSetting this to truemay provide a better panning experience at the cost of loading more tiles.";
constexpr const char* LOADING_DESCENDANT_LIMIT_DESC = "The number of loading descendant tiles that is considered \"too many\".\nIf a tile has too many loading descendants, that tile will be loaded and rendered before any of its descendants are loaded and rendered. \nThis means more feedback for the user that something is happening at the cost of a longer overall load time.\nSetting this to 0 will cause each tile level to be loaded successively, significantly increasing load time.\nSetting it to a large number (e.g. 1000) will minimize the number of tiles that are loaded but tend to make detail appear all at once after a long wait.";
constexpr const char* FORBID_HOLES_DESC = "Never render a tileset with missing tiles.\n\nWhen true, the tileset will guarantee that the tileset will never be rendered with holes in place of tiles that are not yet loaded.\nIt does this by refusing to refine a parent tile until all of its child tiles are ready to render.\nThus, when the camera moves, we will always have something - even if it's low resolution - to render any part of the tileset that becomes visible.\nWhen false, overall loading will be faster, but newly-visible parts of the tileset may initially be blank.";
constexpr const char* GENERATE_MISSING_NORMALS_DESC = "Whether to generate smooth normals when normals are missing in theoriginal Gltf.\n\nAccording to the Gltf spec: \"When normals are not specified, clientimplementations should calculate flat normals.\"\nHowever, calculating flatnormals requires duplicating vertices.\nThis option allows the gltfs to besent with explicit smooth normals when the original gltf was missingnormals.";


/**
* @brief This will be the underlying config for the tileset
* the class basically acts as a builder wrapper to provide
* UI serialization in-engine
*/
class OpaqueTilesetOptions {
public:
	OpaqueTilesetOptions() = default;
	~OpaqueTilesetOptions() = default;
	Cesium3DTilesSelection::TilesetOptions options{};

	Cesium3DTilesSelection::TilesetContentOptions contentOptions{};
};

inline void extract_properties_from_bounding_box(const CesiumGeometry::OrientedBoundingBox& box, Dictionary* refProperties, const CesiumGeoreference* georeference) {
	const Transform3D& ecefToEngineXform = georeference->get_tx_ecef_to_engine();

	Vector3 size = CesiumMathUtils::from_glm_vec3(box.getLengths());
	Vector3 center = CesiumMathUtils::from_glm_vec3(box.getCenter());
	const glm::mat3& halfAxes = box.getHalfAxes();

	const glm::dvec3& basisX = halfAxes[0];
	const glm::dvec3& basisY = halfAxes[1];
	const glm::dvec3& basisZ = halfAxes[2];
	Basis basisLocal = Basis(
		CesiumMathUtils::from_glm_vec3(basisX),
		CesiumMathUtils::from_glm_vec3(basisY),
		CesiumMathUtils::from_glm_vec3(basisZ)
	).orthonormalized();

	Transform3D xform = ecefToEngineXform * Transform3D(basisLocal, center);

	// Check if we are georeferenced with cartographic origin and substract the origin if so
	if (georeference->get_origin_type() == static_cast<int32_t>(CesiumGeoreference::OriginType::CartographicOrigin)) {
		const Vector3 relativeOrigin = ecefToEngineXform.xform(CesiumMathUtils::from_glm_vec3(georeference->get_ecef_position()));
		xform.set_origin(xform.get_origin() - relativeOrigin);
	}

	if( !refProperties->has("size") ) {
		(*refProperties)["size"] = size;
	}
	if( !refProperties->has("transform") ) {
		(*refProperties)["transform"] = xform;
	}
}

inline void draw_debug_volume_from_variant(const Cesium3DTilesSelection::BoundingVolume& boundingVariant, const Callable& callback, const CesiumGeoreference* georeference) {
	// Determine the type of bounding volume
	size_t typeIndex = boundingVariant.index();
	EBoundingType boundingType = static_cast<EBoundingType>(typeIndex + 1);
	Dictionary properties{};

	// Extract our rotation here
	const Transform3D& ecefToEngineXform = georeference->get_tx_ecef_to_engine();

	switch (boundingType) {
        case EBoundingType::Sphere:
        	{
	    		const auto& sphere = std::get<CesiumGeometry::BoundingSphere>(boundingVariant);
				Vector3 center = ecefToEngineXform.xform(CesiumMathUtils::from_glm_vec3(sphere.getCenter()));
				if (georeference->get_origin_type() == static_cast<int32_t>(CesiumGeoreference::OriginType::CartographicOrigin)) {
					const Vector3 relativeOrigin = ecefToEngineXform.xform(CesiumMathUtils::from_glm_vec3(georeference->get_ecef_position()));
					center -= relativeOrigin;
				}
				if( !properties.has("center") ){
					properties["center"] = center;
				}
				if( !properties.has("radius") ){
					properties["radius"] = sphere.getRadius();
				}
			}
			break;
        case EBoundingType::Box:
        	{
	        	const auto& box = std::get<CesiumGeometry::OrientedBoundingBox>(boundingVariant);
				extract_properties_from_bounding_box(box, &properties, georeference);
        	}
			break;
        case EBoundingType::RegionWithLooseFittingHeights:
        	{
        		const auto& boundingRegionLoose = std::get<CesiumGeospatial::BoundingRegionWithLooseFittingHeights>(boundingVariant);
        		const CesiumGeometry::OrientedBoundingBox& box = boundingRegionLoose.getBoundingRegion().getBoundingBox();
        		extract_properties_from_bounding_box(box, &properties, georeference);
        	}
        case EBoundingType::Region:
	        	{
		        	const auto& region = std::get<CesiumGeospatial::BoundingRegion>(boundingVariant);
		        	const CesiumGeometry::OrientedBoundingBox& box = region.getBoundingBox();
		        	extract_properties_from_bounding_box(box, &properties, georeference);
	        	}
        	break;
        case EBoundingType::CellVolume:
        case EBoundingType::CylinderRegion:
      	default:
      		{
				ERR_PRINT("NOT YET IMPLEMENTED");
      		}
        	break;
      		// Not identified, send in debug
    }
	
	// Call the GDScript function
	godot::Array callback_args;
	callback_args.push_back(static_cast<int32_t>(boundingType));
	callback_args.push_back(properties);
	callback.callv(callback_args);
}

Cesium3DTileset::Cesium3DTileset()
{
	this->m_initialLoadingFinished = false;
	this->m_tilesetConfig = new OpaqueTilesetOptions();
	//Set all the default values for the tileset options that are not exposed to the editor
	this->m_tilesetConfig->options.mainThreadLoadingTimeLimit = LOADING_LIMIT_SECONDS;
	this->m_tilesetConfig->options.tileCacheUnloadTimeLimit = LOADING_LIMIT_SECONDS;
	// Bake KHR_texture_transform into the UVs (the material code ignores it)
	this->m_tilesetConfig->contentOptions.applyTextureTransform = true;
	// The texture loader only handles uncompressed pixels: KTX2 textures are
	// transcoded to RGBA8 (the default targets) until compressed formats are mapped.

	this->m_tilesetConfig->options.loadErrorCallback = [=](const Cesium3DTilesSelection::TilesetLoadFailureDetails& failData) {
		ERR_PRINT(String("Failed to load a given tileset, error: ") + failData.message.c_str());
	};

	static const bool contentTypesRegistered = [] {
		Cesium3DTilesContent::registerAllTileContentTypes();
		return true;
	}();
	(void)contentTypesRegistered;
}


Cesium3DTileset::~Cesium3DTileset() {
	// Trivial, but GCC complains if this is not in the implementation file
}

void Cesium3DTileset::set_maximum_screen_space_error(real_t error)
{
	this->m_tilesetConfig->options.maximumScreenSpaceError = error;
}

real_t Cesium3DTileset::get_maximum_screen_space_error() const
{
	return this->m_tilesetConfig->options.maximumScreenSpaceError;
}

void Cesium3DTileset::set_maximum_simultaneous_tile_loads(uint32_t count)
{
	this->m_tilesetConfig->options.maximumSimultaneousTileLoads = count;
}

uint32_t Cesium3DTileset::get_maximum_simultaneous_tile_loads() const
{
	return this->m_tilesetConfig->options.maximumSimultaneousTileLoads;
}

void Cesium3DTileset::set_preload_ancestors(bool preload)
{
	this->m_tilesetConfig->options.preloadAncestors = preload;
}

bool Cesium3DTileset::get_preload_ancestors() const
{
	return this->m_tilesetConfig->options.preloadAncestors;
}

void Cesium3DTileset::set_preload_siblings(bool preload)
{
	this->m_tilesetConfig->options.preloadSiblings = preload;
}

bool Cesium3DTileset::get_preload_siblings() const
{
	return this->m_tilesetConfig->options.preloadSiblings;
}

void Cesium3DTileset::set_loading_descendant_limit(uint32_t limit)
{
	this->m_tilesetConfig->options.loadingDescendantLimit = limit;
}

uint32_t Cesium3DTileset::get_loading_descendant_limit() const
{
	return this->m_tilesetConfig->options.loadingDescendantLimit;
}

void Cesium3DTileset::set_forbid_holes(bool forbidHoles)
{
	this->m_tilesetConfig->options.forbidHoles = forbidHoles;
}

bool Cesium3DTileset::get_forbid_holes() const
{
	return this->m_tilesetConfig->options.forbidHoles;
}

void Cesium3DTileset::set_enable_frustum_culling(bool enable)
{
	this->m_tilesetConfig->options.enableFrustumCulling = enable;
}

bool Cesium3DTileset::get_enable_frustum_culling() const
{
	return this->m_tilesetConfig->options.enableFrustumCulling;
}

void Cesium3DTileset::set_enable_fog_culling(bool enable)
{
	this->m_tilesetConfig->options.enableFogCulling = enable;
}

bool Cesium3DTileset::get_enable_fog_culling() const
{
	return this->m_tilesetConfig->options.enableFogCulling;
}

void Cesium3DTileset::set_maximum_cached_megabytes(int64_t megabytes)
{
	this->m_tilesetConfig->options.maximumCachedBytes = megabytes * 1024 * 1024;
}

int64_t Cesium3DTileset::get_maximum_cached_megabytes() const
{
	return this->m_tilesetConfig->options.maximumCachedBytes / (1024 * 1024);
}

void Cesium3DTileset::set_url(const String& url)
{
	//Assert the source
	this->m_url = url;
	this->recreate_tileset();
}

const String& Cesium3DTileset::get_url() const
{
	return this->m_url;
}

void Cesium3DTileset::set_generate_missing_normals_smooth(bool shouldGenerate)
{
	this->m_tilesetConfig->contentOptions.generateMissingNormalsSmooth = shouldGenerate;
}


bool Cesium3DTileset::get_generate_missing_normals_smooth() const
{
	return this->m_tilesetConfig->contentOptions.generateMissingNormalsSmooth;
}

void Cesium3DTileset::set_ignore_khr_materials_unlit(bool ignore)
{
	this->m_ignoreKhrMaterialsUnlit = ignore;
}

bool Cesium3DTileset::get_ignore_khr_materials_unlit() const
{
	return this->m_ignoreKhrMaterialsUnlit;
}

void Cesium3DTileset::set_light_emission_scale(double scale)
{
	this->m_lightEmissionScale = scale;
	size_t kept = 0;
	for (uint64_t id : this->m_lightMaterials) {
		Material* material = Object::cast_to<Material>(ObjectDB::get_instance(ObjectID(id)));
		if (material == nullptr) {
			continue; // freed with its last tile
		}
		const double strength = material->get_meta("emissive_strength", 1.0);
		if (StandardMaterial3D* standard = Object::cast_to<StandardMaterial3D>(material)) {
			standard->set_emission_energy_multiplier(strength * scale);
		} else if (ShaderMaterial* sprite = Object::cast_to<ShaderMaterial>(material)) {
			sprite->set_shader_parameter("energy", strength * scale);
		}
		this->m_lightMaterials[kept++] = id;
	}
	this->m_lightMaterials.resize(kept);
}

double Cesium3DTileset::get_light_emission_scale() const
{
	return this->m_lightEmissionScale;
}

Ref<Shader> Cesium3DTileset::light_sprite_shader()
{
	if (this->m_lightSpriteShader.is_null()) {
		this->m_lightSpriteShader = CesiumGDModelLoader::create_light_sprite_shader();
	}
	return this->m_lightSpriteShader;
}

void Cesium3DTileset::set_light_sprites(bool enabled)
{
	this->m_lightSprites = enabled;
}

bool Cesium3DTileset::get_light_sprites() const
{
	return this->m_lightSprites;
}

void Cesium3DTileset::set_build_ray_data(bool build)
{
	this->m_buildRayData = build;
}

bool Cesium3DTileset::get_build_ray_data() const
{
	return this->m_buildRayData;
}

void Cesium3DTileset::update_ray_targets()
{
	const uint64_t frame = Engine::get_singleton()->get_process_frames();
	if (!this->m_rayTargetsDirty && frame == this->m_rayTargetsFrame) {
		return;
	}
	this->m_rayTargetsDirty = false;
	this->m_rayTargetsFrame = frame;
	this->m_rayTargets.clear();
	for (int32_t i = 0; i < this->get_child_count(); ++i) {
		// Tiles out of view are detached (despawn_tile): the children are the tiles shown now
		Cesium3DTile* tile = Object::cast_to<Cesium3DTile>(this->get_child(i));
		if (tile == nullptr || !tile->is_visible_in_tree() || !tile->get_ray_data()) {
			continue;
		}
		RayTarget target;
		target.tile = tile;
		target.id = tile->get_instance_id();
		target.data = tile->get_ray_data();
		const Transform3D local = tile->get_transform();
		target.translationOnly = local.basis == Basis();
		target.toLocal = target.translationOnly ? Transform3D(Basis(), -local.origin) : local.affine_inverse();
		this->m_rayTargets.push_back(std::move(target));
	}
}

Dictionary Cesium3DTileset::raycast(const Vector3& from, const Vector3& to, const Array& exclude)
{
	this->update_ray_targets();
	std::vector<uint64_t> excluded;
	for (int64_t i = 0; i < exclude.size(); ++i) {
		if (Object* o = exclude[i]) {
			excluded.push_back(o->get_instance_id());
		}
	}
	// Into the tileset's space once (tiles are usually only translated in it)
	const Transform3D toTileset = this->get_global_transform().affine_inverse();
	const Vector3 fromTs = toTileset.xform(from);
	const Vector3 dirTs = toTileset.xform(to) - fromTs;
	const RayTarget* bestTarget = nullptr;
	TileRayHit best;
	best.t = 1.0f;
	for (const RayTarget& target : this->m_rayTargets) {
		if (!excluded.empty() && std::find(excluded.begin(), excluded.end(), target.id) != excluded.end()) {
			continue;
		}
		const Vector3 origin = target.toLocal.xform(fromTs);
		const Vector3 direction = target.translationOnly ? dirTs : target.toLocal.basis.xform(dirTs);
		TileRayHit hit;
		// t is the same fraction of the segment in every space (affine maps)
		if (target.data->intersect(origin, direction, best.t, hit)) {
			best = hit;
			bestTarget = &target;
		}
	}
	Dictionary result;
	if (bestTarget == nullptr) {
		return result;
	}
	Cesium3DTile* tile = bestTarget->tile;
	const Basis normalBasis = tile->get_global_transform().basis.inverse().transposed();
	int32_t localSurface = -1;
	MeshInstance3D* node = tile->surface_node(best.surface, localSurface);
	result["position"] = from + (to - from) * best.t;
	result["normal"] = normalBasis.xform(best.normal).normalized();
	result["node"] = node;
	result["surface"] = localSurface;
	result["tile"] = tile;
	return result;
}

void Cesium3DTileset::set_create_physics_meshes(bool shouldCreate)
{
	this->m_createPhysicsMeshes = shouldCreate;
}

bool Cesium3DTileset::get_create_physics_meshes() const
{
	return this->m_createPhysicsMeshes;
}

void Cesium3DTileset::set_instancing_mode(int32_t mode)
{
	this->m_instancingMode = mode == INSTANCING_FLATTEN ? INSTANCING_FLATTEN : INSTANCING_MULTIMESH;
}

int32_t Cesium3DTileset::get_instancing_mode() const
{
	return this->m_instancingMode;
}

void Cesium3DTileset::set_instancing_cell_size(double size)
{
	this->m_instancingCellSize = size;
}

double Cesium3DTileset::get_instancing_cell_size() const
{
	return this->m_instancingCellSize;
}

void Cesium3DTileset::set_water_material(const Ref<Material>& material)
{
	this->m_waterMaterial = material;
}

Ref<Material> Cesium3DTileset::get_water_material() const
{
	return this->m_waterMaterial;
}

void Cesium3DTileset::ensure_tileset_loaded(bool isGeoreferenced)
{
	if (this->m_activeTileset == nullptr) {
		if (isGeoreferenced) {
			this->m_georeference->set_should_update_origin(true);
			this->m_georeference->register_tileset_to_move_origin(this);
		}
		this->load_tileset();
	}
}

void Cesium3DTileset::update_tileset(const Transform3D& cameraTransform)
{
	bool isGeoreferenced = this->is_georeferenced(&this->m_georeference);
	this->ensure_tileset_loaded(isGeoreferenced);

	//Get the camera view state
	Viewport* currentViewport = get_viewport();
	Camera3D* cam = currentViewport->get_camera_3d();

	glm::dvec3 camPos;
	if (isGeoreferenced) {
		camPos = this->m_georeference->get_ecef_position();
	}
	else {
		camPos = CesiumMathUtils::to_glm_dvec3(cameraTransform.origin);
	}

	Vector3 cameraDirectionGodot = cameraTransform.basis.get_column(Vector3::AXIS_Z);
	Vector3 cameraUp = cameraTransform.basis.get_column(Vector3::AXIS_Y);
	glm::dvec3 cameraDirection = glm::normalize(CesiumMathUtils::to_glm_dvec3(-cameraDirectionGodot));


	Vector2 viewportSize;
	#if defined(CESIUM_GD_EXT)
	viewportSize = currentViewport->get_visible_rect().get_size();
	#elif defined(CESIUM_GD_MODULE)
	viewportSize = currentViewport->get_camera_rect_size();
	#endif
	
	Vector2 aspectRatioV = viewportSize;
	real_t aspectRatioF = aspectRatioV.x / aspectRatioV.y;

	double verticalFOV = Math::deg_to_rad(cam->get_fov());
	double horizontalFOV = 2 * Math::atan(aspectRatioF * Math::tan(verticalFOV * 0.5));
	Cesium3DTilesSelection::ViewState currentViewState = Cesium3DTilesSelection::ViewState(
		camPos,
		cameraDirection,
		CesiumMathUtils::to_glm_dvec3(cameraUp),
		CesiumMathUtils::to_glm_vec2(viewportSize),
		horizontalFOV,
		verticalFOV
	);
	this->select_tiles({ currentViewState });
}

void Cesium3DTileset::update_tileset_views(const Array& cameras)
{
	bool isGeoreferenced = this->is_georeferenced(&this->m_georeference);
	std::vector<Cesium3DTilesSelection::ViewState> views;
	views.reserve(cameras.size());
	for (int64_t i = 0; i < cameras.size(); i++) {
		Camera3D* cam = Object::cast_to<Camera3D>(cameras[i].operator Object*());
		if (cam == nullptr || !cam->is_inside_tree() || cam->get_viewport() == nullptr) {
			continue;
		}
		Vector2 viewportSize = cam->get_viewport()->get_visible_rect().get_size();
		if (viewportSize.x < 1.0 || viewportSize.y < 1.0) {
			continue;
		}
		const Transform3D camTransform = cam->get_global_transform();
		const Basis camBasis = camTransform.basis.orthonormalized();
		glm::dvec3 position;
		glm::dvec3 direction;
		glm::dvec3 up;
		if (isGeoreferenced) {
			// The georeference only rotates (and scales) the engine frame: engine (0, 0, 0) is
			// the origin's ECEF position. Add the camera's offset in double precision, so
			// cameras away from the origin keep millimetre accuracy.
			const Basis engineToEcef = this->m_georeference->get_tx_engine_to_ecef().basis;
			position = this->m_georeference->get_ecef_position() + CesiumMathUtils::to_glm_dvec3(engineToEcef.xform(camTransform.origin));
			direction = glm::normalize(CesiumMathUtils::to_glm_dvec3(engineToEcef.xform(-camBasis.get_column(Vector3::AXIS_Z))));
			up = glm::normalize(CesiumMathUtils::to_glm_dvec3(engineToEcef.xform(camBasis.get_column(Vector3::AXIS_Y))));
		}
		else {
			position = CesiumMathUtils::to_glm_dvec3(camTransform.origin);
			direction = glm::normalize(CesiumMathUtils::to_glm_dvec3(-camBasis.get_column(Vector3::AXIS_Z)));
			up = glm::normalize(CesiumMathUtils::to_glm_dvec3(camBasis.get_column(Vector3::AXIS_Y)));
		}

		// The frustum extents at unit distance, read from the camera's own projection: covers
		// perspective (either keep-aspect mode) and off-axis frustum cameras alike.
		const Projection projection = cam->get_camera_projection();
		const double p00 = projection.columns[0].x;
		const double p11 = projection.columns[1].y;
		const double p20 = projection.columns[2].x;
		const double p21 = projection.columns[2].y;
		const glm::dmat4 viewMatrix = CesiumGeometry::Transforms::createViewMatrix(position, direction, up);
		glm::dmat4 projectionMatrix;
		if (cam->get_projection() == Camera3D::PROJECTION_ORTHOGONAL) {
			const double halfW = 1.0 / p00;
			const double halfH = 1.0 / p11;
			const double cx = -projection.columns[3].x * halfW;
			const double cy = -projection.columns[3].y * halfH;
			projectionMatrix = CesiumGeometry::Transforms::createOrthographicMatrix(
					cx - halfW, cx + halfW, cy - halfH, cy + halfH, 1.0, std::numeric_limits<double>::infinity());
		}
		else {
			const double halfW = 1.0 / p00;
			const double halfH = 1.0 / p11;
			const double cx = p20 * halfW;
			const double cy = p21 * halfH;
			projectionMatrix = CesiumGeometry::Transforms::createPerspectiveMatrix(
					cx - halfW, cx + halfW, cy - halfH, cy + halfH, 1.0, std::numeric_limits<double>::infinity());
		}
		views.emplace_back(viewMatrix, projectionMatrix, glm::dvec2(viewportSize.x, viewportSize.y));
	}
	if (views.empty()) {
		return;
	}
	this->ensure_tileset_loaded(isGeoreferenced);
	this->select_tiles(views);
}

void Cesium3DTileset::select_tiles(const std::vector<Cesium3DTilesSelection::ViewState>& views)
{
	if (this->m_activeTileset == nullptr) {
		return;
	}
	auto start = std::chrono::steady_clock::now();
	const Cesium3DTilesSelection::ViewUpdateResult& updateResult = this->m_activeTileset->updateViewGroup(this->m_activeTileset->getDefaultViewGroup(), views);
	this->m_frameStats.viewMs = ms_since(start);
	start = std::chrono::steady_clock::now();
	this->m_pendingStats = FrameStats();
	this->m_activeTileset->loadTiles();
	this->m_frameStats.loadMs = ms_since(start);
	this->m_frameStats.tilesCreated = this->m_pendingStats.tilesCreated;
	this->m_frameStats.createMs = this->m_pendingStats.createMs;
	this->m_frameStats.meshMs = this->m_pendingStats.meshMs;
	this->m_frameStats.multimeshMs = this->m_pendingStats.multimeshMs;
	this->m_frameStats.collisionMs = this->m_pendingStats.collisionMs;
	this->m_frameStats.maxTileMs = this->m_pendingStats.maxTileMs;
	this->m_frameStats.tilesRendered = static_cast<int64_t>(updateResult.tilesToRenderThisFrame.size());
	this->m_frameStats.loadQueue = static_cast<int64_t>(updateResult.workerThreadTileLoadQueueLength + updateResult.mainThreadTileLoadQueueLength);
	start = std::chrono::steady_clock::now();

	// With --verbose, report what the traversal did whenever it changes. Explains
	// "tiles 0 / 0" (e.g. camera too far away for anything to be selected).
	const uint32_t rendered = static_cast<uint32_t>(updateResult.tilesToRenderThisFrame.size());
	if (rendered != m_lastStats[0] || updateResult.tilesVisited != m_lastStats[1] || updateResult.tilesCulled != m_lastStats[2]) {
		m_lastStats[0] = rendered;
		m_lastStats[1] = updateResult.tilesVisited;
		m_lastStats[2] = updateResult.tilesCulled;
		print_verbose(String("[Cesium3DTileset] ") + get_name() + ": render " + String::num_int64(rendered) +
				", visited " + String::num_int64(updateResult.tilesVisited) +
				", culled " + String::num_int64(updateResult.tilesCulled) +
				", load queue " + String::num_int64(updateResult.workerThreadTileLoadQueueLength + updateResult.mainThreadTileLoadQueueLength));
	}

	// Only tiles new to the render list need their node shown; with thousands of tiles selected, touching every
	// node every frame cost several ms. A per-tile callback or debug volumes still need every tile.
	const bool everyTile = !this->m_forEachTileFunction.is_null() || !this->m_debugVolumesFunction.is_null();
	this->m_shownScratch.clear();
	for (CesiumUtility::IntrusivePointer<const Cesium3DTilesSelection::Tile> tile : updateResult.tilesToRenderThisFrame) {
		const Cesium3DTilesSelection::Tile* key = tile.get();
		if (!everyTile && this->m_shownTiles.count(key) != 0) {
			this->m_shownScratch.insert(key);
		}
		else if (this->render_tile_as_node(*tile)) {
			this->m_shownScratch.insert(key);
		}
	}
	std::swap(this->m_shownTiles, this->m_shownScratch);
	for (CesiumUtility::IntrusivePointer<const Cesium3DTilesSelection::Tile> tile : updateResult.tilesFadingOut) {
		despawn_tile(*tile);
	}
	this->m_frameStats.nodesMs = ms_since(start);
	this->m_rayTargetsDirty = true;
}

Dictionary Cesium3DTileset::get_frame_stats() const {
	Dictionary stats;
	stats["view_ms"] = this->m_frameStats.viewMs;
	stats["load_ms"] = this->m_frameStats.loadMs;
	stats["create_ms"] = this->m_frameStats.createMs;
	stats["create_mesh_ms"] = this->m_frameStats.meshMs;
	stats["create_multimesh_ms"] = this->m_frameStats.multimeshMs;
	stats["create_collision_ms"] = this->m_frameStats.collisionMs;
	stats["create_max_tile_ms"] = this->m_frameStats.maxTileMs;
	stats["nodes_ms"] = this->m_frameStats.nodesMs;
	stats["origin_ms"] = this->m_frameStats.originMs;
	stats["tiles_rendered"] = this->m_frameStats.tilesRendered;
	stats["tiles_created"] = this->m_frameStats.tilesCreated;
	stats["load_queue"] = this->m_frameStats.loadQueue;
	stats["tile_nodes"] = this->get_child_count();
	return stats;
}

void Cesium3DTileset::count_tile_created(double milliseconds, double meshMs, double multimeshMs, double collisionMs) {
	this->m_pendingStats.tilesCreated++;
	this->m_pendingStats.createMs += milliseconds;
	this->m_pendingStats.meshMs += meshMs;
	this->m_pendingStats.multimeshMs += multimeshMs;
	this->m_pendingStats.collisionMs += collisionMs;
	this->m_pendingStats.maxTileMs = std::max(this->m_pendingStats.maxTileMs, milliseconds);
}

void Cesium3DTileset::set_debug_boundig_volumes_func(const Callable& onTileDrawn) {
	this->m_debugVolumesFunction = onTileDrawn;
}

bool Cesium3DTileset::is_initial_loading_finished() const
{
	return this->m_initialLoadingFinished;
}

void Cesium3DTileset::free_tile(Cesium3DTile* tileInstance, uint64_t tileHash) {
	this->m_rayTargetsDirty = true;
	if (tileInstance == nullptr) {
		return;
	}
	// Mark for deletion and empty the slot on the hash map
	tileInstance->queue_free();
}

bool Cesium3DTileset::is_georeferenced(CesiumGeoreference** outRef) const
{
	if (this->m_georeference != nullptr) {
		*outRef = this->m_georeference;
		return this->m_georeference->get_origin_type() == static_cast<int32_t>(CesiumGeoreference::OriginType::CartographicOrigin);
	}
	//Check if the parent is of type CesiumGDGeoreference
	Node3D* parent = this->get_parent_node_3d();
	*outRef = Object::cast_to<CesiumGeoreference>(parent);
	if (*outRef == nullptr) {
		return false;
	}
	return (*outRef)->get_origin_type() == static_cast<int32_t>(CesiumGeoreference::OriginType::CartographicOrigin);
}


void Cesium3DTileset::move_origin(const glm::dvec3& ecefOrigin) {
	const auto start = std::chrono::steady_clock::now();
	// Get all tiles
	int32_t childCount = this->get_child_count();
	for(int32_t i = 0; i < childCount; i++) {
		// This applies to user meshes and 3D tiles alike
		GeoreferencedMesh* currMesh = Object::cast_to<GeoreferencedMesh>(this->get_child(i));
		if (currMesh == nullptr) {
			continue;
		}
		currMesh->apply_position_on_globe(ecefOrigin);
	}
	this->m_frameStats.originMs = ms_since(start);
	this->m_rayTargetsDirty = true;
}

void Cesium3DTileset::set_for_each_tile_func(const Callable& onTileFunc) {
	this->m_forEachTileFunction = onTileFunc;
}

void Cesium3DTileset::recreate_tileset()
{
	// NYI: Implementation of editor level rendering is pending
}

void Cesium3DTileset::load_tileset()
{	
	//Get the options to read the tileset and then load it into memory
	Cesium3DTilesSelection::TilesetOptions options = this->m_tilesetConfig->options;
	options.contentOptions = this->m_tilesetConfig->contentOptions;

	// Accepts res://, user://, file:// and absolute paths
	const String url = GodotFileAssetAccessor::normalize_local_url(this->m_url);
	if (url.is_empty()) {
		ERR_PRINT("[3D Tiles] Cesium3DTileset has no url set");
		return;
	}
	this->m_shownTiles.clear(); // the old tileset's tiles are gone
	this->m_rayTargets.clear();
	this->m_rayTargetsDirty = true;
	this->m_activeTileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
		this->create_tileset_externals(),
		url.utf8().get_data(),
		options
	);
}

Cesium3DTilesSelection::TilesetExternals Cesium3DTileset::create_tileset_externals()
{
	// Local files only (no HTTP stack, no request cache); gzip-compressed content is supported
	auto fileAccessor = std::make_shared<GodotFileAssetAccessor>();
	auto gunzipAccessor = std::make_shared<CesiumAsync::GunzipAssetAccessor>(fileAccessor);

	auto taskProcessor = ThreadPoolTaskProcessor::shared();
	CesiumAsync::AsyncSystem asyncSystem(taskProcessor);
	auto renderResourcesProvider = std::make_shared<GodotPrepareRenderResources>(this);

	Cesium3DTilesSelection::TilesetExternals result {
		gunzipAccessor,
		renderResourcesProvider,
		asyncSystem
	};
	return result;
}

bool Cesium3DTileset::render_tile_as_node(const Cesium3DTilesSelection::Tile& tile)
{
	if (tile.getState() == Cesium3DTilesSelection::TileLoadState::Failed) {
		std::string tileIdStr = Cesium3DTilesSelection::TileIdUtilities::createTileIdString(tile.getTileID());
		ERR_PRINT(String("Failed to load tile ") + tileIdStr.c_str());
		return false;
	}
	
	if (tile.getState() != Cesium3DTilesSelection::TileLoadState::Done) {
		return false;
	}

	const Cesium3DTilesSelection::TileContent& content = tile.getContent();
	const Cesium3DTilesSelection::TileRenderContent* renderContent = content.getRenderContent();
	
	if (renderContent == nullptr) {
		return false;
	}
	Cesium3DTile* foundNode = GodotPrepareRenderResources::get_tile_node(renderContent->getRenderResources());
	if (foundNode == nullptr) return false;
	
	// Tiles without collision (no triangles, or only instanced content) are still shown
	if (CollisionShape3D* shape = foundNode->get_collision_shape()) {
		shape->set_disabled(false);
	}

	if (!foundNode->is_inside_tree()) {
		size_t hash = std::visit(CesiumVariantHash{}, tile.getTileID());
		this->register_tile(foundNode, hash);
		foundNode->set_name(itos(hash));
	}
	
	if (!this->m_debugVolumesFunction.is_null()) {
		// Get the xform for the current tile rotation
		// Basis + Zero pos * ecef_engine_xform()
		draw_debug_volume_from_variant(tile.getBoundingVolume(), this->m_debugVolumesFunction, this->m_georeference);
	}

	if (!this->m_forEachTileFunction.is_null()) {
		godot::Array callback_args;
		callback_args.push_back(foundNode);
		this->m_forEachTileFunction.callv(callback_args);
	}
	
	if (!foundNode->is_visible()) {
		foundNode->show();
	}
	return true;
}

void Cesium3DTileset::despawn_tile(const Cesium3DTilesSelection::Tile& tile)
{
	if (tile.getState() != Cesium3DTilesSelection::TileLoadState::Done) {
		return;
	}
	const Cesium3DTilesSelection::TileRenderContent* renderContent = tile.getContent().getRenderContent();
	if (renderContent == nullptr) return;
	Cesium3DTile* foundNode = GodotPrepareRenderResources::get_tile_node(renderContent->getRenderResources());
	if (foundNode == nullptr) return;
	if (!foundNode->is_inside_tree()) return;
	// Detach instead of hiding: tiles cesium-native keeps cached would otherwise still be
	// re-placed on every origin shift, take part in culling, and receive the georeference's
	// transform changes (with every instanced batch under them). Leaving the tree also takes
	// the collision out of the physics space. render_tile_as_node re-adds the tile, placed
	// for the current origin.
	this->remove_child(foundNode);
}

void Cesium3DTileset::despawn_tile_deferred(const Cesium3DTilesSelection::Tile& tile)
{
}

bool Cesium3DTileset::try_get_tile_from_instance_id(const ObjectID& objectId, Cesium3DTile** outNode)
{
	*outNode = Object::cast_to<Cesium3DTile>(ObjectDB::get_instance(objectId));
	return *outNode != nullptr;
}


void Cesium3DTileset::process_tile_chunk(const std::vector<Cesium3DTilesSelection::Tile*> &tilesView, int32_t offset, int32_t size) {
	// NOTE: This function is meant to run on a worker thread
	// Given a certain buffer window for our chunk, we can access the memory and render those tiles individually
	for (int32_t i = offset; i < size; i++)
	{
		this->render_tile_as_node(*tilesView.at(i));
	}
}


void Cesium3DTileset::register_tile(Cesium3DTile *instance, size_t hash) {
	// Streamed content never gets an owner, so it is not saved into scenes
	this->add_child(instance, false);
	tileCount++;
	const bool trueOrigin = this->m_georeference == nullptr ||
			this->m_georeference->get_origin_type_raw() == CesiumGeoreference::OriginType::TrueOrigin;
	instance->apply_position_on_globe(trueOrigin ? glm::dvec3(0.0) : this->m_georeference->get_ecef_position());
}


bool Cesium3DTileset::get_show_hierarchy() const {
	return this->m_showHierarchy;
}

void Cesium3DTileset::set_show_hierarchy(bool show) {
	this->m_showHierarchy = show;
}

void Cesium3DTileset::_bind_methods()
{
#pragma region Inspector properties
	ClassDB::bind_method(D_METHOD("set_maximum_screen_space_error", "error"), &Cesium3DTileset::set_maximum_screen_space_error);
	ClassDB::bind_method(D_METHOD("get_maximum_screen_space_error"), &Cesium3DTileset::get_maximum_screen_space_error);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "maximum_screen_space_error", PROPERTY_HINT_NONE, MAXIMUM_SCREEN_SPACE_DESC), "set_maximum_screen_space_error", "get_maximum_screen_space_error");

	
	ClassDB::bind_method(D_METHOD("set_maximum_simultaneous_tile_loads", "count"), &Cesium3DTileset::set_maximum_simultaneous_tile_loads);
	ClassDB::bind_method(D_METHOD("get_maximum_simultaneous_tile_loads"), &Cesium3DTileset::get_maximum_simultaneous_tile_loads);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "maximum_simultaneous_tile_loads", PROPERTY_HINT_NONE, MAXIMUM_SIMULTANEOUS_TILE_LOADS_DESC), "set_maximum_simultaneous_tile_loads", "get_maximum_simultaneous_tile_loads");

	ClassDB::bind_method(D_METHOD("set_preload_ancestors", "preload"), &Cesium3DTileset::set_preload_ancestors);
	ClassDB::bind_method(D_METHOD("get_preload_ancestors"), &Cesium3DTileset::get_preload_ancestors);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "preload_ancestors", PROPERTY_HINT_NONE, PRELOAD_ANCESTORS_DESC), "set_preload_ancestors", "get_preload_ancestors");

	ClassDB::bind_method(D_METHOD("set_preload_siblings", "preload"), &Cesium3DTileset::set_preload_siblings);
	ClassDB::bind_method(D_METHOD("get_preload_siblings"), &Cesium3DTileset::get_preload_siblings);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "preload_siblings", PROPERTY_HINT_NONE, PRELOAD_SIBLINGS_DESC), "set_preload_siblings", "get_preload_siblings");

	ClassDB::bind_method(D_METHOD("set_loading_descendant_limit", "limit"), &Cesium3DTileset::set_loading_descendant_limit);
	ClassDB::bind_method(D_METHOD("get_loading_descendant_limit"), &Cesium3DTileset::get_loading_descendant_limit);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "loading_descendant_limit", PROPERTY_HINT_NONE, LOADING_DESCENDANT_LIMIT_DESC), "set_loading_descendant_limit", "get_loading_descendant_limit");

	ClassDB::bind_method(D_METHOD("set_forbid_holes", "forbidHoles"), &Cesium3DTileset::set_forbid_holes);
	ClassDB::bind_method(D_METHOD("get_forbid_holes"), &Cesium3DTileset::get_forbid_holes);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "forbid_holes", PROPERTY_HINT_NONE, FORBID_HOLES_DESC), "set_forbid_holes", "get_forbid_holes");

	ClassDB::bind_method(D_METHOD("set_enable_frustum_culling", "enable"), &Cesium3DTileset::set_enable_frustum_culling);
	ClassDB::bind_method(D_METHOD("get_enable_frustum_culling"), &Cesium3DTileset::get_enable_frustum_culling);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enable_frustum_culling"), "set_enable_frustum_culling", "get_enable_frustum_culling");

	ClassDB::bind_method(D_METHOD("set_enable_fog_culling", "enable"), &Cesium3DTileset::set_enable_fog_culling);
	ClassDB::bind_method(D_METHOD("get_enable_fog_culling"), &Cesium3DTileset::get_enable_fog_culling);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enable_fog_culling"), "set_enable_fog_culling", "get_enable_fog_culling");

	ClassDB::bind_method(D_METHOD("set_maximum_cached_megabytes", "megabytes"), &Cesium3DTileset::set_maximum_cached_megabytes);
	ClassDB::bind_method(D_METHOD("get_maximum_cached_megabytes"), &Cesium3DTileset::get_maximum_cached_megabytes);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "maximum_cached_megabytes"), "set_maximum_cached_megabytes", "get_maximum_cached_megabytes");

	ClassDB::bind_method(D_METHOD("set_generate_missing_normals_smooth", "shouldGenerate"), &Cesium3DTileset::set_generate_missing_normals_smooth);
	ClassDB::bind_method(D_METHOD("get_generate_missing_normals_smooth"), &Cesium3DTileset::get_generate_missing_normals_smooth);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "generate_missing_normals_smooth", PROPERTY_HINT_NONE, GENERATE_MISSING_NORMALS_DESC), "set_generate_missing_normals_smooth", "get_generate_missing_normals_smooth");

	ClassDB::bind_method(D_METHOD("set_create_physics_meshes", "shouldGenerate"), &Cesium3DTileset::set_create_physics_meshes);
	ClassDB::bind_method(D_METHOD("get_create_physics_meshes"), &Cesium3DTileset::get_create_physics_meshes);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "create_physics_meshes"), "set_create_physics_meshes", "get_create_physics_meshes");
	ClassDB::bind_method(D_METHOD("set_light_emission_scale", "scale"), &Cesium3DTileset::set_light_emission_scale);
	ClassDB::bind_method(D_METHOD("get_light_emission_scale"), &Cesium3DTileset::get_light_emission_scale);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "light_emission_scale", PROPERTY_HINT_RANGE, "0,100,0.1,or_greater"), "set_light_emission_scale", "get_light_emission_scale");
	ClassDB::bind_method(D_METHOD("set_light_sprites", "enabled"), &Cesium3DTileset::set_light_sprites);
	ClassDB::bind_method(D_METHOD("get_light_sprites"), &Cesium3DTileset::get_light_sprites);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "light_sprites"), "set_light_sprites", "get_light_sprites");
	ClassDB::bind_method(D_METHOD("set_build_ray_data", "build"), &Cesium3DTileset::set_build_ray_data);
	ClassDB::bind_method(D_METHOD("get_build_ray_data"), &Cesium3DTileset::get_build_ray_data);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "build_ray_data"), "set_build_ray_data", "get_build_ray_data");
	ClassDB::bind_method(D_METHOD("raycast", "from", "to", "exclude"), &Cesium3DTileset::raycast, DEFVAL(Array()));

	ClassDB::bind_method(D_METHOD("set_ignore_khr_materials_unlit", "ignore"), &Cesium3DTileset::set_ignore_khr_materials_unlit);
	ClassDB::bind_method(D_METHOD("get_ignore_khr_materials_unlit"), &Cesium3DTileset::get_ignore_khr_materials_unlit);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "ignore_khr_materials_unlit", PROPERTY_HINT_NONE, "Light materials marked unlit (photo-textured terrain, photogrammetry) so they follow the sun and a day/night cycle. Combine with generate_missing_normals_smooth."), "set_ignore_khr_materials_unlit", "get_ignore_khr_materials_unlit");

	ClassDB::bind_method(D_METHOD("set_instancing_mode", "mode"), &Cesium3DTileset::set_instancing_mode);
	ClassDB::bind_method(D_METHOD("get_instancing_mode"), &Cesium3DTileset::get_instancing_mode);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "instancing_mode", PROPERTY_HINT_ENUM, "MultiMesh,Flatten"), "set_instancing_mode", "get_instancing_mode");

	ClassDB::bind_method(D_METHOD("set_instancing_cell_size", "size"), &Cesium3DTileset::set_instancing_cell_size);
	ClassDB::bind_method(D_METHOD("get_instancing_cell_size"), &Cesium3DTileset::get_instancing_cell_size);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "instancing_cell_size", PROPERTY_HINT_RANGE, "0,1000,1,or_greater,suffix:m"), "set_instancing_cell_size", "get_instancing_cell_size");

	ClassDB::bind_method(D_METHOD("set_water_material", "material"), &Cesium3DTileset::set_water_material);
	ClassDB::bind_method(D_METHOD("get_water_material"), &Cesium3DTileset::get_water_material);
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "water_material", PROPERTY_HINT_RESOURCE_TYPE, "ShaderMaterial,BaseMaterial3D"), "set_water_material", "get_water_material");

	ClassDB::bind_method(D_METHOD("set_url", URL_P_NAME), &Cesium3DTileset::set_url);
	
	ClassDB::bind_method(D_METHOD("get_url"), &Cesium3DTileset::get_url);
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "url", PROPERTY_HINT_GLOBAL_FILE, "*.json"), "set_url", "get_url");

	ClassDB::bind_method(D_METHOD("set_show_hierarchy", "showHierarchy"), &Cesium3DTileset::set_show_hierarchy);
	ClassDB::bind_method(D_METHOD("get_show_hierarchy"), &Cesium3DTileset::get_show_hierarchy);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "show_hierarchy"), "set_show_hierarchy", "get_show_hierarchy");
	
#pragma endregion

#pragma region Public methods
	ClassDB::bind_method(D_METHOD("is_initial_loading_finished"), &Cesium3DTileset::is_initial_loading_finished);
	ClassDB::bind_method(D_METHOD("update_tileset", "camera_transform"), &Cesium3DTileset::update_tileset);
	ClassDB::bind_method(D_METHOD("update_tileset_views", "cameras"), &Cesium3DTileset::update_tileset_views);
	ClassDB::bind_method(D_METHOD("get_frame_stats"), &Cesium3DTileset::get_frame_stats);
	ClassDB::bind_method(D_METHOD("set_debug_bounding_volumes_func", "onTileDrawn"), &Cesium3DTileset::set_debug_boundig_volumes_func);
	ClassDB::bind_method(D_METHOD("free_tile"), &Cesium3DTileset::free_tile);
	ClassDB::bind_method(D_METHOD("set_for_each_tile_func", "onTileFunc"), &Cesium3DTileset::set_for_each_tile_func);
#pragma endregion

	ClassDB::bind_integer_constant(get_class_static(), "BoundingType", "Box", static_cast<int32_t>(EBoundingType::Box));
	ClassDB::bind_integer_constant(get_class_static(), "BoundingType", "CellVolume", static_cast<int32_t>(EBoundingType::CellVolume));
	ClassDB::bind_integer_constant(get_class_static(), "BoundingType", "CylinderRegion", static_cast<int32_t>(EBoundingType::CylinderRegion));
	ClassDB::bind_integer_constant(get_class_static(), "BoundingType", "Region", static_cast<int32_t>(EBoundingType::Region));
	ClassDB::bind_integer_constant(get_class_static(), "BoundingType", "RegionWithLooseFittingHeights", static_cast<int32_t>(EBoundingType::RegionWithLooseFittingHeights));
	ClassDB::bind_integer_constant(get_class_static(), "BoundingType", "Sphere", static_cast<int32_t>(EBoundingType::Sphere));
	ClassDB::bind_integer_constant(get_class_static(), "InstancingMode", "INSTANCING_MULTIMESH", INSTANCING_MULTIMESH);
	ClassDB::bind_integer_constant(get_class_static(), "InstancingMode", "INSTANCING_FLATTEN", INSTANCING_FLATTEN);

}

CesiumGeoreference* Cesium3DTileset::get_georeference_node() const {
	return this->m_georeference;
}

void Cesium3DTileset::_enter_tree() {
	this->m_georeference = nullptr;
	this->is_georeferenced(&this->m_georeference);
	// Tileset space is ECEF-aligned (tiles are ECEF offsets from the origin) and the
	// georeference parent carries the rotation. Older scenes saved a +90 X rotation here.
	if (this->m_georeference != nullptr) {
		this->set_transform(Transform3D());
	}
}

PackedStringArray Cesium3DTileset::_get_configuration_warnings() const {
	PackedStringArray warnings;
	if (Object::cast_to<CesiumGeoreference>(this->get_parent_node_3d()) == nullptr) {
		warnings.push_back("Cesium3DTileset must be a child of a CesiumGeoreference.");
	}
	if (this->m_url.strip_edges().is_empty()) {
		warnings.push_back("Set \"url\" to a local tileset.json (res://, user://, or an absolute path).");
	}
	return warnings;
}
