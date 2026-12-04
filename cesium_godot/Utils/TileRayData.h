#pragma once
// Ray queries against a tile's triangles without the physics server: a BVH built on the load worker, queried on the
// main thread (read-only after the build). Replaces tile collision shapes for ray-only uses (HAT/HOT), whose BVH the
// physics server builds on the main thread (~130 ms for 180k triangles, and again when the body enters the world).

#if defined(CESIUM_GD_EXT)
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
using namespace godot;
#elif defined(CESIUM_GD_MODULE)
#include "core/math/aabb.h"
#include "core/math/vector3.h"
#endif

#include <cstdint>
#include <memory>
#include <vector>

struct TileSurfaceData;

struct TileRayHit {
	float t = 0.0f;  // along the ray: origin + direction * t
	Vector3 normal;  // face normal (tile-local, unit length, either side)
	int32_t surface = -1; // drawn surface index: the k-th tile surface with vertices and indices
};

class TileRayData {
public:
	/// Triangle surfaces with vertices and indices, in the order the tile meshes add them.
	static std::shared_ptr<const TileRayData> build(const std::vector<TileSurfaceData>& surfaces);

	/// Nearest hit with t in [0, maxT] (both faces count). `direction` need not be unit length.
	bool intersect(const Vector3& origin, const Vector3& direction, float maxT, TileRayHit& hit) const;

	AABB get_bounds() const;
	/// The triangles as Mesh::get_faces gives them (3 vertices each, tile-local, the mesh's winding), in BVH order.
	PackedVector3Array get_faces() const;
	int64_t get_triangle_count() const { return static_cast<int64_t>(m_surface.size()); }
	int64_t get_memory_bytes() const;

private:
	struct Node {
		float min[3];
		float max[3];
		uint32_t first; // inner: left child (right = first + 1); leaf: first triangle
		uint32_t count; // 0 = inner node
	};
	std::vector<Vector3> m_vertices;
	std::vector<uint32_t> m_indices;  // 3 per triangle, in BVH order
	std::vector<uint16_t> m_surface;  // per triangle, in BVH order
	std::vector<Node> m_nodes;
};
