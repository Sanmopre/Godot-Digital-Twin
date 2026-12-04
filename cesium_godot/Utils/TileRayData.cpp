#include "Utils/TileRayData.h"

#include "CesiumGDModelLoader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace {

constexpr uint32_t LEAF_TRIANGLES = 4;

struct BuildTriangle {
	Vector3 min;
	Vector3 max;
	Vector3 centroid;
};

} // namespace

std::shared_ptr<const TileRayData> TileRayData::build(const std::vector<TileSurfaceData>& surfaces) {
	auto data = std::make_shared<TileRayData>();
	std::vector<uint32_t> indices;
	std::vector<uint16_t> surfaceOf;
	int32_t drawn = 0;
	for (const TileSurfaceData& surface : surfaces) {
		if (surface.vertices.is_empty() || surface.indices.is_empty()) {
			continue; // not drawn (create_tile_meshes skips it too)
		}
		const int32_t k = drawn++;
		if (surface.primitiveType != Mesh::PRIMITIVE_TRIANGLES) {
			continue;
		}
		const uint32_t base = static_cast<uint32_t>(data->m_vertices.size());
		const Vector3* v = surface.vertices.ptr();
		data->m_vertices.insert(data->m_vertices.end(), v, v + surface.vertices.size());
		const int32_t* idx = surface.indices.ptr();
		for (int64_t i = 0; i + 2 < surface.indices.size(); i += 3) {
			indices.push_back(base + static_cast<uint32_t>(idx[i]));
			indices.push_back(base + static_cast<uint32_t>(idx[i + 1]));
			indices.push_back(base + static_cast<uint32_t>(idx[i + 2]));
			surfaceOf.push_back(static_cast<uint16_t>(std::min(k, 65535)));
		}
	}
	const uint32_t triangleCount = static_cast<uint32_t>(surfaceOf.size());
	if (triangleCount == 0) {
		return nullptr;
	}

	std::vector<BuildTriangle> tris(triangleCount);
	for (uint32_t i = 0; i < triangleCount; ++i) {
		const Vector3& a = data->m_vertices[indices[3 * i]];
		const Vector3& b = data->m_vertices[indices[3 * i + 1]];
		const Vector3& c = data->m_vertices[indices[3 * i + 2]];
		tris[i].min = a.min(b).min(c);
		tris[i].max = a.max(b).max(c);
		tris[i].centroid = (a + b + c) / 3.0f;
	}
	std::vector<uint32_t> order(triangleCount);
	std::iota(order.begin(), order.end(), 0u);

	// Median split on the longest axis of the centroids' bounds; children of a node are stored next to each other
	data->m_nodes.reserve(2 * triangleCount / LEAF_TRIANGLES + 1);
	data->m_nodes.push_back({});
	struct Task {
		uint32_t node, begin, end;
	};
	std::vector<Task> stack{ { 0, 0, triangleCount } };
	while (!stack.empty()) {
		const Task task = stack.back();
		stack.pop_back();
		Vector3 lo(INFINITY, INFINITY, INFINITY), hi(-INFINITY, -INFINITY, -INFINITY);
		Vector3 clo = lo, chi = hi;
		for (uint32_t i = task.begin; i < task.end; ++i) {
			const BuildTriangle& t = tris[order[i]];
			lo = lo.min(t.min);
			hi = hi.max(t.max);
			clo = clo.min(t.centroid);
			chi = chi.max(t.centroid);
		}
		Node& node = data->m_nodes[task.node];
		for (int a = 0; a < 3; ++a) {
			node.min[a] = lo[a];
			node.max[a] = hi[a];
		}
		const uint32_t count = task.end - task.begin;
		const Vector3 extent = chi - clo;
		const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
		if (count <= LEAF_TRIANGLES || extent[axis] <= 0.0f) {
			node.first = task.begin;
			node.count = count;
			continue;
		}
		const uint32_t mid = task.begin + count / 2;
		std::nth_element(order.begin() + task.begin, order.begin() + mid, order.begin() + task.end,
				[&](uint32_t x, uint32_t y) { return tris[x].centroid[axis] < tris[y].centroid[axis]; });
		const uint32_t left = static_cast<uint32_t>(data->m_nodes.size());
		data->m_nodes[task.node].first = left; // `node` may dangle after the push_back below
		data->m_nodes[task.node].count = 0;
		data->m_nodes.push_back({});
		data->m_nodes.push_back({});
		stack.push_back({ left, task.begin, mid });
		stack.push_back({ left + 1, mid, task.end });
	}

	data->m_indices.resize(3 * static_cast<size_t>(triangleCount));
	data->m_surface.resize(triangleCount);
	for (uint32_t i = 0; i < triangleCount; ++i) {
		const uint32_t t = order[i];
		data->m_indices[3 * i] = indices[3 * t];
		data->m_indices[3 * i + 1] = indices[3 * t + 1];
		data->m_indices[3 * i + 2] = indices[3 * t + 2];
		data->m_surface[i] = surfaceOf[t];
	}
	data->m_nodes.shrink_to_fit();
	return data;
}

bool TileRayData::intersect(const Vector3& origin, const Vector3& direction, float maxT, TileRayHit& hit) const {
	if (m_nodes.empty()) {
		return false;
	}
	const float inv[3] = { 1.0f / direction.x, 1.0f / direction.y, 1.0f / direction.z };
	const float o[3] = { origin.x, origin.y, origin.z };
	auto boxEntry = [&](const Node& n, float best) {
		float t0 = 0.0f, t1 = best;
		for (int a = 0; a < 3; ++a) {
			float n0 = (n.min[a] - o[a]) * inv[a];
			float n1 = (n.max[a] - o[a]) * inv[a];
			if (n0 > n1) {
				std::swap(n0, n1);
			}
			// NaN (0 * inf, ray in the slab's plane) compares false: keep the current bounds
			t0 = n0 > t0 ? n0 : t0;
			t1 = n1 < t1 ? n1 : t1;
			if (t0 > t1) {
				return INFINITY;
			}
		}
		return t0;
	};

	float best = maxT;
	bool found = false;
	uint32_t stack[64];
	uint32_t top = 0;
	if (boxEntry(m_nodes[0], best) == INFINITY) {
		return false;
	}
	stack[top++] = 0;
	while (top > 0) {
		const Node& node = m_nodes[stack[--top]];
		if (node.count == 0) {
			const float tl = boxEntry(m_nodes[node.first], best);
			const float tr = boxEntry(m_nodes[node.first + 1], best);
			// nearer child last, so it is visited first
			if (tl <= tr) {
				if (tr != INFINITY && top < 64) stack[top++] = node.first + 1;
				if (tl != INFINITY && top < 64) stack[top++] = node.first;
			} else {
				if (tl != INFINITY && top < 64) stack[top++] = node.first;
				if (tr != INFINITY && top < 64) stack[top++] = node.first + 1;
			}
			continue;
		}
		for (uint32_t i = node.first; i < node.first + node.count; ++i) {
			const Vector3& a = m_vertices[m_indices[3 * i]];
			const Vector3 e1 = m_vertices[m_indices[3 * i + 1]] - a;
			const Vector3 e2 = m_vertices[m_indices[3 * i + 2]] - a;
			// Moller-Trumbore, both sides
			const Vector3 p = direction.cross(e2);
			const float det = e1.dot(p);
			if (std::fabs(det) < 1e-12f) {
				continue;
			}
			const float invDet = 1.0f / det;
			const Vector3 s = origin - a;
			const float u = s.dot(p) * invDet;
			if (u < 0.0f || u > 1.0f) {
				continue;
			}
			const Vector3 q = s.cross(e1);
			const float v = direction.dot(q) * invDet;
			if (v < 0.0f || u + v > 1.0f) {
				continue;
			}
			const float t = e2.dot(q) * invDet;
			if (t < 0.0f || t > best) {
				continue;
			}
			best = t;
			found = true;
			hit.t = t;
			hit.normal = e1.cross(e2).normalized();
			hit.surface = m_surface[i];
		}
	}
	return found;
}

PackedVector3Array TileRayData::get_faces() const {
	PackedVector3Array faces;
	faces.resize(static_cast<int64_t>(m_indices.size()));
	Vector3* out = faces.ptrw();
	for (uint32_t index : m_indices) {
		*out++ = m_vertices[index];
	}
	return faces;
}

AABB TileRayData::get_bounds() const {
	if (m_nodes.empty()) {
		return AABB();
	}
	const Node& n = m_nodes[0];
	const Vector3 lo(n.min[0], n.min[1], n.min[2]);
	return AABB(lo, Vector3(n.max[0], n.max[1], n.max[2]) - lo);
}

int64_t TileRayData::get_memory_bytes() const {
	return static_cast<int64_t>(m_vertices.capacity() * sizeof(Vector3) + m_indices.capacity() * sizeof(uint32_t) +
			m_surface.capacity() * sizeof(uint16_t) + m_nodes.capacity() * sizeof(Node));
}
