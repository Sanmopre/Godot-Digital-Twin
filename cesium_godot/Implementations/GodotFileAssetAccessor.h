#ifndef GODOT_FILE_ASSET_ACCESSOR_H
#define GODOT_FILE_ASSET_ACCESSOR_H

#include <CesiumAsync/IAssetAccessor.h>

#include <memory>
#include <string>

#if defined(CESIUM_GD_EXT)
#include <godot_cpp/variant/string.hpp>
using namespace godot;
#endif

/**
 * @brief Serves local tilesets through Godot's FileAccess and forwards every
 * other request to a fallback (network) accessor.
 *
 * Handled URL forms:
 *  - res:///path/to/tileset.json   (project files, also inside exported .pck)
 *  - user:///path/to/tileset.json  (user data dir)
 *  - file:///C:/abs/path/tileset.json or file:///abs/path/tileset.json
 *
 * Note the *three* slashes on res:/// and user:///. cesium-native resolves
 * relative content URIs with WHATWG URL rules; with "res://tiles/a.json" the
 * first path segment ("tiles") would be parsed as a host, and a tileset sitting
 * at the project root ("res://tileset.json") would resolve children as
 * "res://tileset.json/child.glb". Use normalize_local_url() to convert the
 * Godot-style path a user types into the internal form.
 */
class GodotFileAssetAccessor final : public CesiumAsync::IAssetAccessor {
public:
	explicit GodotFileAssetAccessor(std::shared_ptr<CesiumAsync::IAssetAccessor> fallback);

	CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>>
	get(const CesiumAsync::AsyncSystem& asyncSystem,
		const std::string& url,
		const std::vector<THeader>& headers = {}) override;

	CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
		const CesiumAsync::AsyncSystem& asyncSystem,
		const std::string& verb,
		const std::string& url,
		const std::vector<THeader>& headers = std::vector<THeader>(),
		const std::span<const std::byte>& contentPayload = {}) override;

	void tick() noexcept override;

	/// @brief True if the URL is served from the local file system.
	static bool is_local_url(const std::string& url);

	/**
	 * @brief Converts what a user types (res://a/b.json, user://..., C:\a\b.json,
	 * /abs/b.json, file://...) into the URL form cesium-native can resolve
	 * relative URIs against. Remote URLs are returned unchanged.
	 */
	static String normalize_local_url(const String& url);

	/// @brief Converts an internal local URL back into a path FileAccess can open.
	static String to_godot_path(const std::string& url);

private:
	std::shared_ptr<CesiumAsync::IAssetAccessor> m_fallback;
};

#endif // GODOT_FILE_ASSET_ACCESSOR_H
