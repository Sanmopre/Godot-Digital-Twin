#include "GeoreferencedNode.h"
#include "Models/CesiumGlobe.h"
#include "Utils/CesiumMathUtils.h"
#include "glm/ext/vector_double3.hpp"
#include "godot_cpp/classes/engine.hpp"
#include "godot_cpp/classes/tile_set.hpp"


void GeoreferencedMesh::_ready() {
	if (Engine::get_singleton()->is_editor_hint()) return;

	// True origin is a no-op
	if (this->get_georeference()->get_origin_type_raw() == CesiumGeoreference::OriginType::TrueOrigin) {
		return;
	}
	// The node was placed in engine space relative to the origin: anchor it in ECEF
	this->set_engine_position(this->get_global_position());
}

void GeoreferencedMesh::apply_position_on_globe(const glm::dvec3& ecefOrigin) {
	// Subtract in double, then the small offset goes to float
	this->set_position(CesiumMathUtils::from_glm_vec3(this->m_originalPosition - ecefOrigin));
}

glm::dvec3 GeoreferencedMesh::current_origin_ecef() const {
	const CesiumGeoreference* georef = this->get_georeference();
	if (georef == nullptr || georef->get_origin_type_raw() == CesiumGeoreference::OriginType::TrueOrigin) {
		return glm::dvec3(0.0);
	}
	return georef->get_ecef_position();
}

const glm::dvec3& GeoreferencedMesh::get_original_position() const {
	return this->m_originalPosition;
}

void GeoreferencedMesh::set_original_position(const glm::dvec3& ecefPosition) {
	this->m_originalPosition = ecefPosition;
}

void GeoreferencedMesh::set_engine_position(const Vector3& position) {
	// Engine position (relative to the origin) -> ECEF
	const CesiumGeoreference* georef = this->get_georeference();
	ERR_FAIL_NULL(georef);
	const Vector3 offsetEcef = georef->get_tx_engine_to_ecef().basis.xform(position);
	this->m_originalPosition = this->current_origin_ecef() + CesiumMathUtils::to_glm_dvec3(offsetEcef);
	this->apply_position_on_globe(this->current_origin_ecef());
}

void GeoreferencedMesh::set_ecef_position(const Vector3& position) {
	this->m_originalPosition = CesiumMathUtils::to_glm_dvec3(position);
	this->apply_position_on_globe(this->current_origin_ecef());
}


Vector3 GeoreferencedMesh::get_ecef_position() const {
	return CesiumMathUtils::from_glm_vec3(this->m_originalPosition);
}

void GeoreferencedMesh::set_tileset(Cesium3DTileset* tileset) {
	this->m_tileset = tileset;
}


void GeoreferencedMesh::set_tileset_no_reparent(Cesium3DTileset* tileset) {
	this->m_tileset = tileset;
}

Vector3 GeoreferencedMesh::get_engine_position() const {
	const CesiumGeoreference* georef = this->get_georeference();
	ERR_FAIL_NULL_V(georef, Vector3());
	const Vector3 offset = CesiumMathUtils::from_glm_vec3(this->m_originalPosition - this->current_origin_ecef());
	return georef->get_tx_ecef_to_engine().basis.xform(offset);
}


Cesium3DTileset* GeoreferencedMesh::get_tileset() const {
	return this->m_tileset;
}

CesiumGeoreference* GeoreferencedMesh::get_georeference() const {
	return this->m_tileset != nullptr ? this->m_tileset->get_georeference_node() : nullptr;
}


void GeoreferencedMesh::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_engine_position"), &GeoreferencedMesh::get_engine_position);
    ClassDB::bind_method(D_METHOD("set_engine_position", "position"), &GeoreferencedMesh::set_engine_position);
    ClassDB::bind_method(D_METHOD("get_ecef_position"), &GeoreferencedMesh::get_ecef_position);
    ClassDB::bind_method(D_METHOD("set_ecef_position", "position"), &GeoreferencedMesh::set_ecef_position);
    ClassDB::bind_method(D_METHOD("set_tileset", "tileset"), &GeoreferencedMesh::set_tileset);
    ClassDB::bind_method(D_METHOD("get_tileset"), &GeoreferencedMesh::get_tileset);
    ClassDB::bind_method(D_METHOD("get_georeference"), &GeoreferencedMesh::get_georeference);
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "tileset", PropertyHint::PROPERTY_HINT_NODE_TYPE, "Cesium3DTileset"), "set_tileset", "get_tileset");
}

