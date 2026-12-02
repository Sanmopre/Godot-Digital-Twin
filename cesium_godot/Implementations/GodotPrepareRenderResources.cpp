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

CesiumAsync::Future<Cesium3DTilesSelection::TileLoadResultAndRenderResources> GodotPrepareRenderResources::prepareInLoadThread(const CesiumAsync::AsyncSystem& asyncSystem, Cesium3DTilesSelection::TileLoadResult&& tileLoadResult, const glm::dmat4& transform, const std::any& rendererOptions)
{
	CesiumGltf::Model* model = std::get_if<CesiumGltf::Model>(&tileLoadResult.contentKind);

	if (model == nullptr) {
		return asyncSystem.createResolvedFuture(TileLoadResultAndRenderResources{ std::move(tileLoadResult), nullptr });
	}

	return asyncSystem.createFuture<TileLoadResultAndRenderResources>([=, this, tileLoadResult = std::move(tileLoadResult)](Promise<TileLoadResultAndRenderResources> p_promise) mutable {
		// Re-extract model pointer since tileLoadResult was moved
		CesiumGltf::Model* movedModel = std::get_if<CesiumGltf::Model>(&tileLoadResult.contentKind);
		if (movedModel == nullptr) {
			ERR_PRINT("Model was invalidated after move!");
			TileLoadResultAndRenderResources errorResult{ std::move(tileLoadResult), nullptr };
			p_promise.resolve(errorResult);
			return;
		}

		Error err;
		Ref<ArrayMesh> meshData = CesiumGDModelLoader::generate_meshes_from_model(*movedModel, &err);

		if (err != Error::OK) {
			String errorMsg = String("Error generating meshes for tile ") + REFLECT_ERR_NAME(err);
			ERR_PRINT(errorMsg);
			// Always resolve with nullptr - reject() crashes with LIBASYNC_NO_EXCEPTIONS
			TileLoadResultAndRenderResources errorResult{ std::move(tileLoadResult), nullptr };
			p_promise.resolve(errorResult);
			return;
		}

		Cesium3DTile* instance = memnew(Cesium3DTile);
		instance->set_mesh(meshData);

		// Check if model has nodes before accessing
		if (movedModel->nodes.empty()) {
			ERR_PRINT("Tile model has no nodes - cannot render");
			TileLoadResultAndRenderResources errorResult{ std::move(tileLoadResult), nullptr };
			p_promise.resolve(errorResult);
			return;
		}

		// Placement (full tile transform) is computed on the main thread in
		// prepareInMainThread, once the tile's transform is final.
		instance->set_tileset_no_reparent(this->m_tileset);

		if (this->m_tileset->get_create_physics_meshes()) {
			instance->generate_tile_collision();
		}

		// Metadata extraction
		const CesiumGltf::ExtensionModelExtStructuralMetadata* modelMetadata = movedModel->getExtension<CesiumGltf::ExtensionModelExtStructuralMetadata>();
		instance->add_metadata(movedModel, modelMetadata);

		TileLoadResultAndRenderResources result{
			std::move(tileLoadResult),
			static_cast<void*>(instance)
		};

		p_promise.resolve(result);

	});
}

void* GodotPrepareRenderResources::prepareInMainThread(Tile& tile, void* pLoadThreadResult)
{
	// If load thread failed, pLoadThreadResult will be nullptr
	if (pLoadThreadResult == nullptr) {
		return nullptr;
	}

	const Cesium3DTilesSelection::TileContent& content = tile.getContent();
	const Cesium3DTilesSelection::TileRenderContent* pRenderContent = content.getRenderContent();

	if (pRenderContent == nullptr) {
		return pLoadThreadResult;
	}

	const CesiumGltf::Model& model = pRenderContent->getModel();
	Cesium3DTile* instance = reinterpret_cast<Cesium3DTile*>(pLoadThreadResult);

	// engine <- ECEF <- tile <- RTC center <- glTF up axis <- glTF root node
	glm::dmat4 tileTransform = tile.getTransform();
	tileTransform = CesiumGDModelLoader::apply_rtc_center(model, tileTransform);
	tileTransform = CesiumGDModelLoader::apply_gltf_up_axis_transform(model, tileTransform);
	const glm::dmat4 fullTransform =
			CesiumMathUtils::ecef_to_engine_matrix() * tileTransform * CesiumMathUtils::gltf_root_node_transform(model);

	// Rotation/scale goes on the node (single precision is fine there), the
	// translation is kept in double and applied relative to the origin.
	Basis basis(
			CesiumMathUtils::from_glm_vec3(glm::dvec3(fullTransform[0])),
			CesiumMathUtils::from_glm_vec3(glm::dvec3(fullTransform[1])),
			CesiumMathUtils::from_glm_vec3(glm::dvec3(fullTransform[2])));
	// Basis(x, y, z) takes the axes (columns), matching glm's column vectors

	CesiumGeoreference* geoReferenceNode = nullptr;
	if (this->m_tileset->is_georeferenced(&geoReferenceNode)) {
		basis.scale(Vector3(1, 1, 1) * geoReferenceNode->get_scale_factor());
	}
	instance->set_basis(basis);
	instance->set_original_position(glm::dvec3(fullTransform[3]));
		return pLoadThreadResult;
}

void GodotPrepareRenderResources::free(Tile& tile, void* pLoadThreadResult, void* pMainThreadResult) noexcept
{
	const auto& tileId = tile.getTileID();
	uint64_t hash = static_cast<uint64_t>(std::visit(CesiumVariantHash{}, tileId));
	auto* instance = static_cast<Cesium3DTile*>(pMainThreadResult);
	this->m_tileset->call_deferred("free_tile", instance, hash);
}

void GodotPrepareRenderResources::attachRasterInMainThread(const Tile& tile, int32_t overlayTextureCoordinateID, const CesiumRasterOverlays::RasterOverlayTile& rasterTile, void* pMainThreadRendererResources, const glm::dvec2& translation, const glm::dvec2& scale)
{
	const Cesium3DTilesSelection::TileContent& content = tile.getContent();
	void* rawRenderResources = content.getRenderContent()->getRenderResources();
	auto* meshInstance = static_cast<Cesium3DTile*>(rawRenderResources);
	if (meshInstance == nullptr) return;

	Ref<ImageTexture> godotTexture = static_cast<ImageTexture*>(pMainThreadRendererResources);
	std::string key = rasterTile.getOverlay().getName();

	//Get all primitives (surfaces) in the mesh tile
	uint32_t primitiveIndex = 0;
	const CesiumGltf::Model& model = content.getRenderContent()->getModel();
	std::string overlayAttributeName = "_CESIUMOVERLAY_" + std::to_string(overlayTextureCoordinateID);

	Ref<ArrayMesh> arrayMesh = meshInstance->get_mesh();

	const Vector2 scaleFactors = CesiumMathUtils::from_glm_vec2(scale);
	const Vector2 translationOffsets = CesiumMathUtils::from_glm_vec2(translation);
	
	for (const CesiumGltf::Mesh& mesh : model.meshes) {
		for (const CesiumGltf::MeshPrimitive& primitive : mesh.primitives) {
			// We will allow this use of auto for now... for now
			auto attributeIt = primitive.attributes.find(overlayAttributeName);
			if (attributeIt == primitive.attributes.end()) {
				continue;
			}

			Array arrays = arrayMesh->surface_get_arrays(primitiveIndex);

			int32_t uvIndex = attributeIt->second;

			Ref<StandardMaterial3D> godotMaterial = memnew(StandardMaterial3D);
			const CesiumGltf::Material& mat = model.materials.at(primitive.material);
			Error err = CesiumGDModelLoader::copy_material_properties(mat, godotMaterial, model);
			godotMaterial->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, godotTexture);
			godotMaterial->set_uv1_scale(Vector3(scale.x, -scale.y, 1.0));
			godotMaterial->set_uv1_offset(Vector3(translation.x, 1 - translation.y, 1.0));
			if (err != Error::OK) {
				ERR_PRINT(String("Could not set texture for Raster Overlay, error: ") + REFLECT_ERR_NAME(err));
				continue;
			}

			//Apply the texture to the surface
			err = CesiumGDModelLoader::apply_surface_to_mesh(primitive, arrayMesh, arrays);
			if (err != Error::OK) {
				ERR_PRINT(String("Could not set texture for Raster Overlay, error: ") + REFLECT_ERR_NAME(err));
				continue;
			}

			arrayMesh->surface_set_material(primitiveIndex, godotMaterial);

			primitiveIndex++;
		}
	}
	meshInstance->set_mesh(arrayMesh);
}

void GodotPrepareRenderResources::detachRasterInMainThread(const Tile& tile, int32_t overlayTextureCoordinateID, const CesiumRasterOverlays::RasterOverlayTile& rasterTile, void* pMainThreadRendererResources) noexcept
{

}

void* GodotPrepareRenderResources::prepareRasterInLoadThread(CesiumGltf::ImageAsset& image, const std::any& rendererOptions)
{
	//I guess we just generate mip maps here (?
	CesiumGltfReader::ImageDecoder::generateMipMaps(image);
	return nullptr;
}

void* GodotPrepareRenderResources::prepareRasterInMainThread(CesiumRasterOverlays::RasterOverlayTile& rasterTile, void* pLoadThreadResult)
{
	const CesiumGltf::ImageAsset& imageCesium = *rasterTile.getImage().get();
	Ref<ImageTexture> godotTexture = CesiumGDTextureLoader::load_image_texture(imageCesium, false, true);
	godotTexture->reference();
	return static_cast<void*>(godotTexture.ptr());
}

void GodotPrepareRenderResources::freeRaster(const CesiumRasterOverlays::RasterOverlayTile& rasterTile, void* pLoadThreadResult, void* pMainThreadResult) noexcept
{
	auto* rasterMainThreadTexture = static_cast<ImageTexture*>(pMainThreadResult);
	if (rasterMainThreadTexture == nullptr) return;
	rasterMainThreadTexture->unreference();
}
