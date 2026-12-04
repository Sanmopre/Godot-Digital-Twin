#ifndef CESIUM_3D_TILE
#define CESIUM_3D_TILE

#include "CesiumGltf/Model.h"
#include "Models/GeoreferencedNode.h"
#include "Models/TileMetadata.h"
#include "godot_cpp/variant/dictionary.hpp"
#include <cstdint>
#if defined(CESIUM_GD_EXT)
#include "godot_cpp/classes/mesh_instance3d.hpp"
#include "godot_cpp/classes/concave_polygon_shape3d.hpp"
#include "godot_cpp/classes/collision_shape3d.hpp"
#include "godot_cpp/classes/multi_mesh_instance3d.hpp"
#include "godot_cpp/variant/typed_array.hpp"
using namespace godot;
#endif

#include <glm/ext/vector_double3.hpp>
#include "Utils/TileRayData.h"
#include <memory>

namespace CesiumGltf {
	class Model;
	
	class ExtensionModelExtStructuralMetadata;
}

class Cesium3DTile : public GeoreferencedMesh {
	GDCLASS(Cesium3DTile, GeoreferencedMesh)
	
public:
	
	void _ready() override;
	
	void generate_tile_collision();
	/// As generate_tile_collision, from triangles already in collision winding (see TileBuildData::collisionFaces).
	void generate_tile_collision_from_faces(const PackedVector3Array& faces);
	/// Adds one concave shape with these triangles (collision winding) to the tile's static body, creating it.
	void add_collision_faces(const PackedVector3Array& faces);
	
	void add_metadata(const CesiumGltf::Model* model, const CesiumGltf::ExtensionModelExtStructuralMetadata* metadata);
	
	const Dictionary& get_metadata_table(int32_t idx) const;

	int32_t get_table_count() const;

	const Dictionary& get_structural_metadata() const;

	/// The tile's collision shape (from generate_tile_collision), or nullptr.
	CollisionShape3D* get_collision_shape() const;

	/// The MultiMeshInstance3D nodes drawing the tile's instanced content
	/// (EXT_mesh_gpu_instancing), e.g. to restyle trees: material_override on the
	/// tile itself does not reach them.
	TypedArray<MultiMeshInstance3D> get_instanced_batches() const;

	static constexpr const char* INSTANCED_BATCHES_NODE_NAME = "InstancedBatches";

	/// Ray-query data of the tile mesh (Cesium3DTileset::build_ray_data), or null.
	void set_ray_data(std::shared_ptr<const TileRayData> data) { m_rayData = std::move(data); }
	const std::shared_ptr<const TileRayData>& get_ray_data() const { return m_rayData; }
	/// The node and surface drawing drawn-surface `surface` (tiles with more than 256 surfaces have extra
	/// MeshInstance3D children). Returns the tile itself for surface < 0.
	MeshInstance3D* surface_node(int32_t surface, int32_t& localSurface);
	/// The tile mesh's triangles from its ray data (as Mesh::get_faces, without reading the mesh back from the
	/// RenderingServer), or an empty array when the tile has no ray data.
	PackedVector3Array get_ray_faces() const;
	
private:
	std::shared_ptr<const TileRayData> m_rayData;

	Ref<ConcavePolygonShape3D> create_trimesh_shape_inverse_winding();	

	Node* create_collision_node_custom_trimesh();

	TileMetadata m_metadata;
	
	glm::dvec3 m_originalPosition;

protected:

	static void _bind_methods();
	
};


#endif
