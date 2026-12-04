#include "GodotPrepareRenderResources.h"
#include "CesiumGltf/ImageAsset.h"
#include "CesiumGltfReader/ImageDecoder.h"
#include "Models/Cesium3DTile.h"
#include "Models/CesiumGlobe.h"
#include "Utils/CesiumVariantHash.h"
#include "error_names.hpp"
#include "glm/ext/vector_double3.hpp"
#include "glm/fwd.hpp"
#include "godot_cpp/core/error_macros.hpp"
#include <godot_cpp/core/object.hpp>
#include <chrono>
#include <memory>

#if defined(CESIUM_GD_EXT)
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#elif defined(CESIUM_GD_MODULE)
#include "scene/3d/mesh_instance_3d.h"
using namespace godot;
#endif

#include "CesiumAsync/AsyncSystem.h"
#include "Cesium3DTilesSelection/Tile.h"
#include "../CesiumGDModelLoader.h"
#include "../Utils/CesiumGDTextureLoader.h"
#include "CesiumRasterOverlays/RasterOverlayTile.h"
#include "CesiumRasterOverlays/RasterOverlay.h"
#include "../Utils/CesiumMathUtils.h"
#include "CesiumGltf/Node.h"
#include "CesiumGltf/ExtensionModelExtStructuralMetadata.h"
#include <glm/gtc/quaternion.hpp>
#include "../Models/CesiumGDTileset.h"

using namespace CesiumAsync;
using namespace Cesium3DTilesSelection;

Cesium3DTile* GodotPrepareRenderResources::get_tile_node(const void* renderResources)
{
	if (renderResources == nullptr) {
		return nullptr;
	}
	const auto* resources = static_cast<const TileRenderResources*>(renderResources);
	return Object::cast_to<Cesium3DTile>(ObjectDB::get_instance(resources->nodeId));
}

CesiumAsync::Future<Cesium3DTilesSelection::TileLoadResultAndRenderResources> GodotPrepareRenderResources::prepareInLoadThread(const CesiumAsync::AsyncSystem& asyncSystem, Cesium3DTilesSelection::TileLoadResult&& tileLoadResult, const glm::dmat4& transform, const std::any& rendererOptions)
{
	// Runs on a worker thread: build plain vertex/image data only. Nodes and
	// GPU resources are created in prepareInMainThread.
	const CesiumGltf::Model* model = std::get_if<CesiumGltf::Model>(&tileLoadResult.contentKind);
	void* loadResult = nullptr;
	if (model != nullptr) {
		TileBuildOptions options;
		options.instancing = this->m_tileset->get_instancing_mode() == Cesium3DTileset::INSTANCING_MULTIMESH;
		options.cellSize = this->m_tileset->get_instancing_cell_size();
		options.cache = &this->m_cache;
		options.collisionFaces = this->m_tileset->get_create_physics_meshes();
		options.rayData = this->m_tileset->get_build_ray_data();
		options.lightSprites = this->m_tileset->get_light_sprites();
		std::unique_ptr<TileBuildData> data = CesiumGDModelLoader::build_tile_data(*model, transform, options);
		loadResult = data.release();
	}
	return asyncSystem.createResolvedFuture(TileLoadResultAndRenderResources{ std::move(tileLoadResult), loadResult });
}

void* GodotPrepareRenderResources::prepareInMainThread(Tile& tile, void* pLoadThreadResult)
{
	if (pLoadThreadResult == nullptr) {
		return nullptr;
	}
	std::unique_ptr<TileBuildData> data(static_cast<TileBuildData*>(pLoadThreadResult));
	const auto start = std::chrono::steady_clock::now();
	auto ms_since = [](std::chrono::steady_clock::time_point t) {
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
	};
	struct Report {
		Cesium3DTileset* tileset;
		std::chrono::steady_clock::time_point start;
		double meshMs = 0.0, multimeshMs = 0.0, collisionMs = 0.0;
		~Report() { tileset->count_tile_created(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), meshMs, multimeshMs, collisionMs); }
	} report{ this->m_tileset, start };

	auto resources = std::make_unique<TileRenderResources>();
	TileMaterialOptions materialOptions;
	materialOptions.ignoreUnlit = this->m_tileset->get_ignore_khr_materials_unlit();
	materialOptions.waterMaterial = this->m_tileset->get_water_material();
	materialOptions.lightEmissionScale = static_cast<float>(this->m_tileset->get_light_emission_scale());
	materialOptions.lightMaterials = &this->m_tileset->light_materials();
	materialOptions.lightSpriteShader = this->m_tileset->light_sprite_shader();
	auto t = std::chrono::steady_clock::now();
	std::vector<Ref<ArrayMesh>> meshes = CesiumGDModelLoader::create_tile_meshes(*data, materialOptions, this->m_cache, resources->cacheKeys);
	report.meshMs = ms_since(t);
	t = std::chrono::steady_clock::now();
	std::vector<bool> multimeshShadows;
	std::vector<Ref<MultiMesh>> multimeshes = CesiumGDModelLoader::create_instanced_multimeshes(*data, materialOptions, this->m_cache, resources->cacheKeys, &multimeshShadows);
	report.multimeshMs = ms_since(t);
	if (meshes.empty() && multimeshes.empty()) {
		for (const std::string& key : resources->cacheKeys) {
			this->m_cache.release(key);
		}
		return nullptr;
	}

	// A tile with only instanced content keeps a null mesh
	Cesium3DTile* instance = memnew(Cesium3DTile);
	instance->set_tileset_no_reparent(this->m_tileset);
	if (!meshes.empty()) {
		instance->set_mesh(meshes[0]);
	}
	const GeometryInstance3D::ShadowCastingSetting shadows = CesiumGDModelLoader::tile_mesh_casts_shadows(*data)
			? GeometryInstance3D::SHADOW_CASTING_SETTING_ON
			: GeometryInstance3D::SHADOW_CASTING_SETTING_OFF;
	instance->set_cast_shadows_setting(shadows);
	for (size_t i = 1; i < meshes.size(); ++i) {
		// Tiles with more than 256 surfaces
		MeshInstance3D* extra = memnew(MeshInstance3D);
		extra->set_mesh(meshes[i]);
		extra->set_cast_shadows_setting(shadows);
		instance->add_child(extra);
	}

	// Vertices are float offsets (in ECEF axes) from the anchor, which is kept
	// in double precision and re-applied relative to the georeference origin.
	// The tileset space is ECEF-aligned: the georeference node carries the ECEF -> engine
	// rotation (and scale), so the tile itself has an identity basis.
	instance->set_original_position(data->anchorEcef);

	instance->set_ray_data(std::move(data->rayData));
	if (this->m_tileset->get_create_physics_meshes()) {
		// From the tile mesh only: no collision for instanced content (trees)
		t = std::chrono::steady_clock::now();
		instance->generate_tile_collision_from_faces(data->collisionFaces);
		report.collisionMs = ms_since(t);
	}

	if (!multimeshes.empty()) {
		// MultiMeshInstance3D children follow the tile's position and visibility
		Node3D* batches = memnew(Node3D);
		batches->set_name(Cesium3DTile::INSTANCED_BATCHES_NODE_NAME);
		instance->add_child(batches);
		for (size_t i = 0; i < multimeshes.size(); ++i) {
			MultiMeshInstance3D* batch = memnew(MultiMeshInstance3D);
			batch->set_multimesh(multimeshes[i]);
			if (i < multimeshShadows.size() && !multimeshShadows[i]) {
				batch->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
			}
			batches->add_child(batch);
		}
	}

	const Cesium3DTilesSelection::TileRenderContent* pRenderContent = tile.getContent().getRenderContent();
	if (pRenderContent != nullptr) {
		const CesiumGltf::Model& model = pRenderContent->getModel();
		instance->add_metadata(&model, model.getExtension<CesiumGltf::ExtensionModelExtStructuralMetadata>());
	}

	resources->nodeId = instance->get_instance_id();
	return resources.release();
}

void GodotPrepareRenderResources::free(Tile& tile, void* pLoadThreadResult, void* pMainThreadResult) noexcept
{
	// Loaded but never prepared on the main thread
	delete static_cast<TileBuildData*>(pLoadThreadResult);

	if (pMainThreadResult != nullptr) {
		// The node may already be gone (e.g. freed together with the tileset)
		Cesium3DTile* instance = get_tile_node(pMainThreadResult);
		if (instance != nullptr) {
			// Tiles out of view are detached from the tree (see Cesium3DTileset::despawn_tile)
			if (instance->is_inside_tree()) {
				instance->queue_free();
			} else {
				memdelete(instance);
			}
		}
		auto* resources = static_cast<TileRenderResources*>(pMainThreadResult);
		for (const std::string& key : resources->cacheKeys) {
			this->m_cache.release(key);
		}
		delete resources;
	}
}

// Raster overlays are not supported (they only came from Cesium ion); cesium-native
// never calls these unless an overlay is added to the tileset.
void GodotPrepareRenderResources::attachRasterInMainThread(const Tile&, int32_t, const CesiumRasterOverlays::RasterOverlayTile&, void*, const glm::dvec2&, const glm::dvec2&)
{
}

void GodotPrepareRenderResources::detachRasterInMainThread(const Tile&, int32_t, const CesiumRasterOverlays::RasterOverlayTile&, void*) noexcept
{
}

void* GodotPrepareRenderResources::prepareRasterInLoadThread(CesiumGltf::ImageAsset&, const std::any&)
{
	return nullptr;
}

void* GodotPrepareRenderResources::prepareRasterInMainThread(CesiumRasterOverlays::RasterOverlayTile&, void*)
{
	return nullptr;
}

void GodotPrepareRenderResources::freeRaster(const CesiumRasterOverlays::RasterOverlayTile&, void*, void*) noexcept
{
}
