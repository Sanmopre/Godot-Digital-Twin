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
#include <memory>

#if defined(CESIUM_GD_EXT)
#include <godot_cpp/classes/mesh_instance3d.hpp>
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
		std::unique_ptr<TileBuildData> data = CesiumGDModelLoader::build_tile_data(*model, transform);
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

	std::vector<Ref<ArrayMesh>> meshes = CesiumGDModelLoader::create_tile_meshes(*data, this->m_tileset->get_ignore_khr_materials_unlit());
	if (meshes.empty()) {
		return nullptr;
	}

	Cesium3DTile* instance = memnew(Cesium3DTile);
	instance->set_tileset_no_reparent(this->m_tileset);
	instance->set_mesh(meshes[0]);
	for (size_t i = 1; i < meshes.size(); ++i) {
		// Tiles with more than 256 surfaces
		MeshInstance3D* extra = memnew(MeshInstance3D);
		extra->set_mesh(meshes[i]);
		instance->add_child(extra);
	}

	// Vertices are float offsets (in ECEF axes) from the anchor, which is kept
	// in double precision and re-applied relative to the georeference origin.
	// The tileset space is ECEF-aligned: the georeference node carries the ECEF -> engine
	// rotation (and scale), so the tile itself has an identity basis.
	instance->set_original_position(data->anchorEcef);

	if (this->m_tileset->get_create_physics_meshes()) {
		instance->generate_tile_collision();
	}

	const Cesium3DTilesSelection::TileRenderContent* pRenderContent = tile.getContent().getRenderContent();
	if (pRenderContent != nullptr) {
		const CesiumGltf::Model& model = pRenderContent->getModel();
		instance->add_metadata(&model, model.getExtension<CesiumGltf::ExtensionModelExtStructuralMetadata>());
	}

	return new TileRenderResources{ instance->get_instance_id() };
}

void GodotPrepareRenderResources::free(Tile& tile, void* pLoadThreadResult, void* pMainThreadResult) noexcept
{
	// Loaded but never prepared on the main thread
	delete static_cast<TileBuildData*>(pLoadThreadResult);

	if (pMainThreadResult != nullptr) {
		// The node may already be gone (e.g. freed together with the tileset)
		Cesium3DTile* instance = get_tile_node(pMainThreadResult);
		if (instance != nullptr) {
			instance->queue_free();
		}
		delete static_cast<TileRenderResources*>(pMainThreadResult);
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
