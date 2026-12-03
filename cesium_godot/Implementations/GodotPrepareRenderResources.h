#ifndef GODOT_PREPARE_RENDER_RESOURCES_H
#define GODOT_PREPARE_RENDER_RESOURCES_H

#include "Cesium3DTilesSelection/IPrepareRendererResources.h"
#include "CesiumGltf/ImageAsset.h"
#include "../Utils/TileResourceCache.h"
#include <string>
#include <vector>

class Cesium3DTileset;
class Cesium3DTile;

/// Main-thread render resources of a tile: the node is referenced by ID, so a
/// node freed early (e.g. with its tileset) never leaves a dangling pointer.
struct TileRenderResources {
	uint64_t nodeId = 0;
	/// Shared textures, materials and prototype meshes this tile uses (released in free()).
	std::vector<std::string> cacheKeys;
};

class GodotPrepareRenderResources final : public Cesium3DTilesSelection::IPrepareRendererResources {
public:
	GodotPrepareRenderResources(Cesium3DTileset* source) : m_tileset(source) {}

	/// The tile node for a tile's main-thread render resources, or nullptr.
	static Cesium3DTile* get_tile_node(const void* renderResources);

	CesiumAsync::Future<Cesium3DTilesSelection::TileLoadResultAndRenderResources> prepareInLoadThread(
	  const CesiumAsync::AsyncSystem& asyncSystem,
	  Cesium3DTilesSelection::TileLoadResult&& tileLoadResult,
	  const glm::dmat4& transform,
	  const std::any& rendererOptions) override;

	void* prepareInMainThread(Cesium3DTilesSelection::Tile& tile, void* pLoadThreadResult) override;

	void free(
		Cesium3DTilesSelection::Tile& tile,
		void* pLoadThreadResult,
		void* pMainThreadResult) noexcept override;

	void attachRasterInMainThread(
		const Cesium3DTilesSelection::Tile& tile,
		int32_t overlayTextureCoordinateID,
		const CesiumRasterOverlays::RasterOverlayTile& rasterTile,
		void* pMainThreadRendererResources,
		const glm::dvec2& translation,
		const glm::dvec2& scale) override;

	void detachRasterInMainThread(
		const Cesium3DTilesSelection::Tile& tile,
		int32_t overlayTextureCoordinateID,
		const CesiumRasterOverlays::RasterOverlayTile& rasterTile,
		void* pMainThreadRendererResources) noexcept override;


	void* prepareRasterInLoadThread(
		CesiumGltf::ImageAsset& image,
		const std::any& rendererOptions) override;

	/**
	 * @brief Further preprares a raster overlay tile.
	 *
	 * This is called after {@link prepareRasterInLoadThread}, and unlike that
	 * method, this one is called from the same thread that called
	 * {@link Tileset::updateView}.
	 *
	 * @param rasterTile The raster tile to prepare.
	 * @param pLoadThreadResult The value returned from
	 * {@link prepareRasterInLoadThread}.
	 * @returns Arbitrary data representing the result of the load process. Note
	 * that the value returned by {@link prepareRasterInLoadThread} will _not_ be
	 * automatically preserved and passed to {@link free}. If you need to free
	 * that value, do it in this method before returning. If you need that value
	 * later, add it to the object returned from this method.
	 */
	void* prepareRasterInMainThread(
		CesiumRasterOverlays::RasterOverlayTile& rasterTile,
		void* pLoadThreadResult) override;

	/**
	 * @brief Frees previously-prepared renderer resources for a raster tile.
	 *
	 * This method is always called from the thread that destroyed the
	 * {@link RasterOverlayTile}. When raster overlays are used with tilesets,
	 * this is the thread that called {@link Tileset::updateView} or deleted the
	 * tileset.
	 *
	 * @param rasterTile The tile for which to free renderer resources.
	 * @param pLoadThreadResult The result returned by
	 * {@link prepareRasterInLoadThread}. If {@link prepareRasterInMainThread}
	 * has already been called, this parameter will be `nullptr`.
	 * @param pMainThreadResult The result returned by
	 * {@link prepareRasterInMainThread}. If {@link prepareRasterInMainThread}
	 * has not yet been called, this parameter will be `nullptr`.
	 */
	void freeRaster(
		const CesiumRasterOverlays::RasterOverlayTile& rasterTile,
		void* pLoadThreadResult,
		void* pMainThreadResult) noexcept override;

private:
	Cesium3DTileset* m_tileset;
	/// Shared by every tile of the tileset; lives as long as the cesium-native
	/// tileset (which owns this object), so free() can always release into it.
	TileResourceCache m_cache;
};

#endif // !GODOT_PREPARE_RENDER_RESOURCES_H
