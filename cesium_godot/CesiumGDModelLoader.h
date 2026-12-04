#ifndef CESIUM_GD_MODEL_LOADER_H
#define CESIUM_GD_MODEL_LOADER_H

#include "glm/ext/matrix_double4x4.hpp"
#include <cstdint>
#if defined(CESIUM_GD_EXT)
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include "godot_cpp/classes/standard_material3d.hpp"
#include <godot_cpp/templates/vector.hpp>
using namespace godot;

namespace godot {
	class MeshInstance;
}
#elif defined(CESIUM_GD_MODULE)
#include <scene/resources/mesh.h>
class MeshInstance3D;
#endif

//Do not trust the compiler to delete this, we'll need it if REAL_T is double
#include "Utils/CesiumMathUtils.h"
#include "Utils/TileRayData.h"
#include <memory>
#include "CesiumGltf/Model.h"
#include <CesiumGltfReader/GltfReader.h>


#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <memory>
#include <string>
#include <vector>

class TileResourceCache;

/// One Godot surface: every glTF primitive (and GPU instance) that shares a
/// material and vertex layout, baked into tile-local coordinates.
struct TileSurfaceData {
	Mesh::PrimitiveType primitiveType = Mesh::PRIMITIVE_TRIANGLES;
	int32_t materialIndex = -1; // glTF material, -1 = default material
	bool hasNormals = false;
	bool hasUv0 = false;
	bool hasUv1 = false;
	bool hasColors = false;
	PackedVector3Array vertices;
	PackedVector3Array normals;
	PackedVector2Array uv0;
	PackedVector2Array uv1;
	PackedColorArray colors;
	PackedInt32Array indices;
	/// Light sprites (TileBuildOptions::lightSprites): a camera-facing quad per lamp of a light material, all four
	/// vertices at the lamp's centre, UV = the corner (0..1), UV2.x = the lamp's radius (m).
	bool lightSprites = false;
};

/// Material parameters extracted from glTF (plain data, no GPU resources).
struct TileMaterialData {
	Color albedo = Color(1, 1, 1, 1); // sRGB
	int32_t baseColorImage = -1;
	bool baseColorRepeat = true;
	float metallic = 0.0f;
	float roughness = 1.0f;
	Color emissive = Color(0, 0, 0, 1);
	int32_t emissiveImage = -1;
	bool unlit = false;
	int32_t alphaMode = 0; // 0 opaque, 1 mask, 2 blend
	float alphaCutoff = 0.5f;
	bool doubleSided = false;
	bool water = false; // glTF material extras.water == true
	/// glTF material extras.cast_shadows (default true; false for water). Flat surfaces draped on the
	/// terrain (roads, water) gain nothing from casting shadows and cost a draw per shadow cascade.
	bool castShadows = true;
	/// KHR_materials_emissive_strength (1 without it): emission beyond the [0, 1] of emissiveFactor.
	float emissiveStrength = 1.0f;
	/// glTF material extras.light == true: a light fixture (e.g. airport lights), whose emission the tileset
	/// also scales by its light_emission_scale.
	bool light = false;
};

/// How tile materials are turned into Godot materials (main thread).
struct TileMaterialOptions {
	/// Shade materials marked KHR_materials_unlit (e.g. photo-textured terrain) so a day/night cycle can light them.
	bool ignoreUnlit = false;
	/// Replaces every surface whose glTF material has extras.water == true (null = keep the glTF material).
	Ref<Material> waterMaterial;
	/// Multiplies the emission of light materials (TileMaterialData::light).
	float lightEmissionScale = 1.0f;
	/// Gets the instance ids of the light materials created, so the tileset can rescale them later.
	std::vector<uint64_t>* lightMaterials = nullptr;
	/// The light sprites' shader (CesiumGDModelLoader::create_light_sprite_shader), held by the tileset.
	Ref<Shader> lightSpriteShader;
};

/// Geometry of one glTF mesh drawn with EXT_mesh_gpu_instancing, in the mesh's
/// own frame (no instance, node or tile transform applied).
struct PrototypeData {
	/// Identity across tiles: the mesh's extras.prototype (+ prototype_version) when
	/// the tileset writes one, otherwise a hash of the baked geometry. The main thread
	/// adds the material identities to it.
	std::string key;
	std::vector<TileSurfaceData> surfaces; // materialIndex refers to TileBuildData::materials
	AABB aabb; // local bounds
};

/// The instances of one prototype that fall in one square cell of the tile. One
/// MultiMeshInstance3D each, so culling works per cell rather than per tile.
struct InstanceCell {
	int32_t prototype = -1; // index into TileBuildData::prototypes
	int32_t instanceCount = 0;
	/// 12 floats per instance, MultiMesh TRANSFORM_3D layout (3x4 row-major),
	/// relative to the tile anchor in ECEF axes.
	PackedFloat32Array transforms;
	AABB aabb; // bounds of every instance, anchor-relative
};

/// Everything needed to create a tile on the main thread. Built on a worker
/// thread from a glTF model; contains no RenderingServer resources.
struct TileBuildData {
	/// ECEF position the vertices are relative to (vertices use ECEF axes).
	glm::dvec3 anchorEcef{ 0.0 };
	std::vector<TileSurfaceData> surfaces;
	std::vector<TileMaterialData> materials; // indexed like the glTF materials
	/// Indexed like the glTF images (null if unused). Also null when the image
	/// already had a shared texture when the tile was built.
	std::vector<Ref<Image>> images;
	/// The decoded source of each used image (indexed like images). Images shared by
	/// several tiles (external files) are the same asset, so this is the texture's
	/// identity in the cache.
	std::vector<CesiumUtility::IntrusivePointer<CesiumGltf::ImageAsset>> imageAssets;
	std::vector<PrototypeData> prototypes;
	std::vector<InstanceCell> cells;
	/// Triangles of the tile mesh for its collision shape (tile-local, reversed winding: the tiles are wound
	/// the other way), when TileBuildOptions::collisionFaces is set. Built here so the main thread does not
	/// read the mesh back from the RenderingServer.
	PackedVector3Array collisionFaces;
	/// Ray-query data of the tile mesh, when TileBuildOptions::rayData is set.
	std::shared_ptr<const TileRayData> rayData;
};

struct TileBuildOptions {
	/// Draw EXT_mesh_gpu_instancing with MultiMesh (false: bake every instance into
	/// the tile mesh, as before).
	bool instancing = true;
	/// Size of the square cells instances are grouped into (m); <= 0 = one cell per
	/// prototype and tile.
	double cellSize = 96.0;
	/// Lets the worker skip converting images that already have a texture.
	const TileResourceCache* cache = nullptr;
	/// Also build TileBuildData::collisionFaces.
	bool collisionFaces = false;
	/// Also build TileBuildData::rayData.
	bool rayData = false;
	/// Adds a light sprite surface per light material surface (glTF material extras.light): one quad per lamp
	/// (connected triangles), drawn by a shader that keeps it a few pixels wide at any distance, with a glow.
	bool lightSprites = false;
};

class CesiumGDModelLoader {
public:
	/// The shader of the light sprites (TileBuildOptions::lightSprites).
	static Ref<Shader> create_light_sprite_shader();

	/// Worker thread: walks the glTF scene (node hierarchy, EXT_mesh_gpu_instancing,
	/// RTC center, up axis) and bakes every primitive into tile-local float
	/// vertices, in double precision. tileTransform is the 3D Tiles tile transform.
	static std::unique_ptr<TileBuildData> build_tile_data(const CesiumGltf::Model& model, const glm::dmat4& tileTransform, const TileBuildOptions& options = {});

	/// False when every surface of the tile mesh opts out of casting shadows (TileMaterialData::castShadows).
	static bool tile_mesh_casts_shadows(const TileBuildData& data);

	/// Main thread: creates the GPU resources. Godot meshes hold at most 256
	/// surfaces, so big tiles produce several meshes. Textures and materials come
	/// from (and are added to) the cache; every cache key used is appended to
	/// acquiredKeys, and must be released when the tile is freed.
	static std::vector<Ref<ArrayMesh>> create_tile_meshes(const TileBuildData& data, const TileMaterialOptions& options, TileResourceCache& cache, std::vector<std::string>& acquiredKeys);

	/// Main thread: one MultiMesh per instance cell, sharing the prototype meshes
	/// (cached across tiles like the textures and materials).
	/// castShadows (optional) gets, per multimesh, whether its prototype casts shadows (see TileMaterialData::castShadows).
	static std::vector<Ref<MultiMesh>> create_instanced_multimeshes(const TileBuildData& data, const TileMaterialOptions& options, TileResourceCache& cache, std::vector<std::string>& acquiredKeys, std::vector<bool>* castShadows = nullptr);

	static glm::dmat4 apply_rtc_center(const CesiumGltf::Model& gltf, const glm::dmat4x4& rootTransform);

	static glm::dmat4 apply_gltf_up_axis_transform(const CesiumGltf::Model& model, const glm::dmat4x4& rootTransform);	

	static Error parse_gltf(const String& assetPath, CesiumGltfReader::GltfReaderResult* out);

	template<class BT>
	static inline Vector<BT> get_attribute_from_primitive(const CesiumGltf::MeshPrimitive& primitive, const CesiumGltf::Model& model, const std::string_view& attributeName, std::optional<std::function<void(BT&)>> callback = std::nullopt){

		Vector<BT> resultBuffer;
		const auto& attributeIterator = primitive.attributes.find(attributeName.data());
		if (attributeIterator == primitive.attributes.end()) {
			return Vector<BT>();
		}

		const CesiumGltf::Accessor& attrAccessor = model.accessors[attributeIterator->second];
		const CesiumGltf::BufferView& attrBufferView = model.bufferViews[attrAccessor.bufferView];
		const CesiumGltf::Buffer& attBuffer = model.buffers[attrBufferView.buffer];

		const std::byte* attrbuteData = &attBuffer.cesium.data[attrBufferView.byteOffset + attrAccessor.byteOffset];
		//If we have a double precision build, we need to account that in, as models will come with single precision attributes
#ifdef REAL_T_IS_DOUBLE
		//The destination here will be a vector of floats and then we cast that to the actual type
		constexpr size_t ATTR_SIZE = sizeof(BT) / 2;
#else

		constexpr size_t ATTR_SIZE = sizeof(BT);
#endif
		const int8_t componentSize = attrAccessor.computeByteSizeOfComponent();
		const int8_t componentCount = attrAccessor.computeNumberOfComponents();

		ERR_FAIL_COND_V_MSG((componentCount * componentSize) != ATTR_SIZE, resultBuffer, String("Attribute component length does not match template argument length"));

		int64_t stride = attrBufferView.byteStride.value_or(ATTR_SIZE);

		for (size_t i = 0; i < attrAccessor.count; ++i) {
			const std::byte* data = attrbuteData + i * stride;
			BT attribute = copy_to_buffer_type<BT>(data, ATTR_SIZE);
			if (callback) {
				(*callback)(attribute);
			}
			resultBuffer.push_back(attribute);
		}

		//Correct the attribute too
		while (primitive.mode == CesiumGltf::MeshPrimitive::Mode::TRIANGLES && resultBuffer.size() % 3 != 0) {
			resultBuffer.push_back(resultBuffer.get(resultBuffer.size() - 1)); // Duplicate the last normal
		}
		return resultBuffer;
	}

	static Error copy_material_properties(const CesiumGltf::Material& cesiumMaterial, Ref<StandardMaterial3D>& godotMaterial, const CesiumGltf::Model& modelReference);

	static Error apply_surface_to_mesh(const CesiumGltf::MeshPrimitive& meshPrimitive, Ref<ArrayMesh>& meshInstance, const Array& arrays);

private:

	static constexpr Mesh::PrimitiveType cesium_to_godot_primitive_mode(int32_t mode);

	static Vector<Vector3> generate_normals(const Vector<Vector3>& vertices, const Vector<int32_t>& indices);


	#if defined(CESIUM_GD_EXT)
	static Array generate_array_mesh_ext(const Vector<Vector3>& vertices, const Vector<int32_t>& indices, const Vector<Vector3>& normals, const Vector<Vector2>& textureCoords, const Vector<Vector2>& textureCoords2);
	#endif
	
	template<class T>
	static inline T copy_to_buffer_type(const std::byte* data, size_t attributeSize) {
#ifndef REAL_T_IS_DOUBLE
		//We can just copy as usual, real_t is float
		T attribute;
		//TODO: Check if we can just reinterpret cast here
		memcpy(&attribute, data, attributeSize);
		return attribute;
#else
		if constexpr (std::is_same<T, Vector2>::value) {
			const glm::vec2* tempAttribute = reinterpret_cast<const glm::vec2*>(data);
			Vector2 attribute = CesiumMathUtils::from_glm_vec2(*tempAttribute);
			return static_cast<T>(attribute);
		}
		else if constexpr (std::is_same<T, Vector3>::value) {
			//Vec3
			const glm::vec3* tempAttribute = reinterpret_cast<const glm::vec3*>(data);
			Vector3 attribute = CesiumMathUtils::from_glm_vec3(*tempAttribute);
			return static_cast<T>(attribute);
		}
#endif
	}

	static Vector<int32_t> get_index_buffer_from_primitive(const CesiumGltf::MeshPrimitive& primitive, const CesiumGltf::Model& model, Error* error);

	static void set_colors_and_texture(const CesiumGltf::Material& cesiumMaterial, Ref<StandardMaterial3D>& godotMaterial, const CesiumGltf::Model& modelReference);

	static Error generate_normals(Vector<Vector3>* normalBuffer, const Vector<Vector3>& vertexBuffer, const Vector<int32_t>& indexBuffer, bool flip = false);
};

#endif // !CESIUM_GD_MODEL_LOADER_H
