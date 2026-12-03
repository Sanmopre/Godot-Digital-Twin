#ifndef TILE_RESOURCE_CACHE_H
#define TILE_RESOURCE_CACHE_H

#include "CesiumGltf/ImageAsset.h"
#include "CesiumUtility/IntrusivePointer.h"

#if defined(CESIUM_GD_EXT)
#include <godot_cpp/classes/resource.hpp>
using namespace godot;
#endif

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

/// GPU resources shared by the tiles of one tileset: textures (one per decoded
/// image), materials and instanced prototype meshes. Reference counted by the tiles
/// that use them: every acquire() / insert() is matched by one release() when the
/// tile is freed, and an entry is dropped when no tile uses it any more.
///
/// acquire / insert / release run on the main thread only. is_image_cached() may be
/// called from worker threads, so the worker can skip converting an image that
/// already has a texture.
class TileResourceCache {
public:
	using ImageAssetPtr = CesiumUtility::IntrusivePointer<CesiumGltf::ImageAsset>;

	/// The cached resource for key (and one more user), or null if there is none.
	Ref<Resource> acquire(const std::string& key) {
		auto it = m_entries.find(key);
		if (it == m_entries.end()) {
			return Ref<Resource>();
		}
		it->second.users++;
		return it->second.resource;
	}

	/// Stores a resource created after acquire() missed, with one user.
	/// image keeps a texture's source image alive, so its address stays a unique
	/// identity for as long as the entry exists.
	void insert(const std::string& key, const Ref<Resource>& resource, const ImageAssetPtr& image = nullptr) {
		Entry& entry = m_entries[key];
		entry.users++;
		if (entry.resource.is_null()) {
			entry.resource = resource;
			entry.image = image;
			if (image != nullptr) {
				std::lock_guard<std::mutex> lock(m_imagesMutex);
				m_images.insert(image.get());
			}
		}
	}

	void release(const std::string& key) {
		auto it = m_entries.find(key);
		if (it == m_entries.end() || --it->second.users > 0) {
			return;
		}
		if (it->second.image != nullptr) {
			std::lock_guard<std::mutex> lock(m_imagesMutex);
			m_images.erase(it->second.image.get());
		}
		m_entries.erase(it);
	}

	/// Any thread: whether a texture for this image is cached right now. The answer
	/// can be stale by the time the tile reaches the main thread, so the main thread
	/// must still be able to create the texture itself.
	bool is_image_cached(const CesiumGltf::ImageAsset* image) const {
		std::lock_guard<std::mutex> lock(m_imagesMutex);
		return m_images.count(image) != 0;
	}

	size_t size() const { return m_entries.size(); }

private:
	struct Entry {
		Ref<Resource> resource;
		int64_t users = 0;
		ImageAssetPtr image;
	};
	std::unordered_map<std::string, Entry> m_entries;

	mutable std::mutex m_imagesMutex;
	std::unordered_set<const CesiumGltf::ImageAsset*> m_images;
};

#endif // !TILE_RESOURCE_CACHE_H
