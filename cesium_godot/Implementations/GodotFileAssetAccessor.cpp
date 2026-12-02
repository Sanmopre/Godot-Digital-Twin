#include "GodotFileAssetAccessor.h"

#include "../Models/LocalAssetRequest.h"
#include "../Models/LocalAssetResponse.h"

#include <CesiumAsync/AsyncSystem.h>

#if defined(CESIUM_GD_EXT)
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/core/error_macros.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#endif

namespace {

constexpr const char* RES_PREFIX = "res:///";
constexpr const char* USER_PREFIX = "user:///";
constexpr const char* FILE_PREFIX = "file:///";

bool starts_with(const std::string& s, const char* prefix) {
	return s.rfind(prefix, 0) == 0;
}

std::string guess_content_type(const String& path) {
	const String ext = path.get_extension().to_lower();
	if (ext == "json") return "application/json";
	if (ext == "glb") return "model/gltf-binary";
	if (ext == "gltf") return "model/gltf+json";
	if (ext == "png") return "image/png";
	if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
	if (ext == "ktx2") return "image/ktx2";
	if (ext == "webp") return "image/webp";
	return "application/octet-stream";
}

std::shared_ptr<CesiumAsync::IAssetRequest> make_response(
	const std::string& verb,
	const std::string& url,
	uint16_t status,
	const std::string& contentType,
	const PackedByteArray& data) {
	CesiumAsync::HttpHeaders headers{ { "content-type", contentType } };
	auto response = std::make_unique<LocalAssetResponse>(status, contentType, headers, data);
	return std::make_shared<LocalAssetRequest>(verb, url, headers, std::move(response));
}

std::shared_ptr<CesiumAsync::IAssetRequest> read_local_file(const std::string& url) {
	const String path = GodotFileAssetAccessor::to_godot_path(url);
	Ref<FileAccess> file = FileAccess::open(path, FileAccess::READ);
	if (file.is_null()) {
		ERR_PRINT(String("[3D Tiles] Could not open local tileset file: ") + path +
				  " (" + itos(static_cast<int64_t>(FileAccess::get_open_error())) + ")");
		return make_response("GET", url, 404, "text/plain", PackedByteArray());
	}
	PackedByteArray data = file->get_buffer(static_cast<int64_t>(file->get_length()));
	return make_response("GET", url, 200, guess_content_type(path), data);
}

} // namespace

GodotFileAssetAccessor::GodotFileAssetAccessor(std::shared_ptr<CesiumAsync::IAssetAccessor> fallback) :
		m_fallback(std::move(fallback)) {}

bool GodotFileAssetAccessor::is_local_url(const std::string& url) {
	return starts_with(url, RES_PREFIX) || starts_with(url, USER_PREFIX) || starts_with(url, FILE_PREFIX);
}

String GodotFileAssetAccessor::to_godot_path(const std::string& url) {
	// Drop query/fragment, which never belong to a file name
	std::string clean = url.substr(0, url.find_first_of("?#"));
	String result;
	if (starts_with(clean, RES_PREFIX)) {
		result = String("res://") + String::utf8(clean.c_str() + strlen(RES_PREFIX));
	} else if (starts_with(clean, USER_PREFIX)) {
		result = String("user://") + String::utf8(clean.c_str() + strlen(USER_PREFIX));
	} else if (starts_with(clean, FILE_PREFIX)) {
		String rest = String::utf8(clean.c_str() + strlen(FILE_PREFIX));
		// file:///C:/x -> C:/x ; file:///home/x -> /home/x
		const bool hasDrive = rest.length() >= 2 && rest[1] == ':';
		result = hasDrive ? rest : String("/") + rest;
	} else {
		result = String::utf8(clean.c_str());
	}
	// cesium-native percent-encodes resolved URIs (spaces etc.)
	return result.uri_decode();
}

String GodotFileAssetAccessor::normalize_local_url(const String& rawUrl) {
	String url = rawUrl.strip_edges().replace("\\", "/");
	if (url.is_empty()) return url;

	if (url.begins_with("res://") && !url.begins_with(RES_PREFIX)) {
		return String(RES_PREFIX) + url.substr(strlen("res://"));
	}
	if (url.begins_with("user://") && !url.begins_with(USER_PREFIX)) {
		return String(USER_PREFIX) + url.substr(strlen("user://"));
	}
	// Windows absolute path: C:/foo/tileset.json
	if (url.length() >= 3 && url[1] == ':' && url[2] == '/') {
		return String(FILE_PREFIX) + url;
	}
	// POSIX absolute path: /foo/tileset.json
	if (url.begins_with("/")) {
		return String("file://") + url;
	}
	return url;
}

CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> GodotFileAssetAccessor::get(
	const CesiumAsync::AsyncSystem& asyncSystem,
	const std::string& url,
	const std::vector<THeader>& headers) {
	if (!is_local_url(url)) {
		return this->m_fallback->get(asyncSystem, url, headers);
	}
	return asyncSystem.runInWorkerThread([url]() { return read_local_file(url); });
}

CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> GodotFileAssetAccessor::request(
	const CesiumAsync::AsyncSystem& asyncSystem,
	const std::string& verb,
	const std::string& url,
	const std::vector<THeader>& headers,
	const std::span<const std::byte>& contentPayload) {
	if (!is_local_url(url)) {
		return this->m_fallback->request(asyncSystem, verb, url, headers, contentPayload);
	}
	if (verb == "GET") {
		return this->get(asyncSystem, url, headers);
	}
	return asyncSystem.createResolvedFuture(make_response(verb, url, 405, "text/plain", PackedByteArray()));
}

void GodotFileAssetAccessor::tick() noexcept {
	this->m_fallback->tick();
}
