#include "Cesium3DTile.h"
#include "CesiumGltf/Model.h"
#include "CesiumGltf/PropertyTable.h"
#include "Models/TileMetadata.h"
#include "Utils/CesiumMathUtils.h"
#include "glm/ext/vector_double3.hpp"
#include "godot_cpp/classes/collision_shape3d.hpp"
#include "godot_cpp/classes/concave_polygon_shape3d.hpp"
#include "godot_cpp/classes/mesh.hpp"
#include "godot_cpp/classes/static_body3d.hpp"
#include "godot_cpp/classes/multi_mesh_instance3d.hpp"
#include "godot_cpp/variant/node_path.hpp"
#include "godot_cpp/core/error_macros.hpp"
#include "godot_cpp/variant/packed_vector3_array.hpp"
#include "godot_cpp/variant/vector3.hpp"
#include "godot_cpp/classes/mesh.hpp"
#include "CesiumGltf/PropertyTableView.h"
#include "CesiumGltf/Model.h"
#include <cstdint>
#include <vector>


void Cesium3DTile::_ready() {
	// Override to delete behavior
}

void Cesium3DTile::generate_tile_collision() {
	Ref<ConcavePolygonShape3D> shape = this->create_trimesh_shape_inverse_winding();
	if (shape.is_valid()) {
		this->generate_tile_collision_from_faces(shape->get_faces());
	}
}

void Cesium3DTile::generate_tile_collision_from_faces(const PackedVector3Array& faces) {
	if (faces.is_empty()) {
		return; // nothing to collide with (no mesh, or no triangles)
	}
	this->add_collision_faces(faces);
}

void Cesium3DTile::add_collision_faces(const PackedVector3Array& faces) {
	if (faces.is_empty()) {
		return;
	}
	StaticBody3D* staticBody = nullptr;
	for (int32_t i = 0; i < this->get_child_count() && staticBody == nullptr; ++i) {
		staticBody = Object::cast_to<StaticBody3D>(this->get_child(i));
	}
	if (staticBody == nullptr) {
		staticBody = memnew(StaticBody3D);
		staticBody->set_name(String(this->get_name()) + "_col");
		this->add_child(staticBody, true);
		if (Node* owner = this->get_owner()) {
			staticBody->set_owner(owner);
		}
	}
	Ref<ConcavePolygonShape3D> shape;
	shape.instantiate();
	// Both sides solid (the faces are wound downwards). Set before the faces: changing it later rebuilds the
	// shape (its BVH: ~130 ms for 180k triangles) a second time.
	shape->set_backface_collision_enabled(true);
	shape->set_faces(faces);
	CollisionShape3D* shapeNode = memnew(CollisionShape3D);
	shapeNode->set_shape(shape);
	staticBody->add_child(shapeNode, true);
	if (Node* owner = this->get_owner()) {
		shapeNode->set_owner(owner);
	}
}

PackedVector3Array Cesium3DTile::get_ray_faces() const {
	return this->m_rayData ? this->m_rayData->get_faces() : PackedVector3Array();
}

MeshInstance3D* Cesium3DTile::surface_node(int32_t surface, int32_t& localSurface) {
	constexpr int32_t SURFACES_PER_MESH = 256; // as CesiumGDModelLoader::create_tile_meshes splits them
	localSurface = surface % SURFACES_PER_MESH;
	int32_t extra = surface / SURFACES_PER_MESH;
	if (surface < 0 || extra == 0) {
		return this;
	}
	for (int32_t i = 0; i < this->get_child_count(); ++i) {
		MeshInstance3D* child = Object::cast_to<MeshInstance3D>(this->get_child(i));
		if (child != nullptr && --extra == 0) {
			return child;
		}
	}
	localSurface = -1;
	return this;
}

void Cesium3DTile::add_metadata(const CesiumGltf::Model* model, const CesiumGltf::ExtensionModelExtStructuralMetadata* metadata) {
	if (metadata == nullptr) return;
	const std::vector<CesiumGltf::PropertyTable>& tables = metadata->propertyTables;

	// Reserve our own copy of the data tables
	this->m_metadata.init(tables.size());	

	for (size_t i = 0; i < tables.size(); i++) {
		const CesiumGltf::PropertyTable& table = tables[i];	
		CesiumGltf::PropertyTableView view(*model, table);
		if (view.status() != CesiumGltf::PropertyTableViewStatus::Valid) {
			// TODO: Save it but mark it as failed to load
			continue;
		}
		// Initialize the dictionary
		this->m_metadata.add_table(view);
		
	}
}

Ref<ConcavePolygonShape3D> Cesium3DTile::create_trimesh_shape_inverse_winding()  {
	// Tiles with only instanced content have no mesh
	if (this->get_mesh().is_null()) {
		return Ref<ConcavePolygonShape3D>();
	}
	const auto& faces = this->get_mesh()->get_faces();
	if (faces.size() == 0) {
		return Ref<ConcavePolygonShape3D>();
	}

	PackedVector3Array facePoints;
	facePoints.resize(faces.size());

	for (int i = 0; i < facePoints.size(); i += 3) {
		// Let's reverse it
		facePoints[i]     = faces[i + 2];
		facePoints[i + 1] = faces[i + 1];
		facePoints[i + 2] = faces[i];
	}

	Ref<ConcavePolygonShape3D> shape = memnew(ConcavePolygonShape3D);
	shape->set_faces(facePoints);
	return shape;
}

Node* Cesium3DTile::create_collision_node_custom_trimesh() {
	Ref<ConcavePolygonShape3D> shape = this->create_trimesh_shape_inverse_winding();
	if (shape.is_null()) {
		return nullptr;
	}
	
	StaticBody3D* staticBody = memnew(StaticBody3D);
	CollisionShape3D* collisionShape = memnew(CollisionShape3D);

	collisionShape->set_shape(shape);
	staticBody->add_child(collisionShape, true);
	return staticBody;
}

const Dictionary& Cesium3DTile::get_metadata_table(int32_t index) const {
	return this->m_metadata.get_table(index);
}

int32_t Cesium3DTile::get_table_count() const {
	return this->m_metadata.get_table_count();
}

const Dictionary& Cesium3DTile::get_structural_metadata() const {
	return this->m_metadata.get_table(0);
}

CollisionShape3D* Cesium3DTile::get_collision_shape() const {
	for (int32_t i = 0; i < this->get_child_count(); ++i) {
		StaticBody3D* body = Object::cast_to<StaticBody3D>(this->get_child(i));
		if (body == nullptr) {
			continue;
		}
		for (int32_t j = 0; j < body->get_child_count(); ++j) {
			if (CollisionShape3D* shape = Object::cast_to<CollisionShape3D>(body->get_child(j))) {
				return shape;
			}
		}
	}
	return nullptr;
}

TypedArray<MultiMeshInstance3D> Cesium3DTile::get_instanced_batches() const {
	TypedArray<MultiMeshInstance3D> result;
	Node* batches = this->get_node_or_null(NodePath(INSTANCED_BATCHES_NODE_NAME));
	if (batches == nullptr) {
		return result;
	}
	for (int32_t i = 0; i < batches->get_child_count(); ++i) {
		if (MultiMeshInstance3D* batch = Object::cast_to<MultiMeshInstance3D>(batches->get_child(i))) {
			result.push_back(batch);
		}
	}
	return result;
}

void Cesium3DTile::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_metadata_table", "index"), &Cesium3DTile::get_metadata_table);
    ClassDB::bind_method(D_METHOD("get_table_count"), &Cesium3DTile::get_table_count);
    ClassDB::bind_method(D_METHOD("generate_tile_collision"), &Cesium3DTile::generate_tile_collision);
	ClassDB::bind_method(D_METHOD("get_structural_metadata"), &Cesium3DTile::get_structural_metadata);
	ClassDB::bind_method(D_METHOD("get_instanced_batches"), &Cesium3DTile::get_instanced_batches);
	ClassDB::bind_method(D_METHOD("get_ray_faces"), &Cesium3DTile::get_ray_faces);
}
