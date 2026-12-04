#include "CesiumGDModelLoader.h"
#include "CesiumGltf/BufferView.h"
#include "error_names.hpp"
#include "missing_functions.hpp"
#include <cstdint>

#if defined(CESIUM_GD_EXT)
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/surface_tool.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/core/error_macros.hpp>
#include "godot_cpp/classes/array_mesh.hpp"
#include "godot_cpp/classes/file_access.hpp"
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include "godot_cpp/variant/array.hpp"
#include "godot_cpp/variant/packed_int32_array.hpp"
#include "godot_cpp/variant/packed_vector2_array.hpp"
#include "godot_cpp/variant/packed_vector3_array.hpp"
using namespace godot;
#elif defined(CESIUM_GD_MODULE)
#include "scene/resources/image_texture.h"
#include "scene/resources/surface_tool.h"
#include "scene/3d/mesh_instance_3d.h"
#include "core/error/error_macros.h"
#include "core/io/resource_loader.h"
#include "scene/resources/shader.h"
#include "scene/resources/shader_material.h"
#endif

#include <CesiumGltfReader/GltfReader.h>
#include "Utils/CesiumGDTextureLoader.h"
#include "Utils/TileResourceCache.h"
#include "CesiumGeospatial/Ellipsoid.h"
#include "CesiumGltf/ExtensionCesiumRTC.h"
#include "CesiumGltf/ExtensionKhrTextureTransform.h"
#include <CesiumGltf/ExtensionKhrMaterialsUnlit.h>
#include <CesiumUtility/JsonValue.h>
#include "CesiumGeometry/Transforms.h"
#include <CesiumGltf/AccessorUtility.h>
#include <CesiumGltf/AccessorView.h>
#include <CesiumGltf/ExtensionExtMeshGpuInstancing.h>
#include <CesiumGltfContent/GltfUtilities.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <tuple>
#include <optional>
#include <unordered_map>
#include <variant>

#undef OPAQUE

constexpr int32_t RGBA_CHANNEL_COUNT = 4;
constexpr int32_t RGB_CHANNEL_COUNT = 3;

namespace {

using CesiumGltf::Accessor;
using CesiumGltf::AccessorView;
using CesiumGltf::AccessorViewStatus;
using CesiumGltf::CountFromAccessor;
using CesiumGltf::ExtensionExtMeshGpuInstancing;
using CesiumGltf::ExtensionKhrMaterialsUnlit;
using CesiumGltf::GpuCompressedPixelFormat;
using CesiumGltf::ImageAsset;
using CesiumGltf::IndexAccessorType;
using CesiumGltf::MaterialPBRMetallicRoughness;
using CesiumGltf::MeshPrimitive;
using CesiumGltf::Model;
using CesiumGltf::NormalAccessorType;
using CesiumGltf::PositionAccessorType;
using CesiumGltf::QuaternionAccessorType;
using CesiumGltf::Sampler;
using CesiumGltf::StatusFromAccessor;
using CesiumGltf::TexCoordAccessorType;
using CesiumGltf::TexCoordFromAccessor;
using CesiumGltf::getIndexAccessorView;
using CesiumGltf::getNormalAccessorView;
using CesiumGltf::getPositionAccessorView;
using CesiumGltf::getQuaternionAccessorView;
using CesiumGltf::getTexCoordAccessorView;
using CesiumGltf::AccessorTypes;

constexpr int32_t MAX_SURFACES_PER_MESH = 256; // RenderingServer limit

/// Transforms of every instance of a node with EXT_mesh_gpu_instancing, in the
/// node's local frame. Empty when the node has no (valid) instancing data.
std::vector<glm::dmat4> read_gpu_instances(const Model& model, const CesiumGltf::Node& node) {
	std::vector<glm::dmat4> result;
	const ExtensionExtMeshGpuInstancing* ext = node.getExtension<ExtensionExtMeshGpuInstancing>();
	if (ext == nullptr || ext->attributes.empty()) {
		return result;
	}
	auto accessorFor = [&](const char* name) -> const Accessor* {
		auto it = ext->attributes.find(name);
		return it == ext->attributes.end() ? nullptr : Model::getSafe(&model.accessors, it->second);
	};
	const Accessor* translations = accessorFor("TRANSLATION");
	const Accessor* rotations = accessorFor("ROTATION");
	const Accessor* scales = accessorFor("SCALE");
	int64_t count = 0;
	for (const Accessor* a : { translations, rotations, scales }) {
		if (a != nullptr) {
			count = count == 0 ? a->count : std::min(count, a->count);
		}
	}
	if (count <= 0) {
		return result;
	}
	result.assign(static_cast<size_t>(count), glm::dmat4(1.0));
	if (translations != nullptr) {
		AccessorView<AccessorTypes::VEC3<float>> view(model, *translations);
		if (view.status() == AccessorViewStatus::Valid) {
			for (int64_t i = 0; i < count; ++i) {
				const auto& v = view[i].value;
				result[i] = glm::translate(result[i], glm::dvec3(v[0], v[1], v[2]));
			}
		}
	}
	if (rotations != nullptr) {
		QuaternionAccessorType quatView = getQuaternionAccessorView(model, rotations);
		std::visit(
				[&](auto&& view) {
					using ViewT = std::decay_t<decltype(view)>;
					if constexpr (!std::is_same_v<ViewT, std::monostate>) {
						if (view.status() != AccessorViewStatus::Valid) {
							return;
						}
						for (int64_t i = 0; i < count && i < view.size(); ++i) {
							const auto& q = view[i].value;
							using C = std::decay_t<decltype(q[0])>;
							auto norm = [](C c) -> double {
								if constexpr (std::is_floating_point_v<C>) {
									return static_cast<double>(c);
								} else {
									return std::max(static_cast<double>(c) / std::numeric_limits<C>::max(), -1.0);
								}
							};
							// glTF stores x, y, z, w; glm::dquat takes w, x, y, z
							glm::dquat quat(norm(q[3]), norm(q[0]), norm(q[1]), norm(q[2]));
							result[i] = result[i] * glm::mat4_cast(glm::normalize(quat));
						}
					}
				},
				quatView);
	}
	if (scales != nullptr) {
		AccessorView<AccessorTypes::VEC3<float>> view(model, *scales);
		if (view.status() == AccessorViewStatus::Valid) {
			for (int64_t i = 0; i < count; ++i) {
				const auto& v = view[i].value;
				result[i] = glm::scale(result[i], glm::dvec3(v[0], v[1], v[2]));
			}
		}
	}
	return result;
}

/// Index list as triangle list / line list / points. Returns false on bad data.
bool read_indices(const Model& model, const MeshPrimitive& primitive, int64_t vertexCount, std::vector<uint32_t>& out) {
	out.clear();
	IndexAccessorType indexView = getIndexAccessorView(model, primitive);
	std::vector<uint32_t> raw;
	if (std::holds_alternative<std::monostate>(indexView)) {
		if (primitive.indices >= 0) {
			return false; // indices declared but unreadable
		}
		raw.resize(static_cast<size_t>(vertexCount));
		for (int64_t i = 0; i < vertexCount; ++i) {
			raw[i] = static_cast<uint32_t>(i);
		}
	} else {
		bool ok = true;
		std::visit(
				[&](auto&& view) {
					using ViewT = std::decay_t<decltype(view)>;
					if constexpr (!std::is_same_v<ViewT, std::monostate>) {
						if (view.status() != AccessorViewStatus::Valid) {
							ok = false;
							return;
						}
						raw.resize(static_cast<size_t>(view.size()));
						for (int64_t i = 0; i < view.size(); ++i) {
							raw[i] = static_cast<uint32_t>(view[i]);
						}
					}
				},
				indexView);
		if (!ok) {
			return false;
		}
	}

	switch (primitive.mode) {
		case MeshPrimitive::Mode::TRIANGLE_STRIP:
			for (size_t i = 2; i < raw.size(); ++i) {
				if (i % 2 == 0) {
					out.insert(out.end(), { raw[i - 2], raw[i - 1], raw[i] });
				} else {
					out.insert(out.end(), { raw[i - 1], raw[i - 2], raw[i] });
				}
			}
			break;
		case MeshPrimitive::Mode::TRIANGLE_FAN:
			for (size_t i = 2; i < raw.size(); ++i) {
				out.insert(out.end(), { raw[0], raw[i - 1], raw[i] });
			}
			break;
		case MeshPrimitive::Mode::LINE_LOOP:
			for (size_t i = 0; i + 1 < raw.size(); ++i) {
				out.insert(out.end(), { raw[i], raw[i + 1] });
			}
			if (raw.size() > 2) {
				out.insert(out.end(), { raw.back(), raw.front() });
			}
			break;
		case MeshPrimitive::Mode::LINE_STRIP:
			for (size_t i = 0; i + 1 < raw.size(); ++i) {
				out.insert(out.end(), { raw[i], raw[i + 1] });
			}
			break;
		case MeshPrimitive::Mode::TRIANGLES:
			out = std::move(raw);
			out.resize(out.size() - out.size() % 3);
			break;
		case MeshPrimitive::Mode::LINES:
			out = std::move(raw);
			out.resize(out.size() - out.size() % 2);
			break;
		default: // POINTS
			out = std::move(raw);
			break;
	}
	for (uint32_t idx : out) {
		if (static_cast<int64_t>(idx) >= vertexCount) {
			return false;
		}
	}
	return true;
}

Mesh::PrimitiveType godot_primitive_type(int32_t mode) {
	switch (mode) {
		case MeshPrimitive::Mode::POINTS:
			return Mesh::PRIMITIVE_POINTS;
		case MeshPrimitive::Mode::LINES:
		case MeshPrimitive::Mode::LINE_LOOP:
		case MeshPrimitive::Mode::LINE_STRIP:
			return Mesh::PRIMITIVE_LINES;
		default:
			return Mesh::PRIMITIVE_TRIANGLES;
	}
}

/// Converts a decoded glTF image into a Godot Image with mipmaps (CPU only).
Ref<Image> to_godot_image(const ImageAsset& asset) {
	if (asset.width <= 0 || asset.height <= 0 || asset.pixelData.empty()) {
		return Ref<Image>();
	}
	if (asset.compressedPixelFormat != GpuCompressedPixelFormat::NONE) {
		ERR_PRINT("[3D Tiles] GPU-compressed tile textures are not supported yet");
		return Ref<Image>();
	}
	Image::Format format;
	if (asset.bytesPerChannel != 1) {
		return Ref<Image>();
	}
	switch (asset.channels) {
		case 1:
			format = Image::FORMAT_L8;
			break;
		case 2:
			format = Image::FORMAT_LA8;
			break;
		case 3:
			format = Image::FORMAT_RGB8;
			break;
		case 4:
			format = Image::FORMAT_RGBA8;
			break;
		default:
			return Ref<Image>();
	}
	const size_t baseSize = static_cast<size_t>(asset.width) * asset.height * asset.channels;
	if (asset.pixelData.size() < baseSize) {
		return Ref<Image>();
	}
	PackedByteArray bytes;
	bytes.resize(static_cast<int64_t>(baseSize));
	memcpy(bytes.ptrw(), asset.pixelData.data(), baseSize);
	Ref<Image> image = Image::create_from_data(asset.width, asset.height, false, format, bytes);
	if (image.is_valid()) {
		image->generate_mipmaps();
	}
	return image;
}

int32_t image_index_for_texture(const Model& model, int32_t textureIndex, bool* repeat) {
	const CesiumGltf::Texture* texture = Model::getSafe(&model.textures, textureIndex);
	if (texture == nullptr) {
		return -1;
	}
	if (repeat != nullptr) {
		const Sampler* sampler = Model::getSafe(&model.samplers, texture->sampler);
		*repeat = sampler == nullptr || sampler->wrapS != Sampler::WrapS::CLAMP_TO_EDGE ||
				sampler->wrapT != Sampler::WrapT::CLAMP_TO_EDGE;
	}
	const CesiumGltf::Image* image = Model::getSafe(&model.images, texture->source);
	if (image == nullptr || image->pAsset == nullptr) {
		return -1;
	}
	return texture->source;
}

TileMaterialData extract_material(const Model& model, const CesiumGltf::Material& material, std::vector<bool>& usedImages) {
	TileMaterialData result;
	auto useImage = [&](int32_t imageIndex) {
		if (imageIndex >= 0 && imageIndex < static_cast<int32_t>(usedImages.size())) {
			usedImages[imageIndex] = true;
		}
		return imageIndex;
	};
	if (material.pbrMetallicRoughness.has_value()) {
		const MaterialPBRMetallicRoughness& pbr = *material.pbrMetallicRoughness;
		if (pbr.baseColorFactor.size() >= 4) {
			// glTF factors are linear, StandardMaterial3D albedo is sRGB
			Color linear(pbr.baseColorFactor[0], pbr.baseColorFactor[1], pbr.baseColorFactor[2], pbr.baseColorFactor[3]);
			result.albedo = linear.linear_to_srgb();
			result.albedo.a = linear.a;
		}
		result.metallic = static_cast<float>(pbr.metallicFactor);
		result.roughness = static_cast<float>(pbr.roughnessFactor);
		if (pbr.baseColorTexture.has_value()) {
			result.baseColorImage = useImage(image_index_for_texture(model, pbr.baseColorTexture->index, &result.baseColorRepeat));
		}
	}
	if (material.emissiveFactor.size() >= 3) {
		result.emissive = Color(material.emissiveFactor[0], material.emissiveFactor[1], material.emissiveFactor[2]).linear_to_srgb();
	}
	if (material.emissiveTexture.has_value()) {
		result.emissiveImage = useImage(image_index_for_texture(model, material.emissiveTexture->index, nullptr));
	}
	result.unlit = material.hasExtension<ExtensionKhrMaterialsUnlit>();
	// No typed class in cesium-native: read as a generic extension
	if (const CesiumUtility::JsonValue* strength = material.getGenericExtension("KHR_materials_emissive_strength")) {
		if (const CesiumUtility::JsonValue* value = strength->getValuePtrForKey("emissiveStrength")) {
			result.emissiveStrength = static_cast<float>(value->getSafeNumberOrDefault<double>(1.0));
		}
	}
	if (material.alphaMode == CesiumGltf::Material::AlphaMode::MASK) {
		result.alphaMode = 1;
	} else if (material.alphaMode == CesiumGltf::Material::AlphaMode::BLEND) {
		result.alphaMode = 2;
	}
	result.alphaCutoff = static_cast<float>(material.alphaCutoff);
	result.doubleSided = material.doubleSided;
	auto waterIt = material.extras.find("water");
	result.water = waterIt != material.extras.end() && waterIt->second.isBool() && waterIt->second.getBool();
	auto shadowIt = material.extras.find("cast_shadows");
	result.castShadows = shadowIt != material.extras.end() && shadowIt->second.isBool() ? shadowIt->second.getBool() : !result.water;
	auto lightIt = material.extras.find("light");
	result.light = lightIt != material.extras.end() && lightIt->second.isBool() && lightIt->second.getBool();
	return result;
}

Ref<StandardMaterial3D> create_material(const TileMaterialData& data, bool useVertexColors, const std::vector<Ref<ImageTexture>>& textures) {
	Ref<StandardMaterial3D> material;
	material.instantiate();
	material->set_albedo(data.albedo);
	material->set_metallic(data.metallic);
	material->set_roughness(data.roughness);
	material->set_cull_mode(data.doubleSided ? BaseMaterial3D::CULL_DISABLED : BaseMaterial3D::CULL_BACK);
	material->set_shading_mode(data.unlit ? BaseMaterial3D::SHADING_MODE_UNSHADED : BaseMaterial3D::SHADING_MODE_PER_PIXEL);
	material->set_texture_filter(BaseMaterial3D::TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC);
	material->set_flag(BaseMaterial3D::FLAG_USE_TEXTURE_REPEAT, data.baseColorRepeat);
	auto textureAt = [&](int32_t index) -> Ref<ImageTexture> {
		return index >= 0 && index < static_cast<int32_t>(textures.size()) ? textures[index] : Ref<ImageTexture>();
	};
	Ref<ImageTexture> albedoTexture = textureAt(data.baseColorImage);
	if (albedoTexture.is_valid()) {
		material->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, albedoTexture);
	}
	Ref<ImageTexture> emissiveTexture = textureAt(data.emissiveImage);
	if (data.emissive != Color(0, 0, 0, 1) || emissiveTexture.is_valid()) {
		material->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
		material->set_emission(data.emissive);
		material->set_emission_energy_multiplier(data.emissiveStrength);
		if (emissiveTexture.is_valid()) {
			material->set_texture(BaseMaterial3D::TEXTURE_EMISSION, emissiveTexture);
		}
	}
	switch (data.alphaMode) {
		case 1:
			material->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA_SCISSOR);
			material->set_alpha_scissor_threshold(data.alphaCutoff);
			break;
		case 2:
			material->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
			break;
		default:
			material->set_transparency(BaseMaterial3D::TRANSPARENCY_DISABLED);
			break;
	}
	if (useVertexColors) {
		material->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
	}
	return material;
}

// Reads COLOR_0 (VEC3/VEC4; FLOAT, or normalized UNSIGNED_BYTE / UNSIGNED_SHORT)
// into linear colors. Leaves `out` empty if the accessor is unsupported or invalid.
template <typename T>
bool read_colors_as(const Model& model, const Accessor& accessor, int64_t vertexCount, double scale, std::vector<Color>& out) {
	if (accessor.type == Accessor::Type::VEC4) {
		AccessorView<AccessorTypes::VEC4<T>> view(model, accessor);
		if (view.status() != AccessorViewStatus::Valid || view.size() != vertexCount) {
			return false;
		}
		out.resize(vertexCount);
		for (int64_t i = 0; i < vertexCount; ++i) {
			const auto& c = view[i].value;
			out[i] = Color(c[0] * scale, c[1] * scale, c[2] * scale, c[3] * scale);
		}
		return true;
	}
	if (accessor.type == Accessor::Type::VEC3) {
		AccessorView<AccessorTypes::VEC3<T>> view(model, accessor);
		if (view.status() != AccessorViewStatus::Valid || view.size() != vertexCount) {
			return false;
		}
		out.resize(vertexCount);
		for (int64_t i = 0; i < vertexCount; ++i) {
			const auto& c = view[i].value;
			out[i] = Color(c[0] * scale, c[1] * scale, c[2] * scale, 1.0);
		}
		return true;
	}
	return false;
}

void read_vertex_colors(const Model& model, const Accessor& accessor, int64_t vertexCount, std::vector<Color>& out) {
	switch (accessor.componentType) {
		case Accessor::ComponentType::FLOAT:
			read_colors_as<float>(model, accessor, vertexCount, 1.0, out);
			break;
		case Accessor::ComponentType::UNSIGNED_BYTE:
			read_colors_as<uint8_t>(model, accessor, vertexCount, 1.0 / 255.0, out);
			break;
		case Accessor::ComponentType::UNSIGNED_SHORT:
			read_colors_as<uint16_t>(model, accessor, vertexCount, 1.0 / 65535.0, out);
			break;
		default:
			break;
	}
}

struct PrimitiveInstance {
	const MeshPrimitive* primitive;
	glm::dmat4 transform; // glTF local -> ECEF
};

/// Bakes one glTF primitive, transformed by `local`, into the matching surface of
/// `surfaces` (same material and vertex layout), creating it if needed.
void bake_primitive(const Model& model, const MeshPrimitive& primitive, const glm::dmat4& local, std::vector<TileSurfaceData>& surfaces, std::vector<uint32_t>& indices) {
	PositionAccessorType positions = getPositionAccessorView(model, primitive);
	if (positions.status() != AccessorViewStatus::Valid || positions.size() == 0) {
		return;
	}
	const int64_t vertexCount = positions.size();
	if (!read_indices(model, primitive, vertexCount, indices) || indices.empty()) {
		return;
	}

	NormalAccessorType normals = getNormalAccessorView(model, primitive);
	const bool hasNormals = normals.status() == AccessorViewStatus::Valid && normals.size() == vertexCount;
	TexCoordAccessorType uv0 = getTexCoordAccessorView(model, primitive, 0);
	const bool hasUv0 = std::visit(CountFromAccessor{}, uv0) == vertexCount &&
			std::visit(StatusFromAccessor{}, uv0) == AccessorViewStatus::Valid;
	TexCoordAccessorType uv1 = getTexCoordAccessorView(model, primitive, 1);
	const bool hasUv1 = std::visit(CountFromAccessor{}, uv1) == vertexCount &&
			std::visit(StatusFromAccessor{}, uv1) == AccessorViewStatus::Valid;
	// COLOR_0 is linear in glTF. Godot treats vertex colors as linear too
	// (unless FLAG_SRGB_VERTEX_COLOR is set), so pass them through unchanged.
	std::vector<Color> colors;
	auto colorIt = primitive.attributes.find("COLOR_0");
	if (colorIt != primitive.attributes.end()) {
		const Accessor* accessor = Model::getSafe(&model.accessors, colorIt->second);
		if (accessor != nullptr) {
			read_vertex_colors(model, *accessor, vertexCount, colors);
		}
	}
	const bool hasColors = !colors.empty();

	const Mesh::PrimitiveType primitiveType = godot_primitive_type(primitive.mode);
	const int32_t materialIndex = primitive.material >= 0 && primitive.material < static_cast<int32_t>(model.materials.size()) ? primitive.material : -1;

	// Merge into an existing surface with the same material and layout
	TileSurfaceData* surface = nullptr;
	for (TileSurfaceData& s : surfaces) {
		if (s.materialIndex == materialIndex && s.primitiveType == primitiveType && s.hasNormals == hasNormals &&
				s.hasUv0 == hasUv0 && s.hasUv1 == hasUv1 && s.hasColors == hasColors) {
			surface = &s;
			break;
		}
	}
	if (surface == nullptr) {
		TileSurfaceData& s = surfaces.emplace_back();
		s.primitiveType = primitiveType;
		s.materialIndex = materialIndex;
		s.hasNormals = hasNormals;
		s.hasUv0 = hasUv0;
		s.hasUv1 = hasUv1;
		s.hasColors = hasColors;
		surface = &s;
	}

	const glm::dmat3 linear(local);
	const glm::dmat3 normalMatrix = glm::transpose(glm::inverse(linear));
	const bool mirrored = glm::determinant(linear) < 0.0;

	const int64_t baseVertex = surface->vertices.size();
	surface->vertices.resize(baseVertex + vertexCount);
	Vector3* outVertices = surface->vertices.ptrw() + baseVertex;
	for (int64_t i = 0; i < vertexCount; ++i) {
		const auto& v = positions[i].value;
		const glm::dvec3 pos(local * glm::dvec4(v[0], v[1], v[2], 1.0));
		outVertices[i] = Vector3(pos.x, pos.y, pos.z);
	}
	if (hasNormals) {
		surface->normals.resize(baseVertex + vertexCount);
		Vector3* outNormals = surface->normals.ptrw() + baseVertex;
		for (int64_t i = 0; i < vertexCount; ++i) {
			const auto& n = normals[i].value;
			glm::dvec3 normal = normalMatrix * glm::dvec3(n[0], n[1], n[2]);
			const double len = glm::length(normal);
			normal = len > 0.0 ? normal / len : glm::dvec3(0.0, 0.0, 1.0);
			outNormals[i] = Vector3(normal.x, normal.y, normal.z);
		}
	}
	auto appendUvs = [&](const TexCoordAccessorType& view, PackedVector2Array& out) {
		out.resize(baseVertex + vertexCount);
		Vector2* outUvs = out.ptrw() + baseVertex;
		for (int64_t i = 0; i < vertexCount; ++i) {
			std::optional<glm::dvec2> uv = std::visit(TexCoordFromAccessor{ i }, view);
			outUvs[i] = uv ? Vector2(uv->x, uv->y) : Vector2();
		}
	};
	if (hasUv0) {
		appendUvs(uv0, surface->uv0);
	}
	if (hasUv1) {
		appendUvs(uv1, surface->uv1);
	}
	if (hasColors) {
		surface->colors.resize(baseVertex + vertexCount);
		Color* outColors = surface->colors.ptrw() + baseVertex;
		for (int64_t i = 0; i < vertexCount; ++i) {
			outColors[i] = colors[i];
		}
	}

	// glTF front faces are counter-clockwise, Godot's are clockwise. The
	// ECEF -> engine basis is a pure rotation, so flip the winding once
	// (unless the transform already mirrors the geometry).
	const int64_t baseIndex = surface->indices.size();
	surface->indices.resize(baseIndex + static_cast<int64_t>(indices.size()));
	int32_t* outIndices = surface->indices.ptrw() + baseIndex;
	const int32_t offset = static_cast<int32_t>(baseVertex);
	if (primitiveType == Mesh::PRIMITIVE_TRIANGLES && !mirrored) {
		for (size_t i = 0; i < indices.size(); i += 3) {
			outIndices[i] = offset + static_cast<int32_t>(indices[i]);
			outIndices[i + 1] = offset + static_cast<int32_t>(indices[i + 2]);
			outIndices[i + 2] = offset + static_cast<int32_t>(indices[i + 1]);
		}
	} else {
		for (size_t i = 0; i < indices.size(); ++i) {
			outIndices[i] = offset + static_cast<int32_t>(indices[i]);
		}
	}
}

/// Centre of a primitive's POSITION bounds in its own frame, if it has positions.
std::optional<glm::dvec3> primitive_local_center(const Model& model, const MeshPrimitive& primitive) {
	auto posIt = primitive.attributes.find("POSITION");
	if (posIt == primitive.attributes.end()) {
		return std::nullopt;
	}
	const Accessor* accessor = Model::getSafe(&model.accessors, posIt->second);
	if (accessor == nullptr) {
		return std::nullopt;
	}
	if (accessor->min.size() == 3 && accessor->max.size() == 3) {
		return glm::dvec3(
				(accessor->min[0] + accessor->max[0]) * 0.5,
				(accessor->min[1] + accessor->max[1]) * 0.5,
				(accessor->min[2] + accessor->max[2]) * 0.5);
	}
	PositionAccessorType view = getPositionAccessorView(model, primitive);
	if (view.status() != AccessorViewStatus::Valid || view.size() == 0) {
		return std::nullopt;
	}
	return glm::dvec3(view[0].value[0], view[0].value[1], view[0].value[2]);
}

// FNV-1a, for prototype keys of meshes the tileset gives no explicit key.
constexpr uint64_t FNV_OFFSET = 1469598103934665603ull;
void hash_bytes(uint64_t& hash, const void* data, size_t size) {
	const uint8_t* bytes = static_cast<const uint8_t*>(data);
	for (size_t i = 0; i < size; ++i) {
		hash = (hash ^ bytes[i]) * 1099511628211ull;
	}
}
template <typename T>
void hash_value(uint64_t& hash, const T& value) {
	hash_bytes(hash, &value, sizeof(T));
}
template <typename A>
void hash_array(uint64_t& hash, const A& array) {
	const int64_t size = array.size();
	hash_value(hash, size);
	if (size > 0) {
		hash_bytes(hash, array.ptr(), static_cast<size_t>(size) * sizeof(array.ptr()[0]));
	}
}

std::string hex(uint64_t value) {
	char buffer[17];
	snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
	return buffer;
}

/// extras.prototype (+ extras.prototype_version) of a glTF mesh, or "".
std::string explicit_prototype_key(const CesiumGltf::Mesh& mesh) {
	auto it = mesh.extras.find("prototype");
	if (it == mesh.extras.end() || !it->second.isString()) {
		return std::string();
	}
	std::string key = "x:" + it->second.getString();
	auto versionIt = mesh.extras.find("prototype_version");
	if (versionIt != mesh.extras.end() && versionIt->second.isNumber()) {
		key += "#" + std::to_string(versionIt->second.getSafeNumberOrDefault<int64_t>(0));
	}
	return key;
}

std::string geometry_hash_key(const std::vector<TileSurfaceData>& surfaces) {
	uint64_t hash = FNV_OFFSET;
	for (const TileSurfaceData& s : surfaces) {
		hash_value(hash, static_cast<int32_t>(s.primitiveType));
		const uint8_t flags = (s.hasNormals ? 1 : 0) | (s.hasUv0 ? 2 : 0) | (s.hasUv1 ? 4 : 0) | (s.hasColors ? 8 : 0);
		hash_value(hash, flags);
		hash_array(hash, s.vertices);
		hash_array(hash, s.normals);
		hash_array(hash, s.uv0);
		hash_array(hash, s.uv1);
		hash_array(hash, s.colors);
		hash_array(hash, s.indices);
	}
	return "h:" + hex(hash);
}

AABB surfaces_aabb(const std::vector<TileSurfaceData>& surfaces) {
	AABB aabb;
	bool first = true;
	for (const TileSurfaceData& s : surfaces) {
		const Vector3* v = s.vertices.ptr();
		for (int64_t i = 0; i < s.vertices.size(); ++i) {
			if (first) {
				aabb = AABB(v[i], Vector3());
				first = false;
			} else {
				aabb.expand_to(v[i]);
			}
		}
	}
	return aabb;
}

/// One glTF node drawn with EXT_mesh_gpu_instancing.
struct InstancedNode {
	const CesiumGltf::Mesh* mesh;
	glm::dmat4 toEcef; // node frame -> ECEF
	std::vector<glm::dmat4> instances; // in the node frame
};

/// Per-node state while walking the scene: either instanced (index into the
/// instanced nodes) or flattened (with its instances, possibly none).
struct NodeState {
	int64_t instancedIndex = -1;
	std::vector<glm::dmat4> instances;
};

} // namespace

namespace {

/// A light sprite surface for each light material surface: the lamps are its connected triangles, with vertices at
/// the same position (within 1 cm) joined, since a lamp's faces have their own vertices for their normals.
void add_light_sprites(const std::vector<TileMaterialData>& materials, std::vector<TileSurfaceData>& surfaces) {
	const size_t count = surfaces.size();
	for (size_t s = 0; s < count; ++s) {
		const TileSurfaceData& surface = surfaces[s];
		const bool light = surface.materialIndex >= 0 && surface.materialIndex < static_cast<int32_t>(materials.size()) &&
				materials[surface.materialIndex].light;
		if (!light || surface.lightSprites || surface.primitiveType != Mesh::PRIMITIVE_TRIANGLES ||
				surface.vertices.is_empty() || surface.indices.is_empty()) {
			continue;
		}
		const int64_t n = surface.vertices.size();
		const Vector3* v = surface.vertices.ptr();
		const int32_t* idx = surface.indices.ptr();
		std::vector<int32_t> parent(n);
		for (int64_t i = 0; i < n; ++i) {
			parent[i] = static_cast<int32_t>(i);
		}
		auto find = [&](int32_t a) {
			while (parent[a] != a) {
				a = parent[a] = parent[parent[a]];
			}
			return a;
		};
		auto join = [&](int32_t a, int32_t b) {
			a = find(a);
			b = find(b);
			if (a != b) {
				parent[b] = a;
			}
		};
		for (int64_t i = 0; i + 2 < surface.indices.size(); i += 3) {
			join(idx[i], idx[i + 1]);
			join(idx[i], idx[i + 2]);
		}
		std::unordered_map<uint64_t, int32_t> at; // 1 cm cell -> a vertex there
		for (int64_t i = 0; i < n; ++i) {
			auto q = [](real_t x) { return static_cast<uint64_t>(static_cast<int64_t>(std::llround(x * 100.0)) & 0x1FFFFF); };
			const uint64_t key = q(v[i].x) | (q(v[i].y) << 21) | (q(v[i].z) << 42);
			auto [it, added] = at.emplace(key, static_cast<int32_t>(i));
			if (!added) {
				join(it->second, static_cast<int32_t>(i));
			}
		}
		std::unordered_map<int32_t, AABB> lamps; // root -> bounds
		std::vector<int32_t> order;
		for (int64_t i = 0; i < n; ++i) {
			const int32_t r = find(static_cast<int32_t>(i));
			auto it = lamps.find(r);
			if (it == lamps.end()) {
				lamps.emplace(r, AABB(v[i], Vector3()));
				order.push_back(r);
			} else {
				it->second.expand_to(v[i]);
			}
		}
		TileSurfaceData sprites;
		sprites.materialIndex = surface.materialIndex;
		sprites.lightSprites = true;
		sprites.hasNormals = true;
		sprites.hasUv0 = true;
		sprites.hasUv1 = true;
		const int64_t lampCount = static_cast<int64_t>(order.size());
		sprites.vertices.resize(lampCount * 4);
		sprites.normals.resize(lampCount * 4);
		sprites.uv0.resize(lampCount * 4);
		sprites.uv1.resize(lampCount * 4);
		sprites.indices.resize(lampCount * 6);
		static const Vector2 corners[4] = { Vector2(0, 0), Vector2(1, 0), Vector2(1, 1), Vector2(0, 1) };
		for (int64_t l = 0; l < lampCount; ++l) {
			const AABB& box = lamps[order[l]];
			const Vector3 centre = box.get_center();
			const Vector3 normal = centre.length() > 0.0f ? centre.normalized() : Vector3(0, 0, 1);
			const real_t radius = MAX(box.size.x, MAX(box.size.y, box.size.z)) * 0.5f;
			for (int c = 0; c < 4; ++c) {
				sprites.vertices.set(l * 4 + c, centre);
				sprites.normals.set(l * 4 + c, normal);
				sprites.uv0.set(l * 4 + c, corners[c]);
				sprites.uv1.set(l * 4 + c, Vector2(radius, 0));
			}
			const int32_t b = static_cast<int32_t>(l * 4);
			const int32_t quad[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
			for (int k = 0; k < 6; ++k) {
				sprites.indices.set(l * 6 + k, quad[k]);
			}
		}
		surfaces.push_back(std::move(sprites));
	}
}

} // namespace

std::unique_ptr<TileBuildData> CesiumGDModelLoader::build_tile_data(const CesiumGltf::Model& model, const glm::dmat4& tileTransform, const TileBuildOptions& options) {
	auto data = std::make_unique<TileBuildData>();

	// ECEF <- tile <- RTC center <- glTF up axis (Y-up -> Z-up) <- node hierarchy
	glm::dmat4 rootTransform = CesiumGltfContent::GltfUtilities::applyRtcCenter(model, tileTransform);
	rootTransform = CesiumGltfContent::GltfUtilities::applyGltfUpAxisTransform(model, rootTransform);

	std::vector<PrimitiveInstance> primitives; // flattened
	std::vector<InstancedNode> instancedNodes;
	std::unordered_map<const CesiumGltf::Node*, NodeState> nodes;
	model.forEachPrimitiveInScene(-1, [&](const Model& gltf, const CesiumGltf::Node& node, const CesiumGltf::Mesh& mesh, const MeshPrimitive& primitive, const glm::dmat4& nodeTransform) {
		const glm::dmat4 toEcef = rootTransform * nodeTransform;
		auto it = nodes.find(&node);
		if (it == nodes.end()) {
			NodeState state;
			state.instances = read_gpu_instances(gltf, node);
			bool mirrored = false;
			for (const glm::dmat4& instance : state.instances) {
				mirrored = mirrored || glm::determinant(glm::dmat3(toEcef * instance)) < 0.0;
			}
			// A prototype is baked once with the winding flipped for non-mirrored
			// instances, so nodes with a negative-scale instance are flattened.
			if (options.instancing && !state.instances.empty() && !mirrored) {
				state.instancedIndex = static_cast<int64_t>(instancedNodes.size());
				instancedNodes.push_back({ &mesh, toEcef, std::move(state.instances) });
				state.instances.clear();
			}
			it = nodes.emplace(&node, std::move(state)).first;
		}
		const NodeState& state = it->second;
		if (state.instancedIndex >= 0) {
			return; // the prototype is baked from the whole mesh below
		}
		if (state.instances.empty()) {
			primitives.push_back({ &primitive, toEcef });
			return;
		}
		for (const glm::dmat4& instance : state.instances) {
			primitives.push_back({ &primitive, toEcef * instance });
		}
	});
	if (primitives.empty() && instancedNodes.empty()) {
		return data;
	}

	// Anchor: average of the primitive (and instance) centers, so float offsets stay small
	glm::dvec3 anchorSum(0.0);
	int64_t anchorCount = 0;
	for (const PrimitiveInstance& p : primitives) {
		if (std::optional<glm::dvec3> center = primitive_local_center(model, *p.primitive)) {
			anchorSum += glm::dvec3(p.transform * glm::dvec4(*center, 1.0));
			anchorCount++;
		}
	}
	for (const InstancedNode& n : instancedNodes) {
		for (const MeshPrimitive& primitive : n.mesh->primitives) {
			std::optional<glm::dvec3> center = primitive_local_center(model, primitive);
			if (!center) {
				continue;
			}
			for (const glm::dmat4& instance : n.instances) {
				anchorSum += glm::dvec3(n.toEcef * instance * glm::dvec4(*center, 1.0));
				anchorCount++;
			}
		}
	}
	if (anchorCount == 0) {
		return data;
	}
	data->anchorEcef = anchorSum / static_cast<double>(anchorCount);
	const glm::dmat4 toAnchor = glm::translate(glm::dmat4(1.0), -data->anchorEcef);

	// Materials and the images they use. An image that already has a shared
	// texture is not converted again (the main thread reuses the texture).
	std::vector<bool> usedImages(model.images.size(), false);
	data->materials.reserve(model.materials.size());
	for (const CesiumGltf::Material& material : model.materials) {
		data->materials.push_back(extract_material(model, material, usedImages));
	}
	data->images.resize(model.images.size());
	data->imageAssets.resize(model.images.size());
	for (size_t i = 0; i < model.images.size(); ++i) {
		const CesiumGltf::Image& image = model.images[i];
		if (!usedImages[i] || image.pAsset == nullptr) {
			continue;
		}
		data->imageAssets[i] = image.pAsset;
		if (options.cache == nullptr || !options.cache->is_image_cached(image.pAsset.get())) {
			data->images[i] = to_godot_image(*image.pAsset);
		}
	}

	std::vector<uint32_t> indices;
	for (const PrimitiveInstance& p : primitives) {
		bake_primitive(model, *p.primitive, toAnchor * p.transform, data->surfaces, indices);
	}

	if (options.lightSprites) {
		add_light_sprites(data->materials, data->surfaces);
	}

	if (options.rayData) {
		data->rayData = TileRayData::build(data->surfaces);
	}
	// Collision triangles of the tile mesh (complete here; instanced content gets no collision)
	if (options.collisionFaces) {
		int64_t count = 0;
		for (const TileSurfaceData& surface : data->surfaces) {
			if (surface.primitiveType == Mesh::PRIMITIVE_TRIANGLES && !surface.lightSprites) {
				count += surface.indices.is_empty() ? surface.vertices.size() / 3 * 3 : surface.indices.size() / 3 * 3;
			}
		}
		data->collisionFaces.resize(count);
		Vector3* out = data->collisionFaces.ptrw();
		for (const TileSurfaceData& surface : data->surfaces) {
			if (surface.primitiveType != Mesh::PRIMITIVE_TRIANGLES || surface.lightSprites) {
				continue;
			}
			const Vector3* v = surface.vertices.ptr();
			if (surface.indices.is_empty()) {
				for (int64_t i = 0; i + 2 < surface.vertices.size(); i += 3) {
					*out++ = v[i + 2];
					*out++ = v[i + 1];
					*out++ = v[i];
				}
			} else {
				const int32_t* idx = surface.indices.ptr();
				for (int64_t i = 0; i + 2 < surface.indices.size(); i += 3) {
					*out++ = v[idx[i + 2]];
					*out++ = v[idx[i + 1]];
					*out++ = v[idx[i]];
				}
			}
		}
	}

	if (instancedNodes.empty()) {
		return data;
	}

	// Prototypes: each instanced glTF mesh baked once, in its own frame
	std::unordered_map<const CesiumGltf::Mesh*, int32_t> prototypeOf;
	for (const InstancedNode& n : instancedNodes) {
		if (prototypeOf.count(n.mesh) != 0) {
			continue;
		}
		PrototypeData prototype;
		for (const MeshPrimitive& primitive : n.mesh->primitives) {
			bake_primitive(model, primitive, glm::dmat4(1.0), prototype.surfaces, indices);
		}
		if (prototype.surfaces.empty()) {
			prototypeOf[n.mesh] = -1;
			continue;
		}
		prototype.key = explicit_prototype_key(*n.mesh);
		if (prototype.key.empty()) {
			prototype.key = geometry_hash_key(prototype.surfaces);
		}
		prototype.aabb = surfaces_aabb(prototype.surfaces);
		prototypeOf[n.mesh] = static_cast<int32_t>(data->prototypes.size());
		data->prototypes.push_back(std::move(prototype));
	}

	// Cells: square, in the local east/north plane at the anchor
	glm::dvec3 east(1.0, 0.0, 0.0);
	glm::dvec3 north(0.0, 1.0, 0.0);
	if (glm::length(data->anchorEcef) > 1.0e5) {
		const glm::dvec3 up = CesiumGeospatial::Ellipsoid::WGS84.geodeticSurfaceNormal(data->anchorEcef);
		const glm::dvec3 east0 = glm::cross(glm::dvec3(0.0, 0.0, 1.0), up);
		if (glm::length(east0) > 1.0e-6) {
			east = glm::normalize(east0);
			north = glm::cross(up, east);
		}
	}
	std::map<std::tuple<int32_t, int64_t, int64_t>, size_t> cellOf;
	for (const InstancedNode& n : instancedNodes) {
		const int32_t prototypeIndex = prototypeOf[n.mesh];
		if (prototypeIndex < 0) {
			continue;
		}
		const AABB& localAabb = data->prototypes[prototypeIndex].aabb;
		const glm::dmat4 nodeToAnchor = toAnchor * n.toEcef;
		for (const glm::dmat4& instance : n.instances) {
			const glm::dmat4 m = nodeToAnchor * instance;
			const glm::dvec3 origin(m[3]);
			int64_t cx = 0;
			int64_t cy = 0;
			if (options.cellSize > 0.0) {
				cx = static_cast<int64_t>(std::floor(glm::dot(origin, east) / options.cellSize));
				cy = static_cast<int64_t>(std::floor(glm::dot(origin, north) / options.cellSize));
			}
			const auto key = std::make_tuple(prototypeIndex, cx, cy);
			auto cellIt = cellOf.find(key);
			if (cellIt == cellOf.end()) {
				cellIt = cellOf.emplace(key, data->cells.size()).first;
				data->cells.emplace_back().prototype = prototypeIndex;
			}
			InstanceCell& cell = data->cells[cellIt->second];

			// MultiMesh TRANSFORM_3D: rows of the 3x4 matrix (glm is column-major)
			const int64_t base = cell.transforms.size();
			cell.transforms.resize(base + 12);
			float* out = cell.transforms.ptrw() + base;
			for (int r = 0; r < 3; ++r) {
				out[r * 4 + 0] = static_cast<float>(m[0][r]);
				out[r * 4 + 1] = static_cast<float>(m[1][r]);
				out[r * 4 + 2] = static_cast<float>(m[2][r]);
				out[r * 4 + 3] = static_cast<float>(m[3][r]);
			}

			const Transform3D xform(
					Basis(Vector3(m[0][0], m[0][1], m[0][2]), Vector3(m[1][0], m[1][1], m[1][2]), Vector3(m[2][0], m[2][1], m[2][2])), // columns
					Vector3(origin.x, origin.y, origin.z));
			const AABB instanceAabb = xform.xform(localAabb);
			cell.aabb = cell.instanceCount == 0 ? instanceAabb : cell.aabb.merge(instanceAabb);
			cell.instanceCount++;
		}
	}
	return data;
}

namespace {

/// Main-thread helper: textures and materials of one tile, shared through the cache.
/// Light sprites: a quad per lamp facing the camera, at least min_pixels wide (a lamp of a few cm is otherwise
/// smaller than a pixel beyond a few hundred metres), a glow falling off from the centre. Drawn additively,
/// moved toward the camera by its radius so the lamp's own fixture or the pavement do not hide it.
const char* const LIGHT_SPRITE_SHADER = R"(shader_type spatial;
render_mode unshaded, blend_add, depth_draw_never, cull_disabled, shadows_disabled;

uniform vec3 color : source_color = vec3(1.0);
uniform float energy = 4.0;
// Sprite diameter at least this many pixels
uniform float min_pixels = 4.0;
// A sprite grown beyond its lamp is dimmed by (lamp / sprite)^distance_dimming: 0 = as bright at any distance,
// 2 = the same light spread over the larger sprite. In between: distant lights stay visible but do not merge into
// glowing bands.
uniform float distance_dimming = 0.5;
// Sprite radius at least the lamp's radius times this
uniform float lamp_scale = 3.0;
// Fades out between these distances (m)
uniform float fade_start = 6000.0;
uniform float fade_end = 15000.0;

varying float v_fade;

void vertex() {
	vec4 c = MODELVIEW_MATRIX * vec4(VERTEX, 1.0);
	float depth = max(-c.z, 0.01);
	// abs: the projection flips Y on some rendering backends
	float pixel = 2.0 * depth / (abs(PROJECTION_MATRIX[1][1]) * VIEWPORT_SIZE.y);
	float lamp = UV2.x * lamp_scale;
	float r = max(lamp, 0.5 * min_pixels * pixel);
	c.xyz += normalize(-c.xyz) * min(r, 0.5 * depth);
	c.xy += (UV * 2.0 - 1.0) * r;
	POSITION = PROJECTION_MATRIX * c;
	v_fade = pow(lamp / r, distance_dimming) * (1.0 - smoothstep(fade_start, fade_end, depth));
}

void fragment() {
	vec2 p = UV * 2.0 - 1.0;
	float glow = max(exp(-5.0 * dot(p, p)) - exp(-5.0), 0.0) / (1.0 - exp(-5.0));
	ALBEDO = color * energy * glow * v_fade;
}
)";

} // namespace

Ref<Shader> CesiumGDModelLoader::create_light_sprite_shader() {
	Ref<Shader> shader;
	shader.instantiate();
	shader->set_code(LIGHT_SPRITE_SHADER);
	return shader;
}

namespace {

class SharedResources {
public:
	SharedResources(const TileBuildData& data, const TileMaterialOptions& options, TileResourceCache& cache, std::vector<std::string>& keys) :
			m_data(data), m_options(options), m_cache(cache), m_keys(keys), m_textures(data.images.size()), m_texturesDone(data.images.size(), false) {}

	Ref<Material> material(int32_t materialIndex, bool hasColors, bool hasNormals, Mesh::PrimitiveType primitiveType) {
		TileMaterialData materialData = materialIndex >= 0 && materialIndex < static_cast<int32_t>(m_data.materials.size())
				? m_data.materials[materialIndex]
				: TileMaterialData();
		if (materialData.water && m_options.waterMaterial.is_valid()) {
			return m_options.waterMaterial; // not cached: the tileset holds it
		}
		if (m_options.ignoreUnlit) {
			materialData.unlit = false;
		}
		// Lit geometry without normals cannot be shaded
		const bool forceUnshaded = !hasNormals && primitiveType == Mesh::PRIMITIVE_TRIANGLES;

		// Every texture the material uses is acquired with it, so a cached material
		// never outlives the images its key refers to.
		texture(materialData.baseColorImage);
		texture(materialData.emissiveImage);

		const std::string key = material_key(materialData, hasColors, forceUnshaded);
		Ref<StandardMaterial3D> material = m_cache.acquire(key);
		if (material.is_null()) {
			material = create_material(materialData, hasColors, m_textures);
			if (forceUnshaded) {
				material->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
			}
			if (materialData.light) {
				// The glTF strength is kept, so the tileset can rescale it (Cesium3DTileset::set_light_emission_scale)
				material->set_meta("emissive_strength", materialData.emissiveStrength);
				material->set_emission_energy_multiplier(materialData.emissiveStrength * m_options.lightEmissionScale);
				if (m_options.lightMaterials != nullptr) {
					m_options.lightMaterials->push_back(material->get_instance_id());
				}
			}
			m_cache.insert(key, material);
		}
		m_keys.push_back(key);
		return material;
	}

	/// The light sprites' material for a light material: its emission colour and strength.
	Ref<Material> light_sprite_material(int32_t materialIndex) {
		const TileMaterialData materialData = materialIndex >= 0 && materialIndex < static_cast<int32_t>(m_data.materials.size())
				? m_data.materials[materialIndex]
				: TileMaterialData();
		const std::string key = "light_sprite|" + material_key(materialData, false, false);
		Ref<ShaderMaterial> material = m_cache.acquire(key);
		if (material.is_null()) {
			material.instantiate();
			material->set_shader(m_options.lightSpriteShader);
			const Color colour = materialData.emissive != Color(0, 0, 0, 1) ? materialData.emissive : materialData.albedo;
			material->set_shader_parameter("color", Color(colour.r, colour.g, colour.b));
			material->set_meta("emissive_strength", materialData.emissiveStrength);
			material->set_shader_parameter("energy", materialData.emissiveStrength * m_options.lightEmissionScale);
			if (m_options.lightMaterials != nullptr) {
				m_options.lightMaterials->push_back(material->get_instance_id());
			}
			m_cache.insert(key, material);
		}
		m_keys.push_back(key);
		return material;
	}

	std::string material_key(const TileMaterialData& m, bool hasColors, bool forceUnshaded) const {
		std::string key = "mat:";
		auto append = [&](const auto& value) {
			key.append(reinterpret_cast<const char*>(&value), sizeof(value));
		};
		append(m.albedo);
		append(image_identity(m.baseColorImage));
		append(m.baseColorRepeat);
		append(m.metallic);
		append(m.roughness);
		append(m.emissive);
		append(image_identity(m.emissiveImage));
		append(m.emissiveStrength);
		append(m.light);
		append(m.unlit);
		append(m.alphaMode);
		append(m.alphaCutoff);
		append(m.doubleSided);
		append(hasColors);
		append(forceUnshaded);
		return key;
	}

private:
	const void* image_identity(int32_t imageIndex) const {
		return imageIndex >= 0 && imageIndex < static_cast<int32_t>(m_data.imageAssets.size()) ? m_data.imageAssets[imageIndex].get() : nullptr;
	}

	void texture(int32_t imageIndex) {
		if (imageIndex < 0 || imageIndex >= static_cast<int32_t>(m_textures.size()) || m_texturesDone[imageIndex]) {
			return;
		}
		m_texturesDone[imageIndex] = true;
		const TileResourceCache::ImageAssetPtr& asset = m_data.imageAssets[imageIndex];
		if (asset == nullptr) {
			return;
		}
		const std::string key = "tex:" + hex(reinterpret_cast<uintptr_t>(asset.get()));
		Ref<ImageTexture> texture = m_cache.acquire(key);
		if (texture.is_null()) {
			// The worker skips images that had a texture then; if it has been dropped
			// since, convert here.
			Ref<Image> image = m_data.images[imageIndex].is_valid() ? m_data.images[imageIndex] : to_godot_image(*asset);
			if (image.is_null()) {
				return;
			}
			texture = ImageTexture::create_from_image(image);
			m_cache.insert(key, texture, asset);
		}
		m_keys.push_back(key);
		m_textures[imageIndex] = texture;
	}

	const TileBuildData& m_data;
	TileMaterialOptions m_options;
	TileResourceCache& m_cache;
	std::vector<std::string>& m_keys;
	std::vector<Ref<ImageTexture>> m_textures;
	std::vector<bool> m_texturesDone;
};

Array surface_arrays(const TileSurfaceData& surface) {
	Array arrays;
	arrays.resize(Mesh::ARRAY_MAX);
	arrays[Mesh::ARRAY_VERTEX] = surface.vertices;
	arrays[Mesh::ARRAY_INDEX] = surface.indices;
	if (surface.hasNormals) {
		arrays[Mesh::ARRAY_NORMAL] = surface.normals;
	}
	if (surface.hasUv0) {
		arrays[Mesh::ARRAY_TEX_UV] = surface.uv0;
	}
	if (surface.hasUv1) {
		arrays[Mesh::ARRAY_TEX_UV2] = surface.uv1;
	}
	if (surface.hasColors) {
		arrays[Mesh::ARRAY_COLOR] = surface.colors;
	}
	return arrays;
}

} // namespace

bool CesiumGDModelLoader::tile_mesh_casts_shadows(const TileBuildData& data) {
	for (const TileSurfaceData& surface : data.surfaces) {
		const int32_t m = surface.materialIndex;
		if (m < 0 || m >= static_cast<int32_t>(data.materials.size()) || data.materials[m].castShadows) {
			return true;
		}
	}
	return false;
}

std::vector<Ref<ArrayMesh>> CesiumGDModelLoader::create_tile_meshes(const TileBuildData& data, const TileMaterialOptions& options, TileResourceCache& cache, std::vector<std::string>& acquiredKeys) {
	std::vector<Ref<ArrayMesh>> meshes;
	SharedResources shared(data, options, cache, acquiredKeys);

	Ref<ArrayMesh> mesh;
	for (const TileSurfaceData& surface : data.surfaces) {
		if (surface.vertices.is_empty() || surface.indices.is_empty()) {
			continue;
		}
		if (mesh.is_null() || mesh->get_surface_count() >= MAX_SURFACES_PER_MESH) {
			mesh.instantiate();
			meshes.push_back(mesh);
		}
		mesh->add_surface_from_arrays(surface.primitiveType, surface_arrays(surface));
		mesh->surface_set_material(mesh->get_surface_count() - 1, surface.lightSprites
						? shared.light_sprite_material(surface.materialIndex)
						: shared.material(surface.materialIndex, surface.hasColors, surface.hasNormals, surface.primitiveType));
	}
	return meshes;
}

std::vector<Ref<MultiMesh>> CesiumGDModelLoader::create_instanced_multimeshes(const TileBuildData& data, const TileMaterialOptions& options, TileResourceCache& cache, std::vector<std::string>& acquiredKeys, std::vector<bool>* castShadows) {
	std::vector<Ref<MultiMesh>> result;
	if (data.cells.empty()) {
		return result;
	}
	SharedResources shared(data, options, cache, acquiredKeys);

	// Prototype meshes, shared across tiles. Their materials are acquired on a hit
	// too, so the cached mesh never refers to a texture whose entry was dropped.
	std::vector<Ref<ArrayMesh>> prototypeMeshes(data.prototypes.size());
	for (size_t p = 0; p < data.prototypes.size(); ++p) {
		const PrototypeData& prototype = data.prototypes[p];
		std::vector<Ref<Material>> materials;
		std::string key = "proto:" + prototype.key;
		for (const TileSurfaceData& surface : prototype.surfaces) {
			if (surface.vertices.is_empty() || surface.indices.is_empty()) {
				continue;
			}
			Ref<Material> material = shared.material(surface.materialIndex, surface.hasColors, surface.hasNormals, surface.primitiveType);
			materials.push_back(material);
			key += "|" + hex(static_cast<uint64_t>(material->get_instance_id()));
		}
		if (materials.empty()) {
			continue;
		}
		Ref<ArrayMesh> mesh = cache.acquire(key);
		if (mesh.is_null()) {
			mesh.instantiate();
			size_t m = 0;
			for (const TileSurfaceData& surface : prototype.surfaces) {
				if (surface.vertices.is_empty() || surface.indices.is_empty()) {
					continue;
				}
				mesh->add_surface_from_arrays(surface.primitiveType, surface_arrays(surface));
				mesh->surface_set_material(mesh->get_surface_count() - 1, materials[m++]);
				if (mesh->get_surface_count() >= MAX_SURFACES_PER_MESH) {
					break;
				}
			}
			cache.insert(key, mesh);
		}
		acquiredKeys.push_back(key);
		prototypeMeshes[p] = mesh;
	}

	for (const InstanceCell& cell : data.cells) {
		if (cell.instanceCount <= 0 || cell.prototype < 0 || prototypeMeshes[cell.prototype].is_null()) {
			continue;
		}
		Ref<MultiMesh> multimesh;
		multimesh.instantiate();
		multimesh->set_transform_format(MultiMesh::TRANSFORM_3D);
		multimesh->set_use_colors(false);
		multimesh->set_use_custom_data(false);
		// The mesh before the instances: set after them, it costs ~10x more (0.7 ms per multimesh, on this thread)
		multimesh->set_mesh(prototypeMeshes[cell.prototype]);
		multimesh->set_instance_count(cell.instanceCount);
		// The bounds before the buffer: without them set_buffer computes them over every instance
		multimesh->set_custom_aabb(cell.aabb);
		multimesh->set_buffer(cell.transforms);
		result.push_back(multimesh);
		if (castShadows != nullptr) {
			bool casts = false;
			for (const TileSurfaceData& surface : data.prototypes[cell.prototype].surfaces) {
				const int32_t m = surface.materialIndex;
				casts = casts || m < 0 || m >= static_cast<int32_t>(data.materials.size()) || data.materials[m].castShadows;
			}
			castShadows->push_back(casts);
		}
	}
	return result;
}

Vector<Vector3> CesiumGDModelLoader::generate_normals(const Vector<Vector3>& vertices, const Vector<int32_t>& indices) {
	Vector<Vector3> normals;
	normals.resize(vertices.size());

	// Initialize all normals to zero
	for (int i = 0; i < normals.size(); i++) {
		normals.write[i] = Vector3(0, 0, 0);
	}

	// Calculate normals for each triangle
	for (int i = 0; i < indices.size(); i += 3) {
		Vector3 v0 = vertices[indices[i]];
		Vector3 v1 = vertices[indices[i + 1]];
		Vector3 v2 = vertices[indices[i + 2]];

		Vector3 normal = (v1 - v0).cross(v2 - v0).normalized();

		// Add the normal to all three vertices
		normals.write[indices[i]] += normal;
		normals.write[indices[i + 1]] += normal;
		normals.write[indices[i + 2]] += normal;
	}

	// Normalize all normals
	for (int i = 0; i < normals.size(); i++) {
		normals.write[i].normalize();
		normals.write[i] = normals[i] * -1;
	}

	return normals;
}

constexpr Mesh::PrimitiveType CesiumGDModelLoader::cesium_to_godot_primitive_mode(int32_t mode)
{
	using CesiumPrimitiveMode = CesiumGltf::MeshPrimitive::Mode;

	switch (mode) {
	case CesiumPrimitiveMode::TRIANGLES:
		// Add vertices to Godot mesh
		return Mesh::PRIMITIVE_TRIANGLES;
	case CesiumPrimitiveMode::LINES:
		return Mesh::PRIMITIVE_LINES;
	case CesiumPrimitiveMode::POINTS:
		return Mesh::PRIMITIVE_POINTS;
	case CesiumPrimitiveMode::LINE_STRIP:
		return Mesh::PRIMITIVE_LINE_STRIP;
	case CesiumPrimitiveMode::TRIANGLE_STRIP:
		return Mesh::PRIMITIVE_TRIANGLE_STRIP;
	default:
		return Mesh::PrimitiveType::PRIMITIVE_TRIANGLES;
	}
}

glm::dmat4x4 CesiumGDModelLoader::apply_rtc_center(const CesiumGltf::Model& gltf, const glm::dmat4x4& rootTransform) {
	const CesiumGltf::ExtensionCesiumRTC* cesiumRTC = gltf.getExtension<CesiumGltf::ExtensionCesiumRTC>();
	if (cesiumRTC == nullptr) {
		return rootTransform;
	}
	const std::vector<double>& rtcCenter = cesiumRTC->center;
	if (rtcCenter.size() != 3) {
		return rootTransform;
	}
	const double x = rtcCenter[0];
	const double y = rtcCenter[1];
	const double z = rtcCenter[2];
	const glm::dmat4x4 rtcTransform(
		glm::dvec4(1.0, 0.0, 0.0, 0.0),
		glm::dvec4(0.0, 1.0, 0.0, 0.0),
		glm::dvec4(0.0, 0.0, 1.0, 0.0),
		glm::dvec4(x, y, z, 1.0)
	);
	return rootTransform * rtcTransform;
}


glm::dmat4x4 CesiumGDModelLoader::apply_gltf_up_axis_transform(const CesiumGltf::Model& model, const glm::dmat4x4& rootTransform) {
	auto gltfUpAxisIt = model.extras.find("gltfUpAxis");
	if (gltfUpAxisIt == model.extras.end()) {
	// The default up-axis of glTF is the Y-axis, and no other
	// up-axis was specified. Transform the Y-axis to the Z-axis,
	// to match the 3D Tiles specification
	return rootTransform * CesiumGeometry::Transforms::Y_UP_TO_Z_UP;
	}
	const CesiumUtility::JsonValue& gltfUpAxis = gltfUpAxisIt->second;
	int gltfUpAxisValue = static_cast<int>(gltfUpAxis.getSafeNumberOrDefault(1));
	if (gltfUpAxisValue == static_cast<int>(CesiumGeometry::Axis::X)) {
		return rootTransform * CesiumGeometry::Transforms::X_UP_TO_Z_UP;
	} else if (gltfUpAxisValue == static_cast<int>(CesiumGeometry::Axis::Y)) {
		return rootTransform * CesiumGeometry::Transforms::Y_UP_TO_Z_UP;
	} else if (gltfUpAxisValue == static_cast<int>(CesiumGeometry::Axis::Z)) {
		// No transform required
	}
	return rootTransform;
}

Vector<int32_t> CesiumGDModelLoader::get_index_buffer_from_primitive(const CesiumGltf::MeshPrimitive& primitive, const CesiumGltf::Model& model, Error* error)
{
	Vector<int32_t> indices;

	const CesiumGltf::Accessor& indexAccessor = model.accessors[primitive.indices];
	const CesiumGltf::BufferView& indexBufferView = model.bufferViews[indexAccessor.bufferView];
	const CesiumGltf::Buffer& indexBuffer = model.buffers[indexBufferView.buffer];

	const std::byte* indexData = &indexBuffer.cesium.data[indexBufferView.byteOffset + indexAccessor.byteOffset];

	// Handle different index formats (unsigned short, unsigned byte, etc.)
	for (uint32_t i = 0; i < indexAccessor.count; ++i) {
		int32_t index = 0;
		if (indexAccessor.componentType == CesiumGltf::Accessor::ComponentType::UNSIGNED_SHORT) {
			index = *(reinterpret_cast<const uint16_t*>(indexData + i * sizeof(uint16_t)));
		}
		else if (indexAccessor.componentType == CesiumGltf::Accessor::ComponentType::UNSIGNED_INT) {
			index = *(reinterpret_cast<const uint32_t*>(indexData + i * sizeof(uint32_t)));
		}
		else if (indexAccessor.componentType == CesiumGltf::Accessor::ComponentType::UNSIGNED_BYTE) {
			index = *(reinterpret_cast<const uint8_t*>(indexData + i * sizeof(uint8_t)));
		}
		indices.push_back(index);
	}

	// Lastly, correct indices too
	while (indices.size() % 3 != 0) {
		indices.push_back(indices.get(indices.size() - 1)); // Duplicate the last index
	}

	return indices;
}


#if defined(CESIUM_GD_EXT)

Array CesiumGDModelLoader::generate_array_mesh_ext(const Vector<Vector3>& vertices, const Vector<int32_t>& indices, const Vector<Vector3>& normals, const Vector<Vector2>& textureCoords, const Vector<Vector2>& textureCoords2) {
	// Define them as packed arrays (TODO: make this switch at creation time to avoid copying data)
	PackedVector3Array packedVert;
	packedVert.resize(vertices.size());
	for (uint32_t i = 0; i < packedVert.size(); i++) {
		packedVert.set(i, vertices.get(i));
	}


	PackedInt32Array packedIndex;
	packedIndex.resize(indices.size());
	for (uint32_t i = 0; i < packedIndex.size(); i++) {
		packedIndex.set(i, indices.get(i));
	}


	PackedVector3Array packedNormals;
	packedNormals.resize(normals.size());
	for (uint32_t i = 0; i < packedNormals.size(); i++) {
		packedNormals.set(i, normals.get(i));
	}

	PackedVector2Array packedTexUvs;
	packedTexUvs.resize(textureCoords.size());
	for(uint32_t i = 0; i < packedTexUvs.size(); i++) {
		packedTexUvs.set(i, textureCoords.get(i));
	}

	PackedVector2Array packedTexUvs2;
	
	packedTexUvs2.resize(textureCoords2.size());
	for(uint32_t i = 0; i < packedTexUvs2.size(); i++) {
		packedTexUvs2.set(i, textureCoords2.get(i));
	}

	Array arrays;

	arrays.resize(ArrayMesh::ARRAY_MAX);
	arrays[ArrayMesh::ARRAY_VERTEX] = packedVert;
	arrays[ArrayMesh::ARRAY_INDEX] = packedIndex;

	if (!normals.is_empty()) {
		arrays[ArrayMesh::ARRAY_NORMAL] = packedNormals;
	}
	
	if (!textureCoords.is_empty()) {
		arrays[ArrayMesh::ARRAY_TEX_UV] = packedTexUvs;
	}

	if (!textureCoords2.is_empty()) {
		arrays[ArrayMesh::ARRAY_TEX_UV2] = packedTexUvs2;
	}
	return arrays;
}
#endif

Error CesiumGDModelLoader::apply_surface_to_mesh(const CesiumGltf::MeshPrimitive& meshPrimitive, Ref<ArrayMesh>& meshInstance, const Array& arrays)
{
	Mesh::PrimitiveType primitiveType = cesium_to_godot_primitive_mode(meshPrimitive.mode);
	meshInstance->add_surface_from_arrays(primitiveType, arrays);
	return Error::OK;
}

Error CesiumGDModelLoader::copy_material_properties(const CesiumGltf::Material& cesiumMaterial, Ref<StandardMaterial3D>& godotMaterial, const CesiumGltf::Model& modelReference)
{
	set_colors_and_texture(cesiumMaterial, godotMaterial, modelReference);

	BaseMaterial3D::CullMode cullMode = cesiumMaterial.doubleSided ? BaseMaterial3D::CULL_DISABLED : BaseMaterial3D::CULL_FRONT;
	BaseMaterial3D::Transparency alphaMode;

	if (cesiumMaterial.alphaMode == CesiumGltf::Material::AlphaMode::OPAQUE) {
		alphaMode = BaseMaterial3D::Transparency::TRANSPARENCY_DISABLED;
	}
	else if (cesiumMaterial.alphaMode == CesiumGltf::Material::AlphaMode::BLEND) {
		alphaMode = BaseMaterial3D::Transparency::TRANSPARENCY_ALPHA;
	}
	else {
		alphaMode = BaseMaterial3D::Transparency::TRANSPARENCY_ALPHA_SCISSOR;
	}

	godotMaterial->set_transparency(alphaMode);
	godotMaterial->set_cull_mode(cullMode);
	godotMaterial->set_name(cesiumMaterial.name.c_str());
	godotMaterial->set_alpha_antialiasing(BaseMaterial3D::ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE);
	godotMaterial->set_shading_mode(BaseMaterial3D::SHADING_MODE_PER_PIXEL);
	godotMaterial->set_flag(BaseMaterial3D::FLAG_USE_TEXTURE_REPEAT, false);
	return Error::OK;
}

void CesiumGDModelLoader::set_colors_and_texture(const CesiumGltf::Material& cesiumMaterial, Ref<StandardMaterial3D>& godotMaterial, const CesiumGltf::Model& modelReference)
{
	if (!cesiumMaterial.pbrMetallicRoughness.has_value()) {
		return;
	}

	const std::vector<double>& baseColorFactor = cesiumMaterial.pbrMetallicRoughness->baseColorFactor;

	if (baseColorFactor.size() >= RGBA_CHANNEL_COUNT) {
		// RGBA constructor
		Color baseColor(baseColorFactor.at(0), baseColorFactor.at(1), baseColorFactor.at(2), baseColorFactor.at(3));
		// GLTF uses linear space, Godot uses sRGB when presenting it to the screen
		baseColor = baseColor.linear_to_srgb();
		godotMaterial->set_albedo(baseColor);
	}

	// TODO: Check if specular or metallic here
	godotMaterial->set_specular(cesiumMaterial.pbrMetallicRoughness->metallicFactor);
	// godotMaterial->set_metallic(cesiumMaterial.pbrMetallicRoughness->metallicFactor);
	godotMaterial->set_roughness(cesiumMaterial.pbrMetallicRoughness->roughnessFactor);

	// TODO: Texture
	const std::optional<CesiumGltf::TextureInfo>& baseTexture = cesiumMaterial.pbrMetallicRoughness->baseColorTexture;
	if (!baseTexture.has_value()) {
		return;
	}
	// Something to get the texture

	const int32_t imageIndex = modelReference.textures.at(baseTexture->index).source;
	const CesiumGltf::Image& image = modelReference.images.at(imageIndex);
	Ref<Texture> textureToUse = CesiumGDTextureLoader::load_image_texture(*image.pAsset.get(), true, false);
	godotMaterial->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, textureToUse);
}

Error CesiumGDModelLoader::generate_normals(Vector<Vector3>* normalBuffer, const Vector<Vector3>& vertexBuffer, const Vector<int32_t>& indexBuffer, bool flip /*= false*/)
{
	ERR_FAIL_COND_V_MSG(!normalBuffer->is_empty(), Error::ERR_INVALID_PARAMETER, "Normal buffer must be empty to generate it!");

	for (int32_t vertex = 0; vertex < vertexBuffer.size(); vertex++) {
		normalBuffer->push_back(Vector3(0, 0, 0));
	}

	constexpr int32_t TRIANGLE_STEPPING = 3;

	for (int32_t index = 0; index < indexBuffer.size(); index += TRIANGLE_STEPPING) {
		const int32_t vertexA = indexBuffer[index];
		const int32_t vertexB = indexBuffer[index + 1];
		const int32_t vertexC = indexBuffer[index + 2];

		Vector3 edgeAB = vertexBuffer[vertexB] - vertexBuffer[vertexA];
		Vector3 edgeAC = vertexBuffer[vertexC] - vertexBuffer[vertexA];

		// The cross product is perpendicular to both input vectors (normal to the plane).
		// Flip the argument order if you need the opposite winding.    
		Vector3 areaWeightedNormal = edgeAB.cross(edgeAC);

		// Don't normalize this vector just yet. Its magnitude is proportional to the
		// area of the triangle (times 2), so this helps ensure tiny/skinny triangles
		// don't have an outsized impact on the final normal per vertex.

		// Accumulate this cross product into each vertex normal slot.
		normalBuffer->insert(vertexA, normalBuffer->get(vertexA) += areaWeightedNormal);
		normalBuffer->insert(vertexB, normalBuffer->get(vertexB) += areaWeightedNormal);
		normalBuffer->insert(vertexC, normalBuffer->get(vertexC) += areaWeightedNormal);
	}

	// Finally, normalize all the sums to get a unit-length, area-weighted average.
	for (int32_t vertex = 0; vertex < vertexBuffer.size(); vertex++) {
		normalBuffer->insert(vertex, normalBuffer->get(vertex).normalized());
	}
	return Error::OK;
}

Error CesiumGDModelLoader::parse_gltf(const String& assetPath, CesiumGltfReader::GltfReaderResult* out)
{
	// Get the GLTF mesh
	Error err;
	Ref<FileAccess> assetRef = open_file_access_with_err(assetPath, FileAccess::READ, &err);

	if (err != Error::OK) {
		ERR_PRINT(String("Error loading gltf from disk: ") + REFLECT_ERR_NAME(err));
		return err;
	}

	// Get the raw data as a gsl span to pass it onto the GLTF reader for Cesium
	PackedByteArray rawData = assetRef->get_buffer(assetRef->get_length());
	std::byte* dataPtr = reinterpret_cast<std::byte*>(rawData.ptrw());
	std::span<const std::byte> dataSpan(dataPtr, rawData.size());

	CesiumGltfReader::GltfReader reader;
	CesiumGltfReader::GltfReaderOptions options = {};
	options.applyTextureTransform = true;
	options.decodeDraco = true;
	// options.decodeDraco = true;
	*out = reader.readGltf(dataSpan, options);
	ERR_FAIL_COND_V_MSG(!out->errors.empty(), Error::ERR_FILE_CORRUPT, "Cannot read 3D tile!");

	return OK;
}
