#include "toaster_editor/asset/editor_asset_manager.hpp"
#include "toaster_editor/asset/ddc.hpp"
#include "toaster_editor/shader_library.hpp"
#include "toaster_editor/samplers.hpp"

#include <execution>
#include <print>
#include <fstream>

#include <toast_gpu/api.hpp>
#include <toast_gpu/frame.hpp>
#include <toast_gpu/upload.hpp>

#include <toast_lib/buffer.hpp>

#include <stb/stb_image.h>
#include <ktx.h>

#include <simdjson.h>

#include <fastgltf/core.hpp>
#include <fastgltf/types.hpp>
#include <fastgltf/tools.hpp>

#include <meshoptimizer.h>
#include <taskflow/algorithm/for_each.hpp>

namespace fastgltf
{
	template<>
	struct ElementTraits<toaster::math::Float2> : ElementTraitsBase<toaster::math::Float2, AccessorType::Vec2, float32>
	{
	};

	template<>
	struct ElementTraits<toaster::math::Float3> : ElementTraitsBase<toaster::math::Float3, AccessorType::Vec3, float32>
	{
	};

	template<>
	struct ElementTraits<toaster::math::Float4> : ElementTraitsBase<toaster::math::Float4, AccessorType::Vec4, float32>
	{
	};
}

namespace tste
{
	static auto _parse_hex_asset_id(StringView p_str, AssetID &p_out_id) -> bool
	{
		if (p_str.size() != 18ull || !p_str.starts_with("0x"))
			return false;

		AssetID    id{c_invalidAssetId};
		const auto [ptr, ec]{std::from_chars(p_str.data() + 2ull, p_str.data() + p_str.size(), id, 16)};
		if (ec != std::errc{})
			return false;

		p_out_id = id;
		return true;
	}

	static constexpr CString c_defaultMaterialDataTemplate{
		"{{\n" "\t\"version\": 1,\n" "\t\"albedoColour\": [{}, {}, {}, {}],\n" "\t\"roughness\": {},\n" "\t\"metalness\": {},\n" "\t\"backfaceCulling\": {},\n"
		"\t\"transparent\": {},\n" "\t\"textures\": {{\n" "\t\t\"albedoMap\": \"0x{:016x}\",\n" "\t\t\"normalMap\": \"0x{:016x}\",\n"
		"\t\t\"roughnessMap\": \"0x{:016x}\",\n" "\t\t\"metalnessMap\": \"0x{:016x}\"\n" "\t}}\n" "}}\n",
	};

	static auto _decode_texture_from_disk(const std::filesystem::path &p_path, const TextureImportSettings &p_import_settings, DecodedTexturePayload *p_payload) -> bool
	{
		int32 width{0};
		int32 height{0};
		int32 num_channels{0};

		uint8 *pixel_data{stbi_load(p_path.string().c_str(), &width, &height, &num_channels, STBI_rgb_alpha)};
		if (!pixel_data)
		{
			TST_LOG_ERROR("stbi_load failed to load texture's pixel data: ", p_path.string());
			return false;
		}

		if (width == 0 || height == 0)
		{
			TST_LOG_ERROR("Loaded texture has invalid dimensions: [{}, {}]", width, height);
			stbi_image_free(pixel_data);
			return false;
		}

		// TODO: Generate mips
		const uint32 mip_levels{1u};

		const gpu::EFormat format{p_import_settings.srgb ? gpu::EFormat::eR8G8B8A8Srgb : gpu::EFormat::eR8G8B8A8Unorm};

		if (!p_import_settings.srgb)
			TST_LOG_INFO("Decoding normal map: {}", p_path.string());
		const uint32 vk_format{gpu::vk_format_from_format(format)};

		ktxTextureCreateInfo ktx_texture_create_info{
			.vkFormat = vk_format,
			.baseWidth = static_cast<uint32>(width),
			.baseHeight = static_cast<uint32>(height),
			.baseDepth = 1u,
			.numDimensions = 2u,
			.numLevels = mip_levels,
			.numLayers = 1u,
			.numFaces = 1u,
			.isArray = false,
			.generateMipmaps = false
		};

		ktx_error_code_e error_code{ktxTexture2_Create(&ktx_texture_create_info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &p_payload->ktxTexture)};
		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to create ktx texture from stb image data");
			stbi_image_free(pixel_data);
			return false;
		}

		const uint64 image_size{static_cast<uint64>(width) * static_cast<uint64>(height) * sizeof(uint32)};
		error_code = ktxTexture_SetImageFromMemory(ktxTexture(p_payload->ktxTexture), 0, 0, 0, pixel_data, image_size);
		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to fill ktx texture's base mip level with data");
			stbi_image_free(pixel_data);
			return false;
		}

		stbi_image_free(pixel_data);

		// TODO: Allow import settings to dictate compression properties
		ktxBasisParams basis_params{};
		basis_params.structSize  = sizeof(basis_params);
		basis_params.threadCount = 1u;
		basis_params.uastcFlags  = KTX_PACK_UASTC_LEVEL_FASTEST;
		basis_params.codec       = KTX_BASIS_CODEC_UASTC_LDR_4x4;
		basis_params.uastcRDO    = false;
		basis_params.normalMap   = false;
		basis_params.preSwizzle  = false;
		basis_params.noSSE       = false;
		error_code               = ktxTexture2_CompressBasisEx(p_payload->ktxTexture, &basis_params);

		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to apply basic universal supercompression to texture");
			return false;
		}

		// error_code = ktxTexture2_DeflateZstd(p_payload->ktxTexture, 3u);
		// if (error_code != KTX_SUCCESS)
		// {
		// 	TST_LOG_ERROR("Failed to deflate texture");
		// 	return false;
		// }

		return true;
	}

	auto _material_asset_data_serialise(const std::filesystem::path &p_dst_path, const MaterialAssetData &p_data) -> bool
	{
		std::ofstream out_file{p_dst_path, std::ios::out | std::ios::trunc};
		if (!out_file.is_open())
			return false;

		std::print(out_file, c_defaultMaterialDataTemplate, p_data.albedoColour.x, p_data.albedoColour.y, p_data.albedoColour.z, p_data.albedoColour.w, p_data.roughness,
				   p_data.metalness, static_cast<bool>(p_data.flags & rnd::EMaterialFlagBits::eBackfaceCulling),
				   static_cast<bool>(p_data.flags & rnd::EMaterialFlagBits::eTransparent), p_data.textureIds[rnd::EMaterialTextureType::eAlbedoMap],
				   p_data.textureIds[rnd::EMaterialTextureType::eNormalMap], p_data.textureIds[rnd::EMaterialTextureType::eRoughnessMap],
				   p_data.textureIds[rnd::EMaterialTextureType::eMetalnessMap]);

		return out_file.good();
	}

	// Parses the .tmat file
	auto _decode_material_from_disk(const std::filesystem::path &p_path, DecodedMaterialPayload *p_payload) -> bool
	{
		simdjson::padded_string json;
		if (simdjson::padded_string::load(p_path.string()).get(json) != simdjson::SUCCESS)
			return false;

		thread_local simdjson::ondemand::parser parser;
		simdjson::ondemand::document            doc;
		if (parser.iterate(json).get(doc) != simdjson::SUCCESS)
			return false;

		uint64 version{0ull};
		if (doc["version"].get_uint64().get(version) != simdjson::SUCCESS || version != 1ull)
			return false;

		simdjson::ondemand::array colour_arr;
		if (doc["albedoColour"].get_array().get(colour_arr) == simdjson::SUCCESS)
		{
			uint32             index{0u};
			Array<float32, 4u> colour{1.0f, 1.0f, 1.0f, 1.0f};
			for (auto elem: colour_arr)
			{
				float64 value{1.0};
				if (index < 4u && elem.get_double().get(value) == simdjson::SUCCESS)
					colour[index++] = static_cast<float32>(value);

				p_payload->assetData.albedoColour = math::Float4{colour.data()};
			}
		}

		float64 scalar{0.0};
		if (doc["roughness"].get_double().get(scalar) == simdjson::SUCCESS)
			p_payload->assetData.roughness = static_cast<float32>(scalar);
		if (doc["metalness"].get_double().get(scalar) == simdjson::SUCCESS)
			p_payload->assetData.metalness = static_cast<float32>(scalar);

		bool flag{false};
		if (doc["backfaceCulling"].get_bool().get(flag) == simdjson::SUCCESS)
			p_payload->assetData.flags |= flag ? rnd::EMaterialFlagBits::eBackfaceCulling : rnd::EMaterialFlagBits{0u};
		if (doc["transparent"].get_bool().get(flag) == simdjson::SUCCESS)
			p_payload->assetData.flags |= flag ? rnd::EMaterialFlagBits::eTransparent : rnd::EMaterialFlagBits{0u};

		simdjson::ondemand::object textures_obj;
		if (doc["textures"].get_object().get(textures_obj) == simdjson::SUCCESS)
		{
			StringView id_str;
			if (textures_obj["albedoMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eAlbedoMap]);
			if (textures_obj["normalMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eNormalMap]);
			if (textures_obj["roughnessMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eRoughnessMap]);
			if (textures_obj["metalnessMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eMetalnessMap]);
		}

		return true;
	}

	auto generate_geometry_data(const Vector<rnd::MeshVertex> &p_vertices, const Vector<uint32> &    p_indices, uint16               p_material_index,
								Vector<rnd::MeshVertex> &      p_out_vertices, Vector<rnd::Meshlet> &p_out_meshlets, Vector<uint32> &p_out_meshlet_vertices,
								Vector<uint8> &                p_out_meshlet_triangles) -> void
	{
		static constexpr uint64  maxVertices{64u};
		static constexpr uint64  maxTriangles{128u};
		static constexpr float32 coneWeight{0.0f};

		Vector<uint32> remap(p_vertices.size());
		const uint64   unique_vertex_count{
			meshopt_generateVertexRemap(remap.data(), p_indices.data(), p_indices.size(), p_vertices.data(), p_vertices.size(), sizeof(rnd::MeshVertex))
		};

		Vector<rnd::MeshVertex> optimised_vertices(unique_vertex_count);
		Vector<uint32>          optimised_indices(p_indices.size());

		meshopt_remapIndexBuffer(optimised_indices.data(), p_indices.data(), p_indices.size(), remap.data());
		meshopt_remapVertexBuffer(optimised_vertices.data(), p_vertices.data(), p_vertices.size(), sizeof(rnd::MeshVertex), remap.data());

		meshopt_optimizeVertexCache(optimised_indices.data(), optimised_indices.data(), optimised_indices.size(), optimised_vertices.size());
		meshopt_optimizeVertexFetch(optimised_vertices.data(), optimised_indices.data(), optimised_indices.size(), optimised_vertices.data(), optimised_vertices.size(),
									sizeof(rnd::MeshVertex));

		const uint64 max_meshlets{meshopt_buildMeshletsBound(optimised_indices.size(), maxVertices, maxTriangles)};

		Vector<meshopt_Meshlet> local_meshlets(max_meshlets);
		Vector<uint32>          local_meshlet_vertices(max_meshlets * maxVertices);
		Vector<uint8>           local_meshlet_triangles(max_meshlets * maxTriangles * 3u);

		const uint64 meshlet_count{
			meshopt_buildMeshlets(local_meshlets.data(), local_meshlet_vertices.data(), local_meshlet_triangles.data(), optimised_indices.data(),
								  optimised_indices.size(), &optimised_vertices[0u].position.x, optimised_vertices.size(), sizeof(rnd::MeshVertex), maxVertices,
								  maxTriangles, coneWeight)
		};

		// Shrink the meshlet data to the actual packed counts.
		local_meshlets.resize(meshlet_count);
		uint64 meshlet_vertex_count{0u};
		uint64 meshlet_triangle_count{0u};
		for (const meshopt_Meshlet &meshlet: local_meshlets)
		{
			meshlet_vertex_count   = std::max(meshlet_vertex_count, static_cast<uint64>(meshlet.vertex_offset) + static_cast<uint64>(meshlet.vertex_count));
			meshlet_triangle_count = std::max(meshlet_triangle_count, static_cast<uint64>(meshlet.triangle_offset) + static_cast<uint64>(meshlet.triangle_count) * 3ull);
		}
		local_meshlet_vertices.resize(meshlet_vertex_count);
		local_meshlet_triangles.resize(meshlet_triangle_count);

		const uint32 global_vertex_offset{static_cast<uint32>(p_out_vertices.size())};
		p_out_vertices.insert(p_out_vertices.end(), optimised_vertices.begin(), optimised_vertices.end());

		const uint64 global_meshlet_offset{p_out_meshlets.size()};
		p_out_meshlets.resize(global_meshlet_offset + meshlet_count);

		const uint64 global_meshlet_vertex_offset{p_out_meshlet_vertices.size()};
		const uint64 global_meshlet_triangle_offset{p_out_meshlet_triangles.size()};

		for (uint64 m{0u}; m < meshlet_count; ++m)
		{
			const meshopt_Meshlet &local_meshlet{local_meshlets[m]};

			const meshopt_Bounds meshlet_bounds{
				meshopt_computeMeshletBounds(&local_meshlet_vertices[local_meshlet.vertex_offset], &local_meshlet_triangles[local_meshlet.triangle_offset],
											 local_meshlet.triangle_count, &p_out_vertices[global_vertex_offset].position.x, optimised_vertices.size(),
											 sizeof(rnd::MeshVertex))
			};

			rnd::Meshlet &meshlet{p_out_meshlets[global_meshlet_offset + m]};
			meshlet.vertexOffset   = static_cast<uint32>(global_meshlet_vertex_offset) + local_meshlet.vertex_offset;
			meshlet.triangleOffset = static_cast<uint32>(global_meshlet_triangle_offset) + local_meshlet.triangle_offset;
			meshlet.vertexCount    = local_meshlet.vertex_count;
			meshlet.triangleCount  = local_meshlet.triangle_count;
			meshlet.materialIndex  = p_material_index;
			meshlet.boundingSphere = {meshlet_bounds.center[0u], meshlet_bounds.center[1u], meshlet_bounds.center[2u], meshlet_bounds.radius};
		}

		for (uint32 &vertex_index: local_meshlet_vertices)
			vertex_index += global_vertex_offset;

		p_out_meshlet_vertices.insert(p_out_meshlet_vertices.end(), local_meshlet_vertices.begin(), local_meshlet_vertices.end());
		p_out_meshlet_triangles.insert(p_out_meshlet_triangles.end(), local_meshlet_triangles.begin(), local_meshlet_triangles.end());
	}

	[[nodiscard]] auto TST_MATH_CALLCONV load_gltf_mesh(const fastgltf::Asset &  p_asset, const fastgltf::Mesh &p_mesh, std::span<const AssetID> p_scene_material_ids,
														Vector<rnd::MeshVertex> &p_out_mesh_vertices, Vector<rnd::Meshlet> &p_out_mesh_meshlets,
														Vector<uint32> &         p_out_mesh_meshlet_vertices, Vector<uint8> &p_out_mesh_meshlet_indices,
														Vector<AssetID> &        p_out_mesh_materials, math::Float4 &p_out_bounding_sphere) -> bool
	{
		math::Vector min_bounds{XMVectorReplicate(FLT_MAX)};
		math::Vector max_bounds{XMVectorReplicate(-FLT_MAX)};

		for (const auto &primitive: p_mesh.primitives)
		{
			if (primitive.type != fastgltf::PrimitiveType::Triangles || !primitive.indicesAccessor.has_value())
				continue;

			AssetID material_id{c_defaultMaterialId};
			if (primitive.materialIndex.has_value())
			{
				const uint64 gltf_material_index{primitive.materialIndex.value()};
				if (gltf_material_index < p_scene_material_ids.size())
					material_id = p_scene_material_ids[gltf_material_index];
				else
				{
					TST_LOG_ERROR("Material index out of bounds. Material index: {} | scene materials size: {}", gltf_material_index, p_scene_material_ids.size());
				}
			}

			uint16 local_material_index{0u};
			if (auto material_it{std::ranges::find(p_out_mesh_materials, material_id)}; material_it != p_out_mesh_materials.end())
				local_material_index = static_cast<uint16>(std::distance(p_out_mesh_materials.begin(), material_it));
			else
			{
				local_material_index = static_cast<uint16>(p_out_mesh_materials.size());
				p_out_mesh_materials.push_back(material_id);
			}

			const auto pos_it{primitive.findAttribute("POSITION")};
			if (pos_it == primitive.attributes.end())
				continue;

			const auto &pos_accessor{p_asset.accessors[pos_it->accessorIndex]};

			if (pos_accessor.min.has_value() && pos_accessor.max.has_value())
			{
				const auto & min_values{pos_accessor.min.value()};
				const auto & max_values{pos_accessor.max.value()};
				math::Vector min_vector{
					XMVectorSet(static_cast<float32>(min_values.get<float64>(0u)), static_cast<float32>(min_values.get<float64>(1u)),
								static_cast<float32>(min_values.get<float64>(2u)), 0.0f)
				};
				math::Vector max_vector{
					XMVectorSet(static_cast<float32>(max_values.get<float64>(0u)), static_cast<float32>(max_values.get<float64>(1u)),
								static_cast<float32>(max_values.get<float64>(2u)), 0.0f)
				};

				min_bounds = XMVectorMin(min_bounds, min_vector);
				max_bounds = XMVectorMax(max_bounds, max_vector);
			}

			Vector<rnd::MeshVertex> primitive_vertices(pos_accessor.count);

			fastgltf::iterateAccessorWithIndex<math::Float3>(p_asset, pos_accessor, [&primitive_vertices](math::Float3 p_pos, std::size_t p_idx) -> void
			{
				primitive_vertices[p_idx].position = p_pos;
			});

			if (const auto normal_it{primitive.findAttribute("NORMAL")}; normal_it != primitive.attributes.end())
			{
				fastgltf::iterateAccessorWithIndex<math::Float3>(p_asset, p_asset.accessors[normal_it->accessorIndex],
																 [&primitive_vertices](math::Float3 p_normal, std::size_t p_idx) -> void
																 {
																	 primitive_vertices[p_idx].normal = p_normal;
																 });
			}

			if (const auto texcoord_it{primitive.findAttribute("TEXCOORD_0")}; texcoord_it != primitive.attributes.end())
			{
				fastgltf::iterateAccessorWithIndex<math::Float2>(p_asset, p_asset.accessors[texcoord_it->accessorIndex],
																 [&primitive_vertices](math::Float2 p_texcoord, std::size_t p_idx) -> void
																 {
																	 primitive_vertices[p_idx].texCoord = p_texcoord;
																 });
			}

			if (const auto tangent_it{primitive.findAttribute("TANGENT")}; tangent_it != primitive.attributes.end())
			{
				fastgltf::iterateAccessorWithIndex<math::Float4>(p_asset, p_asset.accessors[tangent_it->accessorIndex],
																 [&primitive_vertices](math::Float4 p_tangent, std::size_t p_idx) -> void
																 {
																	 rnd::MeshVertex &vertex{primitive_vertices[p_idx]};
																	 math::Vector     tangent{XMLoadFloat4(&p_tangent)};
																	 math::Vector     normal{XMLoadFloat3(&vertex.normal)};

																	 math::Vector bitangent{XMVector3Cross(normal, tangent)};
																	 bitangent = XMVectorScale(bitangent, XMVectorGetW(tangent));

																	 XMStoreFloat3(&vertex.tangent, tangent);
																	 XMStoreFloat3(&vertex.bitangent, bitangent);
																 });
			}

			auto &         index_accessor{p_asset.accessors[primitive.indicesAccessor.value()]};
			Vector<uint32> primitive_indices(index_accessor.count);
			fastgltf::iterateAccessorWithIndex<uint32>(p_asset, index_accessor, [&primitive_indices](uint32 p_index, std::size_t p_idx) -> void
			{
				primitive_indices[p_idx] = p_index;
			});

			generate_geometry_data(primitive_vertices, primitive_indices, local_material_index, p_out_mesh_vertices, p_out_mesh_meshlets, p_out_mesh_meshlet_vertices,
								   p_out_mesh_meshlet_indices);
		}

		math::Vector  bounds_center{(min_bounds + max_bounds) * 0.5f};
		math::Vector  extent{max_bounds - bounds_center};
		const float32 radius{XMVectorGetX(XMVector3Length(extent))};
		XMStoreFloat4(&p_out_bounding_sphere, XMVectorSet(XMVectorGetX(bounds_center), XMVectorGetY(bounds_center), XMVectorGetZ(bounds_center), radius));

		return true;
	}

	auto _decode_embedded_gltf_texture(const fastgltf::Asset &p_asset, uint32 p_index, const TextureImportSettings &p_import_settings,
									   DecodedTexturePayload *p_payload) -> bool
	{
		if (p_index >= p_asset.images.size())
			return false;

		const fastgltf::Image &image{p_asset.images[p_index]};

		int32  width{0};
		int32  height{0};
		int32  num_channels{0};
		uint8 *pixels{nullptr};

		std::visit(fastgltf::visitor{
					   []([[maybe_unused]] auto &p_arg) -> void
					   {
					   },
					   [&](const fastgltf::sources::Array &p_array) -> void
					   {
						   pixels = stbi_load_from_memory(reinterpret_cast<const uint8 *>(p_array.bytes.data()), static_cast<int32>(p_array.bytes.size()), &width,
														  &height, &num_channels, STBI_rgb_alpha);
					   },
					   [&](const fastgltf::sources::BufferView &p_array) -> void
					   {
						   const auto &buffer_view{p_asset.bufferViews[p_array.bufferViewIndex]};
						   const auto &buffer{p_asset.buffers[buffer_view.bufferIndex]};

						   std::visit(fastgltf::visitor{
										  [](auto &arg)
										  {
										  },
										  [&](const fastgltf::sources::Array &array) -> void
										  {
											  pixels = stbi_load_from_memory(reinterpret_cast<const uint8 *>(array.bytes.data() + buffer_view.byteOffset),
																			 static_cast<int32>(buffer_view.byteLength), &width, &height, &num_channels, STBI_rgb_alpha);
										  },
										  [&](const fastgltf::sources::ByteView &byteView) -> void
										  {
											  pixels = stbi_load_from_memory(reinterpret_cast<const uint8 *>(byteView.bytes.data() + buffer_view.byteOffset),
																			 static_cast<int32>(buffer_view.byteLength), &width, &height, &num_channels, STBI_rgb_alpha);
										  }
									  }, buffer.data);
					   }
				   }, image.data);

		if (!pixels || width == 0 || height == 0)
		{
			stbi_image_free(pixels);
			return false;
		}

		// TODO: Generate mips
		const uint32 mip_levels{1u};

		const gpu::EFormat format{p_import_settings.srgb ? gpu::EFormat::eR8G8B8A8Srgb : gpu::EFormat::eR8G8B8A8Unorm};

		if (!p_import_settings.srgb)
		{
			TST_LOG_INFO("Decoding embedded normal map");
		}
		const uint32 vk_format{gpu::vk_format_from_format(format)};

		ktxTextureCreateInfo ktx_texture_create_info{
			.vkFormat = vk_format,
			.baseWidth = static_cast<uint32>(width),
			.baseHeight = static_cast<uint32>(height),
			.baseDepth = 1u,
			.numDimensions = 2u,
			.numLevels = mip_levels,
			.numLayers = 1u,
			.numFaces = 1u,
			.isArray = false,
			.generateMipmaps = false
		};

		ktxTexture2 *    ktx_texture{nullptr};
		ktx_error_code_e error_code{ktxTexture2_Create(&ktx_texture_create_info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &ktx_texture)};
		if (error_code != KTX_SUCCESS)
		{
			stbi_image_free(pixels);
			return false;
		}

		const uint64 image_size{static_cast<uint64>(width) * static_cast<uint64>(height) * sizeof(uint32)};
		error_code = ktxTexture_SetImageFromMemory(ktxTexture(ktx_texture), 0, 0, 0, pixels, image_size);
		if (error_code != KTX_SUCCESS)
		{
			stbi_image_free(pixels);
			return false;
		}

		stbi_image_free(pixels);

		// TODO: Allow import settings to dictate compression properties
		// error_code = ktxTexture2_CompressBasis(ktx_texture, 128u);
		// if (error_code != KTX_SUCCESS)
		// {
		// ktxTexture_Destroy(ktxTexture(ktx_texture));
		// return false;
		// }

		// error_code = ktxTexture2_WriteToMemory(ktx_texture, &p_payload->ktxData, &p_payload->ktxDataSize);
		// if (error_code != KTX_SUCCESS)
		// {
		// 	ktxTexture_Destroy(ktxTexture(ktx_texture));
		// 	return false;
		// }

		// ktxTexture_Destroy(ktxTexture(ktx_texture));

		return true;
	}

	auto _resolve_gltf_texture_asset_id(const fastgltf::Asset &        p_gltf, uint32 p_index, const std::filesystem::path &p_gltf_dir, const AssetRegistry &p_registry,
										std::span<const SubAssetEntry> p_sub_assets) -> AssetID
	{
		if (p_index >= p_gltf.textures.size())
			return c_errorTextureId;

		const fastgltf::Texture &texture{p_gltf.textures[p_index]};
		if (!texture.imageIndex.has_value())
			return c_errorTextureId;

		const uint32 image_index{static_cast<uint32>(texture.imageIndex.value())};
		if (image_index >= p_gltf.images.size())
			return c_errorTextureId;

		const fastgltf::Image &image{p_gltf.images[image_index]};

		if (const auto uri{std::get_if<fastgltf::sources::URI>(&image.data)})
		{
			const std::filesystem::path relative_uri{uri->uri->path()};
			const std::filesystem::path full_texture_path{p_gltf_dir / relative_uri};

			TST_LOG_TRACE("Found GLTF texture {}", full_texture_path.string());
			return asset_registry_get_from_path(p_registry, full_texture_path);
		}

		for (const auto &sub_asset: p_sub_assets)
		{
			if (sub_asset.type == EAssetType::eTexture && sub_asset.index == image_index)
				return sub_asset.id;
		}

		return c_errorTextureId;
	}

	auto _decode_gltf_material(const fastgltf::Asset &        p_gltf, uint32 p_index, const std::filesystem::path &p_gltf_dir, const AssetRegistry &p_registry,
							   std::span<const SubAssetEntry> p_sub_assets, DecodedMaterialPayload *p_out_payload) -> bool
	{
		if (p_index >= p_gltf.materials.size())
			return false;

		const fastgltf::Material &material{p_gltf.materials[p_index]};

		p_out_payload->assetData.albedoColour = math::Float4{material.pbrData.baseColorFactor.data()};
		p_out_payload->assetData.flags        = rnd::EMaterialFlagBits::eBackfaceCulling;

		if (material.alphaMode != fastgltf::AlphaMode::Opaque)
			p_out_payload->assetData.flags |= rnd::EMaterialFlagBits::eTransparent;

		p_out_payload->assetData.roughness = material.pbrData.roughnessFactor;
		p_out_payload->assetData.metalness = 1.0f - material.pbrData.metallicFactor;
		if (material.doubleSided)
			p_out_payload->assetData.flags &= ~rnd::EMaterialFlagBits::eBackfaceCulling;

		p_out_payload->assetData.textureIds.fill(c_invalidAssetId);

		if (material.pbrData.baseColorTexture.has_value())
		{
			p_out_payload->assetData.textureIds[rnd::EMaterialTextureType::eAlbedoMap] =
					_resolve_gltf_texture_asset_id(p_gltf, material.pbrData.baseColorTexture->textureIndex, p_gltf_dir, p_registry, p_sub_assets);
		}
		else
		{
			TST_LOG_WARN("GLTF material {} has no albedo map", p_index);
		}

		if (material.normalTexture.has_value())
		{
			p_out_payload->assetData.textureIds[rnd::EMaterialTextureType::eNormalMap] = _resolve_gltf_texture_asset_id(p_gltf, material.normalTexture->textureIndex,
																														p_gltf_dir, p_registry, p_sub_assets);
		}

		// TODO: GLTF metallic roughness...

		return true;
	}

	auto _decode_gltf_static_mesh(const fastgltf::Asset &   p_gltf, uint32 p_index, std::span<const AssetID> p_scene_materials,
								  DecodedStaticMeshPayload *p_out_payload) -> bool
	{
		if (p_index >= p_gltf.meshes.size())
			return false;

		return load_gltf_mesh(p_gltf, p_gltf.meshes[p_index], p_scene_materials, p_out_payload->vertices, p_out_payload->meshlets, p_out_payload->meshletVertices,
							  p_out_payload->meshletTriangles, p_out_payload->materialIds, p_out_payload->boundingSphere);
	}

	auto _visit_node(const fastgltf::Asset &p_gltf, uint64 p_node_index, uint32 p_parent_index, std::span<const AssetID> p_mesh_ids,
					 Vector<PrefabNode> &   p_out_prefab_nodes) -> void
	{
		if (p_node_index >= p_gltf.nodes.size())
			return;

		const fastgltf::Node &node{p_gltf.nodes[p_node_index]};
		const uint32          current_index{static_cast<uint32>(p_out_prefab_nodes.size())};

		PrefabNode &dst_node{p_out_prefab_nodes.emplace_back()};
		dst_node.name        = node.name.empty() ? String{std::format("Node_({})", p_node_index)} : String{node.name};
		dst_node.parentIndex = p_parent_index;

		std::visit(fastgltf::visitor{
					   [&dst_node](const fastgltf::TRS &p_trs)
					   {
						   dst_node.translation = math::Float3{p_trs.translation.data()};
						   dst_node.orientation = math::Float4{p_trs.rotation.data()};
						   dst_node.scale       = math::Float3{p_trs.scale.data()};
					   },
					   [&dst_node](const fastgltf::math::fmat4x4 &p_matrix)
					   {
						   math::Vector translation;
						   math::Vector orientation;
						   math::Vector scale;

						   math::Float4x4 matrix{p_matrix.data()};
						   math::Matrix   transform{XMLoadFloat4x4(&matrix)};
						   if (XMMatrixDecompose(&scale, &orientation, &translation, transform))
						   {
							   XMStoreFloat3(&dst_node.translation, translation);
							   XMStoreFloat4(&dst_node.orientation, orientation);
							   XMStoreFloat3(&dst_node.scale, scale);
						   }
					   }
				   }, node.transform);

		if (node.meshIndex.has_value())
		{
			const uint64 mesh_index{node.meshIndex.value()};
			if (mesh_index < p_mesh_ids.size() && p_mesh_ids[mesh_index] != c_invalidAssetId)
			{
				dst_node.meshId = p_mesh_ids[mesh_index];
				dst_node.flags  |= EPrefabNodeFlagBits::eHasMesh;
			}
		}

		if (node.lightIndex.has_value())
		{
			const uint64 light_index{node.lightIndex.value()};
			if (light_index < p_gltf.lights.size() && p_gltf.lights[light_index].type == fastgltf::LightType::Point)
			{
				const fastgltf::Light &light{p_gltf.lights[light_index]};
				dst_node.pointLightColour    = math::Float3{light.color.data()};
				dst_node.pointLightIntensity = light.intensity;
				dst_node.flags               |= EPrefabNodeFlagBits::eHasPointLight;
			}
		}

		for (const uint64 child_node_index: node.children)
			_visit_node(p_gltf, child_node_index, current_index, p_mesh_ids, p_out_prefab_nodes);
	}

	auto _flatten_gltf_scene_node_hierarchy(const fastgltf::Asset &p_gltf, const PrefabImportSettings &p_prefab_import_settings,
											Vector<PrefabNode> &   p_out_prefab_nodes) -> void
	{
		if (p_gltf.scenes.empty())
			return;

		// Gather all the static mesh sub-assets from the parent prefab.
		Vector<AssetID> mesh_ids(p_gltf.meshes.size(), c_invalidAssetId);
		for (const auto &sub_asset: p_prefab_import_settings.subAssets)
		{
			if (sub_asset.type == EAssetType::eStaticMesh && sub_asset.index < mesh_ids.size())
				mesh_ids[sub_asset.index] = sub_asset.id;
		}

		// Only use the default GLTF scene.
		const uint64 scene_index{p_gltf.defaultScene.value_or(0ull)};
		if (scene_index >= p_gltf.scenes.size())
			return;

		// Recursively calls _visit_node on all the scene's node indices.
		p_out_prefab_nodes.reserve(p_gltf.nodes.size());
		for (uint64 node_index: p_gltf.scenes[scene_index].nodeIndices)
			_visit_node(p_gltf, node_index, UINT32_MAX, mesh_ids, p_out_prefab_nodes);
	}

	auto _ensure_root_toasted(EditorAssetManager &p_mngr, AssetID p_id) -> bool
	{
		// If multiple sub-assets of the prefab are trying to be loaded at the same time,
		// instead of toasting the entire prefab multiple times, it will only happen once,
		// then those sub assets will wait for the current toasting job for that prefab to be finished.
		mutex_lock(p_mngr.toastMtx);
		if (p_mngr.activeToastings.contains(p_id))
		{
			while (p_mngr.activeToastings.contains(p_id))
				condition_variable_wait(p_mngr.toastCnd, p_mngr.toastMtx);

			mutex_unlock(p_mngr.toastMtx);
			return true;
		}

		p_mngr.activeToastings.insert(p_id);

		mutex_unlock(p_mngr.toastMtx);

		const auto release_toast_lock{
			[&p_mngr, p_id]() -> void
			{
				mutex_lock(p_mngr.toastMtx);
				p_mngr.activeToastings.erase(p_id);
				condition_variable_notify_all(p_mngr.toastCnd);
				mutex_unlock(p_mngr.toastMtx);
			}
		};

		// If the asset is not a prefab, return.
		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata || !std::holds_alternative<PrefabImportSettings>(metadata->importSettings))
		{
			release_toast_lock();
			return false;
		}

		const auto &                prefab_import_settings{std::get<PrefabImportSettings>(metadata->importSettings)};
		const std::filesystem::path absolute_path{asset_registry_resolve(p_mngr.registry, p_id)};

		fastgltf::Parser parser{fastgltf::Extensions::KHR_lights_punctual};
		auto             data{fastgltf::GltfDataBuffer::FromPath(absolute_path)};
		if (data.error() != fastgltf::Error::None)
		{
			release_toast_lock();
			return false;
		}

		auto expected{parser.loadGltf(data.get(), absolute_path.parent_path(), fastgltf::Options::LoadExternalBuffers)};
		if (expected.error() != fastgltf::Error::None)
		{
			release_toast_lock();
			return false;
		}

		const auto &asset{expected.get()};

		// Gather all of the material sub-assets from the parent.
		Vector<AssetID> scene_material_ids(asset.materials.size(), c_invalidAssetId);
		for (const auto &sub_asset: prefab_import_settings.subAssets)
		{
			if (sub_asset.type == EAssetType::eMaterial && sub_asset.index < scene_material_ids.size())
				scene_material_ids[sub_asset.index] = sub_asset.id;
		}

		TST_LOG_TRACE("Decoding GLTF sub-assets");
		// Decode and serialise each sub asset to .tcache in parallel
		tf::Taskflow taskflow{};

		tf::Task build_sub_assets{
			taskflow.for_each_index(0u, static_cast<uint32>(prefab_import_settings.subAssets.size()), 1u, [&](uint32 p_index) -> void
			{
				const SubAssetEntry &p_sub_asset{prefab_import_settings.subAssets[p_index]};

				const AssetMetadata *sub_asset_metadata{asset_registry_try_get(p_mngr.registry, p_sub_asset.id)};
				if (!sub_asset_metadata)
					return;

				// Compute the sub-asset's cache path from it's metadata
				const std::filesystem::path sub_asset_cache_path{ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*sub_asset_metadata))};

				// This function only toasts the sub-assets to .tcache, it doesn't call xxx_asset_load, so the payloads don't have to be enqueued into the completedJobs.
				switch (p_sub_asset.type)
				{
					case EAssetType::eTexture:
					{
						DecodedTexturePayload payload{};
						if (_decode_embedded_gltf_texture(asset, p_sub_asset.index, std::get<TextureImportSettings>(sub_asset_metadata->importSettings), &payload))
							texture_binary_serialise(sub_asset_cache_path, p_sub_asset.id, payload);
						break;
					}
					case EAssetType::eMaterial:
					{
						DecodedMaterialPayload payload{};
						if (_decode_gltf_material(asset, p_sub_asset.index, absolute_path.parent_path(), p_mngr.registry, prefab_import_settings.subAssets, &payload))
							material_binary_serialise(sub_asset_cache_path, p_sub_asset.id, payload);
						break;
					}
					case EAssetType::eStaticMesh:
					{
						DecodedStaticMeshPayload payload{};
						if (_decode_gltf_static_mesh(asset, p_sub_asset.index, scene_material_ids, &payload))
							static_mesh_binary_serialise(sub_asset_cache_path, p_sub_asset.id, payload);
						break;
					}
					default: break;
				}
			})
		};

		TST_LOG_TRACE("Flattening GLTF node hierarchy");

		bool success{false};
		// Extract the prefab nodes from the prefab's .gltf file and serialise them to .tcache
		tf::Task flatten_and_toast{
			taskflow.emplace([&]() -> void
			{
				Vector<PrefabNode> prefab_nodes;
				_flatten_gltf_scene_node_hierarchy(asset, prefab_import_settings, prefab_nodes);

				const std::filesystem::path prefab_cache_path{ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata))};
				success = prefab_binary_serialise(prefab_cache_path, p_id, {prefab_nodes});
			})
		};

		flatten_and_toast.succeed(build_sub_assets);

		p_mngr.executor->corun(taskflow);

		release_toast_lock();

		return success;
	}

	auto _create_equirectangular_map(CString p_path, gpu::GPUContext *p_gpu_ctx, gpu::UploadContext *p_upload_ctx, gpu::ResourceDescriptorHeapHandle p_resource_heap,
									 gpu::TextureHandle &p_out_equirectangular_texture, uint32 &p_out_equirectangular_shader_read_heap_slot,
									 gpu::StateTrackerHandle &p_out_equirectangular_state_tracker) -> bool
	{
		int32 width{0};
		int32 height{0};
		int32 num_channels{0};

		TST_PERMA_ASSERT_MSG(stbi_is_hdr(p_path), "Attempted to load non-HDR environment map: {}", p_path);
		float32 *pixel_data{stbi_loadf(p_path, &width, &height, &num_channels, STBI_rgb_alpha)};
		if (!pixel_data)
			return false;

		if (width == 0 || height == 0)
		{
			stbi_image_free(pixel_data);
			return false;
		}

		gpu::TextureDesc equirectangular_desc{
			.extent = {static_cast<uint32>(width), static_cast<uint32>(height), 1u},
			// There is no need for equirectangular mipmaps
			.mipCount = 1u,
			.layerCount = 1u,
			.type = gpu::ETextureType::e2D,
			.sampleCount = gpu::ESampleCount::e1,
			.format = gpu::EFormat::eR32G32B32A32Sfloat,
			.usage = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst
		};

		p_out_equirectangular_texture       = gpu::texture_create(p_gpu_ctx, equirectangular_desc);
		p_out_equirectangular_state_tracker = gpu::state_tracker_register(p_upload_ctx, 1u);
		gpu::upload_data_to_textures(p_upload_ctx, p_out_equirectangular_texture, gpu::TextureUploadDesc{
										 .data = pixel_data,
										 .size = static_cast<uint64>(width) * static_cast<uint64>(height) * sizeof(float32) * 4u,
										 .uploadRegions = gpu::BufferTextureCopyRegion{
											 .bufferOffset = 0ull,
											 .textureOffset = {0, 0, 0},
											 .textureExtent = {0u, 0u, 0u},
											 .textureSubresource = gpu::TextureSubresource{.mipLevel = 0u, .baseLayer = 0u, .layerCount = 1u}
										 }
									 }, p_out_equirectangular_state_tracker);
		p_out_equirectangular_shader_read_heap_slot = gpu::resource_descriptor_heap_alloc_texture_slot(p_gpu_ctx, p_resource_heap);
		gpu::resource_descriptor_heap_write_texture(p_gpu_ctx, p_resource_heap, p_out_equirectangular_shader_read_heap_slot, p_out_equirectangular_texture, false);

		stbi_image_free(pixel_data);

		return true;
	}

	auto _decode_environment_from_disk(const EditorAssetManagerDesc &p_mngr_desc, const std::filesystem::path &p_path, const EnvironmentImportSettings &p_import_settings,
									   DecodedEnvironmentPayload *   p_payload) -> bool
	{
		ShaderLibrary *                   shader_lib{p_mngr_desc.shaderLib};
		Samplers *                        samplers{p_mngr_desc.samplers};
		gpu::GPUContext *                 gpu_ctx{p_mngr_desc.gpuCtx};
		gpu::UploadContext *              upload_ctx{p_mngr_desc.uploadCtx};
		gpu::ResourceDescriptorHeapHandle resource_heap{p_mngr_desc.resourceHeap};
		gpu::SamplerDescriptorHeapHandle  sampler_heap{p_mngr_desc.samplerHeap};

		gpu::TextureHandle      equirectangular_texture;
		uint32                  equirectangular_shader_read_heap_slot;
		gpu::StateTrackerHandle equirectangular_state_tracker;
		if (!_create_equirectangular_map(p_path.string().c_str(), gpu_ctx, upload_ctx, resource_heap, equirectangular_texture, equirectangular_shader_read_heap_slot,
										 equirectangular_state_tracker))
			return false;

		TST_EARRAY(gpu::TextureDesc, EEnvironmentMapType) texture_descs;

		uint32 skybox_mip_count{static_cast<uint32>(std::floor(std::log2(p_import_settings.skyboxResolution))) + 1u};
		uint32 diffuse_irradiance_mip_count{static_cast<uint32>(std::floor(std::log2(p_import_settings.diffuseIrradianceResolution))) + 1u};

		texture_descs[EEnvironmentMapType::eSkybox] = {
			.extent = {p_import_settings.skyboxResolution, p_import_settings.skyboxResolution, 1u},
			.mipCount = skybox_mip_count,
			.layerCount = 6u,
			.type = gpu::ETextureType::eCube,
			.sampleCount = gpu::ESampleCount::e1,
			.format = gpu::EFormat::eR32G32B32A32Sfloat,
			.usage = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eStorage | gpu::ETextureUsageFlagBits::eTransferSrc |
					 gpu::ETextureUsageFlagBits::eTransferDst | gpu::ETextureUsageFlagBits::eHostTransfer
		};
		texture_descs[EEnvironmentMapType::eDiffuseIrradiance] = {
			.extent = {p_import_settings.diffuseIrradianceResolution, p_import_settings.diffuseIrradianceResolution, 1u},
			.mipCount = diffuse_irradiance_mip_count,
			.layerCount = 6u,
			.type = gpu::ETextureType::eCube,
			.sampleCount = gpu::ESampleCount::e1,
			.format = gpu::EFormat::eR32G32B32A32Sfloat,
			.usage = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eStorage | gpu::ETextureUsageFlagBits::eTransferSrc |
					 gpu::ETextureUsageFlagBits::eTransferDst | gpu::ETextureUsageFlagBits::eHostTransfer
		};

		TST_EARRAY(gpu::TextureHandle, EEnvironmentMapType) environment_textures;
		TST_EARRAY(uint32, EEnvironmentMapType)             shader_read_heap_slots;
		TST_EARRAY(uint32, EEnvironmentMapType)             storage_heap_slots;

		gpu::texture_create_n(gpu_ctx, texture_descs, environment_textures);
		gpu::resource_descriptor_heap_alloc_texture_slots(gpu_ctx, resource_heap, shader_read_heap_slots);
		gpu::resource_descriptor_heap_alloc_texture_slots(gpu_ctx, resource_heap, storage_heap_slots);
		gpu::resource_descriptor_heap_write_textures(gpu_ctx, resource_heap, shader_read_heap_slots, environment_textures, false, gpu::c_allMipLevels);
		gpu::resource_descriptor_heap_write_textures(gpu_ctx, resource_heap, storage_heap_slots, environment_textures, true, gpu::c_allMipLevels);

		#pragma region readback buffers

		struct SliceInfo
		{
			uint32 mipLevel;
			uint32 face;
			uint64 offset;
			uint64 size;
		};

		constexpr uint64 bytes_per_pixel{sizeof(float32) * 4u};

		uint64 total_skybox_bytes{0ull};
		for (uint32 level{0u}; level < skybox_mip_count; ++level)
		{
			const uint64 mip_size{std::max(1ull, static_cast<uint64>(p_import_settings.skyboxResolution >> level))};
			total_skybox_bytes += mip_size * mip_size * bytes_per_pixel * 6u;
		}

		Vector<SliceInfo>                    skybox_slices;
		Vector<gpu::BufferTextureCopyRegion> skybox_copy_regions;

		{
			uint64 current_offset{0ull};
			for (uint32 level{0u}; level < skybox_mip_count; ++level)
			{
				const uint64 mip_size{std::max(1ull, static_cast<uint64>(p_import_settings.skyboxResolution >> level))};
				const uint64 face_bytes{mip_size * mip_size * bytes_per_pixel};
				for (uint32 face{0u}; face < 6u; ++face)
				{
					skybox_slices.emplace_back(SliceInfo{.mipLevel = level, .face = face, .offset = current_offset, .size = face_bytes});

					skybox_copy_regions.emplace_back(gpu::BufferTextureCopyRegion{
														 .bufferOffset = current_offset,
														 .textureOffset = {0, 0, 0},
														 .textureExtent = {static_cast<uint32>(mip_size), static_cast<uint32>(mip_size), 1u},
														 .textureSubresource = {.mipLevel = level, .baseLayer = face, .layerCount = 1u}
													 });
					current_offset += face_bytes;
				}
			}
		}

		uint64 total_diffuse_irradiance_bytes{0ull};
		for (uint32 level{0u}; level < diffuse_irradiance_mip_count; ++level)
		{
			const uint64 mip_size{std::max(1ull, static_cast<uint64>(p_import_settings.diffuseIrradianceResolution >> level))};
			total_diffuse_irradiance_bytes += mip_size * mip_size * bytes_per_pixel * 6u;
		}

		Vector<SliceInfo>                    diffuse_irradiance_slices;
		Vector<gpu::BufferTextureCopyRegion> diffuse_irradiance_copy_regions;

		{
			uint64 current_offset{0ull};
			for (uint32 level{0u}; level < diffuse_irradiance_mip_count; ++level)
			{
				const uint64 mip_size{std::max(1ull, static_cast<uint64>(p_import_settings.diffuseIrradianceResolution >> level))};
				const uint64 face_bytes{mip_size * mip_size * bytes_per_pixel};
				for (uint32 face{0u}; face < 6u; ++face)
				{
					diffuse_irradiance_slices.emplace_back(SliceInfo{.mipLevel = level, .face = face, .offset = current_offset, .size = face_bytes});

					diffuse_irradiance_copy_regions.emplace_back(gpu::BufferTextureCopyRegion{
																	 .bufferOffset = current_offset,
																	 .textureOffset = {0, 0, 0},
																	 .textureExtent = {static_cast<uint32>(mip_size), static_cast<uint32>(mip_size), 1u},
																	 .textureSubresource = {.mipLevel = level, .baseLayer = face, .layerCount = 1u}
																 });
					current_offset += face_bytes;
				}
			}
		}

		TST_EARRAY(gpu::BufferDesc, EEnvironmentMapType) readback_buffer_descs;
		readback_buffer_descs[EEnvironmentMapType::eSkybox] = {
			.size = total_skybox_bytes,
			.usage = gpu::EBufferUsageFlagBits::eTransferDst,
			.memoryType = gpu::EMemoryType::eHostVisibleCoherent
		};
		readback_buffer_descs[EEnvironmentMapType::eDiffuseIrradiance] = {
			.size = total_diffuse_irradiance_bytes,
			.usage = gpu::EBufferUsageFlagBits::eTransferDst,
			.memoryType = gpu::EMemoryType::eHostVisibleCoherent
		};
		TST_EARRAY(gpu::BufferHandle, EEnvironmentMapType) readback_buffers;
		TST_EARRAY(void*, EEnvironmentMapType)             readback_buffer_mapped;
		gpu::buffer_create_n(gpu_ctx, readback_buffer_descs, readback_buffers);
		gpu::buffer_get_mapped_data_n(gpu_ctx, readback_buffers, readback_buffer_mapped);

		#pragma endregion

		// Wait for the equirectangular map to be fully uploaded to the GPU
		gpu::state_tracker_wait_for(upload_ctx, equirectangular_state_tracker);
		gpu::CommandAllocatorHandle cmd_allocator{gpu::cmd_allocator_get_or_create(gpu_ctx, gpu::EQueueType::eGraphics)};
		gpu::CommandListHandle      cmd{gpu::cmd_list_allocate(gpu_ctx, cmd_allocator)};
		gpu::SemaphoreHandle        semaphore{gpu::semaphore_create(gpu_ctx, 0u)};
		gpu::cmd_list_open(gpu_ctx, cmd);

		gpu::cmd_bind_resource_heap(gpu_ctx, cmd, resource_heap);
		gpu::cmd_bind_sampler_heap(gpu_ctx, cmd, sampler_heap);

		gpu::cmd_bind_shaders(gpu_ctx, cmd, shader_lib->shaders[EUnlinkedShaderType::eEquirectangularToCubemapCS]);
		gpu::cmd_push_data<EquirectangularToCubemapPushData>(gpu_ctx, cmd, {
																 .inEquirectangularMapSlot = equirectangular_shader_read_heap_slot,
																 .outCubemapSlot = storage_heap_slots[EEnvironmentMapType::eSkybox],
																 .samplerSlot = samplers->heapSlots[ESamplerType::eTextureSamplerLinear]
															 });
		const uint32 equirectangular_to_cubemap_workgroup_count{gpu::distribute_workgroup_count(gpu_ctx, p_import_settings.skyboxResolution)};
		gpu::cmd_dispatch(gpu_ctx, cmd, equirectangular_to_cubemap_workgroup_count, equirectangular_to_cubemap_workgroup_count, 6u);

		gpu::cmd_pipeline_barrier(gpu_ctx, cmd, {}, gpu::TextureMemoryBarrier{
									  .texture = environment_textures[EEnvironmentMapType::eSkybox],
									  .srcAccessMask = gpu::EAccessFlagBits::eShaderWrite,
									  .dstAccessMask = gpu::EAccessFlagBits::eShaderRead,
									  .srcStageMask = gpu::EPipelineStageFlagBits::eComputeShader,
									  .dstStageMask = gpu::EPipelineStageFlagBits::eComputeShader,
									  .baseArrayLayer = 0u,
									  .baseMip = 0u,
									  .layerCount = 6u,
									  .mipCount = skybox_mip_count,
								  });

		gpu::cmd_bind_shaders(gpu_ctx, cmd, shader_lib->shaders[EUnlinkedShaderType::eDiffuseIrradianceConvolutionCS]);
		gpu::cmd_push_data<DiffuseIrradianceConvolutionPushData>(gpu_ctx, cmd, {
																	 .environmentMapSlot = shader_read_heap_slots[EEnvironmentMapType::eSkybox],
																	 .diffuseIrradianceMapSlot = storage_heap_slots[EEnvironmentMapType::eDiffuseIrradiance],
																	 .samplerSlot = samplers->heapSlots[ESamplerType::eTextureSamplerLinear]
																 });
		const uint32 diffuse_irradiance_convolution_workgroup_count{(p_import_settings.diffuseIrradianceResolution + 15u) / 16u};
		gpu::cmd_dispatch(gpu_ctx, cmd, diffuse_irradiance_convolution_workgroup_count, diffuse_irradiance_convolution_workgroup_count, 6u);

		gpu::cmd_pipeline_barrier(gpu_ctx, cmd, {}, {
									  gpu::TextureMemoryBarrier{
										  .texture = environment_textures[EEnvironmentMapType::eSkybox],
										  .srcAccessMask = gpu::EAccessFlagBits::eShaderRead,
										  .dstAccessMask = gpu::EAccessFlagBits::eTransferWrite,
										  .srcStageMask = gpu::EPipelineStageFlagBits::eComputeShader,
										  .dstStageMask = gpu::EPipelineStageFlagBits::eBlit,
										  .baseArrayLayer = 0u,
										  .baseMip = 0u,
										  .layerCount = 6u,
										  .mipCount = skybox_mip_count,
									  },
									  gpu::TextureMemoryBarrier{
										  .texture = environment_textures[EEnvironmentMapType::eDiffuseIrradiance],
										  .srcAccessMask = gpu::EAccessFlagBits::eShaderWrite,
										  .dstAccessMask = gpu::EAccessFlagBits::eTransferWrite,
										  .srcStageMask = gpu::EPipelineStageFlagBits::eComputeShader,
										  .dstStageMask = gpu::EPipelineStageFlagBits::eBlit,
										  .baseArrayLayer = 0u,
										  .baseMip = 0u,
										  .layerCount = 6u,
										  .mipCount = diffuse_irradiance_mip_count,
									  }
								  });

		// Generate the environment maps' mipmaps
		gpu::cmd_generate_mipmaps(gpu_ctx, cmd, environment_textures[EEnvironmentMapType::eSkybox]);
		gpu::cmd_generate_mipmaps(gpu_ctx, cmd, environment_textures[EEnvironmentMapType::eDiffuseIrradiance]);

		gpu::cmd_pipeline_barrier(gpu_ctx, cmd, {}, {
									  gpu::TextureMemoryBarrier{
										  .texture = environment_textures[EEnvironmentMapType::eSkybox],
										  .srcAccessMask = gpu::EAccessFlagBits::eTransferWrite | gpu::EAccessFlagBits::eTransferRead,
										  .dstAccessMask = gpu::EAccessFlagBits::eTransferRead,
										  .srcStageMask = gpu::EPipelineStageFlagBits::eBlit,
										  .dstStageMask = gpu::EPipelineStageFlagBits::eCopy,
										  .baseArrayLayer = 0u,
										  .baseMip = 0u,
										  .layerCount = 6u,
										  .mipCount = skybox_mip_count,
									  },
									  gpu::TextureMemoryBarrier{
										  .texture = environment_textures[EEnvironmentMapType::eDiffuseIrradiance],
										  .srcAccessMask = gpu::EAccessFlagBits::eTransferWrite | gpu::EAccessFlagBits::eTransferRead,
										  .dstAccessMask = gpu::EAccessFlagBits::eTransferRead,
										  .srcStageMask = gpu::EPipelineStageFlagBits::eBlit,
										  .dstStageMask = gpu::EPipelineStageFlagBits::eCopy,
										  .baseArrayLayer = 0u,
										  .baseMip = 0u,
										  .layerCount = 6u,
										  .mipCount = diffuse_irradiance_mip_count,
									  }
								  });

		gpu::cmd_copy_texture_to_buffer(gpu_ctx, cmd, environment_textures[EEnvironmentMapType::eSkybox], readback_buffers[EEnvironmentMapType::eSkybox],
										skybox_copy_regions);
		gpu::cmd_copy_texture_to_buffer(gpu_ctx, cmd, environment_textures[EEnvironmentMapType::eDiffuseIrradiance],
										readback_buffers[EEnvironmentMapType::eDiffuseIrradiance], diffuse_irradiance_copy_regions);

		gpu::cmd_list_close(gpu_ctx, cmd);
		gpu::queue_submit(gpu_ctx, gpu::EQueueType::eGraphics, cmd, {}, gpu::SemaphoreSubmitInfo{.semaphore = semaphore, .value = 1ull});
		gpu::semaphore_wait_n(gpu_ctx, semaphore, 1u);
		gpu::cmd_list_free(gpu_ctx, cmd_allocator, cmd);
		gpu::cmd_allocator_destroy(gpu_ctx, cmd_allocator);
		gpu::semaphore_destroy(gpu_ctx, semaphore);

		// Destroy the equirectangular map
		gpu::resource_descriptor_heap_free_texture_slot(gpu_ctx, resource_heap, equirectangular_shader_read_heap_slot);
		gpu::texture_destroy(gpu_ctx, equirectangular_texture);

		// Free the temporary heap slots
		gpu::resource_descriptor_heap_free_texture_slots(gpu_ctx, resource_heap, storage_heap_slots);
		gpu::resource_descriptor_heap_free_texture_slots(gpu_ctx, resource_heap, shader_read_heap_slots);

		ktx_error_code_e error_code{KTX_SUCCESS};

		// Skybox
		{
			ktxTextureCreateInfo skybox_ktx_create_info{
				.vkFormat = gpu::vk_format_from_format(gpu::EFormat::eR32G32B32A32Sfloat),
				.baseWidth = p_import_settings.skyboxResolution,
				.baseHeight = p_import_settings.skyboxResolution,
				.baseDepth = 1u,
				.numDimensions = 2u,
				.numLevels = skybox_mip_count,
				.numLayers = 1u,
				.numFaces = 6u,
				.isArray = false,
				.generateMipmaps = false
			};

			error_code = ktxTexture2_Create(&skybox_ktx_create_info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &p_payload->skyboxKtx);
			if (error_code != KTX_SUCCESS)
			{
				TST_LOG_ERROR("Failed to create skybox map ktx texture");
				gpu::buffer_destroy_n(gpu_ctx, readback_buffers);
				gpu::texture_destroy_n(gpu_ctx, environment_textures);
				return false;
			}

			for (const auto &slice: skybox_slices)
				ktxTexture_SetImageFromMemory(ktxTexture(p_payload->skyboxKtx), slice.mipLevel, 0, slice.face,
										  static_cast<uint8 *>(readback_buffer_mapped[EEnvironmentMapType::eSkybox]) + slice.offset, slice.size);
		}
		// Diffuse irradiance
		{
			ktxTextureCreateInfo diffuse_irradiance_ktx_create_info{
				.vkFormat = gpu::vk_format_from_format(gpu::EFormat::eR32G32B32A32Sfloat),
				.baseWidth = p_import_settings.diffuseIrradianceResolution,
				.baseHeight = p_import_settings.diffuseIrradianceResolution,
				.baseDepth = 1u,
				.numDimensions = 2u,
				.numLevels = diffuse_irradiance_mip_count,
				.numLayers = 1u,
				.numFaces = 6u,
				.isArray = false,
				.generateMipmaps = false
			};

			error_code = ktxTexture2_Create(&diffuse_irradiance_ktx_create_info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &p_payload->diffuseIrradianceKtx);
			if (error_code != KTX_SUCCESS)
			{
				TST_LOG_ERROR("Failed to create diffuse irradiance map ktx texture");
				gpu::buffer_destroy_n(gpu_ctx, readback_buffers);
				gpu::texture_destroy_n(gpu_ctx, environment_textures);
				return false;
			}

			for (const auto &slice: diffuse_irradiance_slices)
				ktxTexture_SetImageFromMemory(ktxTexture(p_payload->diffuseIrradianceKtx), slice.mipLevel, 0, slice.face,
										  static_cast<uint8 *>(readback_buffer_mapped[EEnvironmentMapType::eDiffuseIrradiance]) + slice.offset, slice.size);
		}

		gpu::buffer_destroy_n(gpu_ctx, readback_buffers);
		gpu::texture_destroy_n(gpu_ctx, environment_textures);

		return true;
	}

	auto _dispatch_texture_load_job(EditorAssetManager &         p_mngr, AssetID p_id, const TextureImportSettings &p_import_settings,
									const std::filesystem::path &p_cache_path) -> void
	{
		p_mngr.executor->silent_async([&p_mngr, texture_path = asset_registry_resolve(p_mngr.registry, p_id), p_id, p_import_settings, p_cache_path]()
		{
			auto payload{new DecodedTexturePayload{}};
			bool success{false};

			const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
			TST_PERMA_ASSERT_MSG(metadata, "Asset metadata for texture \'{}\' is nullptr", p_id);

			// If the texture is a sub asset of a prefab (Embedded texture), it does not have an associated texture source file
			const bool is_virtual{metadata->parentId != c_invalidAssetId};

			// Check if the texture was previously cached and attempt to deserialise
			{
				std::error_code error_code{};
				if (!p_cache_path.empty() && std::filesystem::exists(p_cache_path, error_code))
					success = texture_binary_deserialise(p_cache_path, *payload);
			}

			// If the texture could not be deserialised or the cache path does not exist, the texture will be serialised and then copied into memory.
			if (!success)
			{
				// If the texture is a sub asset, we should ensure that the entire parent asset and all of it's children's .tcahce files were written to.
				if (is_virtual && _ensure_root_toasted(p_mngr, metadata->parentId))
					success = texture_binary_deserialise(p_cache_path, *payload);
				else if (!is_virtual) // If instead it just failed to deserialise/was not cached, decode it from it's source file and serialise to it's .tcache
				{
					success = _decode_texture_from_disk(texture_path, p_import_settings, payload);
					if (success && !p_cache_path.empty())
						success = texture_binary_serialise(p_cache_path, p_id, *payload);
				}
			}

			// If the texture deserialised from the binary or was successfully decoded from disk, transcode the ktx texture and get it's mip data
			if (success)
			{
				TST_ASSERT(payload->ktxTexture);
				if (ktxTexture2_NeedsTranscoding(payload->ktxTexture))
				{
					ktx_transcode_fmt_e    target_format{KTX_TTF_BC7_RGBA};
					const ktx_error_code_e error_code{ktxTexture2_TranscodeBasis(payload->ktxTexture, target_format, 0u)};
					if (error_code != KTX_SUCCESS)
					{
						TST_LOG_ERROR("Failed to transcode texture");
						success = false;
					}
				}
			}

			if (!success)
			{
				if (payload->ktxTexture)
					ktxTexture2_Destroy(payload->ktxTexture);

				delete payload;
				payload = nullptr;
			}

			mutex_lock(p_mngr.jobQueueMtx);
			p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eTexture, .success = success});
			mutex_unlock(p_mngr.jobQueueMtx);
		});
	}

	auto _dispatch_material_load_job(EditorAssetManager &p_mngr, AssetID p_id, const std::filesystem::path &p_cache_path) -> void
	{
		const std::filesystem::path material_path{asset_registry_resolve(p_mngr.registry, p_id)};

		auto payload{new DecodedMaterialPayload{}};
		bool success{false};

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		TST_PERMA_ASSERT_MSG(metadata, "Asset metadata for material [{}] is nullptr", p_id);

		// If the material is a sub asset of a prefab, it does not have an associated .tmat file
		const bool is_virtual{metadata->parentId != c_invalidAssetId};

		// Check if the material was previously cached and attempt to deserialise
		std::error_code error_code{};
		if (!p_cache_path.empty() && std::filesystem::exists(p_cache_path, error_code))
			success = material_binary_deserialise(p_cache_path, *payload);

		// If the material could not be deserialised or the cache path does not exist, the material will be serialised and then copied into memory.
		if (!success)
		{
			// If the material is a sub asset, we should ensure that the entire parent asset and all of it's children's .tcahce files were written to.
			if (is_virtual && _ensure_root_toasted(p_mngr, metadata->parentId))
				success = material_binary_deserialise(p_cache_path, *payload);
			else if (!is_virtual) // If instead it just failed to deserialise/was not cached, decode it from it's .tmat file and serialise to it's .tcache
			{
				success = _decode_material_from_disk(material_path, payload);
				if (success && !p_cache_path.empty())
					success = material_binary_serialise(p_cache_path, p_id, *payload);
			}
		}

		if (!success)
		{
			delete payload;
			payload = nullptr;
		}

		mutex_lock(p_mngr.jobQueueMtx);
		p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eMaterial, .success = success});
		mutex_unlock(p_mngr.jobQueueMtx);
	}

	auto _dispatch_static_mesh_load_job(EditorAssetManager &p_mngr, AssetID p_id, const std::filesystem::path &p_cache_path) -> void
	{
		p_mngr.executor->silent_async([&p_mngr, p_id, p_cache_path]()
		{
			auto payload{new DecodedStaticMeshPayload{}};
			bool success{false};

			const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
			TST_PERMA_ASSERT_MSG(metadata, "Asset metadata for static mesh [{}] is nullptr", p_id);

			// If the static mesh is a sub asset of a prefab (it always is), it does not have an associated source file
			const bool is_virtual{metadata->parentId != c_invalidAssetId};
			TST_PERMA_ASSERT_MSG(is_virtual, "Static mesh [{}] has a invalid parent asset id. Static meshes have to be virtual (being a child asset of a prefab asset)!",
								 p_id);

			// Check if the static mesh was previously cached and attempt to deserialise
			std::error_code error_code{};
			if (!p_cache_path.empty() && std::filesystem::exists(p_cache_path, error_code))
				success = static_mesh_binary_deserialise(p_cache_path, *payload);

			if (!success)
			{
				// If the static mesh is a sub asset, we should ensure that the entire parent asset and all of it's children's .tcahce files were written to.
				// As you cannot have standalone static mesh assets, the only option is to get the data from a prefab.
				if (is_virtual && _ensure_root_toasted(p_mngr, metadata->parentId))
					success = static_mesh_binary_deserialise(p_cache_path, *payload);
			}

			if (!success)
			{
				delete payload;
				payload = nullptr;
			}

			mutex_lock(p_mngr.jobQueueMtx);
			p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eStaticMesh, .success = success});
			mutex_unlock(p_mngr.jobQueueMtx);
		});
	}

	auto _dispatch_prefab_load_job(EditorAssetManager &p_mngr, AssetID p_id, const std::filesystem::path &p_cache_path) -> void
	{
		p_mngr.executor->silent_async([&p_mngr, p_id, prefab_path = asset_registry_resolve(p_mngr.registry, p_id), p_cache_path]() -> void
		{
			auto payload{new DecodedPrefabPayload{}};
			bool success{false};

			std::error_code error_code{};
			if (!p_cache_path.empty() && std::filesystem::exists(p_cache_path, error_code))
				success = prefab_binary_deserialise(p_cache_path, *payload);

			if (!success)
			{
				// For GLTF/GLB prefabs, we first will toast all of their sub-assets and then deserialise into the payload
				const std::filesystem::path extension{prefab_path.extension()};
				if (extension == ".gltf" || extension == ".glb")
				{
					// _ensure_root_toasted only serialises the sub-assets, it does not load them.
					// Also, prefab_binary_serialise is called inside _ensure_root_toasted.
					if (!p_cache_path.empty() && _ensure_root_toasted(p_mngr, p_id))
						success = prefab_binary_deserialise(p_cache_path, *payload);
				}
				/*else if (false)*/ // TODO: Allow users to create custom prefabs directly in the editor and serialise them to a .tprefab file
				// success = _decode_prefab_from_disk(prefab_path, payload);
			}

			if (!success)
			{
				delete payload;
				payload = nullptr;
			}

			mutex_lock(p_mngr.jobQueueMtx);
			p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::ePrefab, .success = success});
			mutex_unlock(p_mngr.jobQueueMtx);
		});
	}

	auto _dispatch_environment_load_job(EditorAssetManager &         p_mngr, AssetID p_id, const EnvironmentImportSettings &p_import_settings,
										const std::filesystem::path &p_cache_path) -> void
	{
		p_mngr.executor->silent_async([&p_mngr, environment_path = asset_registry_resolve(p_mngr.registry, p_id), p_id, p_import_settings, p_cache_path]()
		{
			auto payload{new DecodedEnvironmentPayload{}};
			bool success{false};

			{
				// Check if the environment was previously cached and attempt to deserialise
				std::error_code error_code{};
				if (!p_cache_path.empty() && std::filesystem::exists(p_cache_path, error_code))
					success = environment_binary_deserialise(p_cache_path, *payload);
			}

			// If the environment could not be deserialised or the cache path does not exist, the environment will be serialised and then copied into memory.
			if (!success)
			{
				// For HDR/EXR environment, we decode/preprocess and toast the data to and from disk
				const std::filesystem::path extension{environment_path.extension()};
				if (extension == ".hdr" || extension == ".exr") // TODO: Unified extension matching API
				{
					success = _decode_environment_from_disk(p_mngr.desc, environment_path, p_import_settings, payload);
					if (success && !p_cache_path.empty())
						success = environment_binary_serialise(p_cache_path, p_id, *payload);
				}
				else if (extension == ".tenv")
				{
					// TODO: Allow users to create editor authored environment maps by combining 6 images and toast them into a single KTX-based format.
					TST_PERMA_ASSERT_MSG(false, "Not implemented");
				}
			}

			// If the environment deserialised from the binary or was successfully decoded from disk, transcode the ktx textures and get their mip data
			if (success)
			{
				const ktx_transcode_fmt_e target_format{KTX_TTF_BC7_RGBA};

				ktx_error_code_e error_code{KTX_SUCCESS};
				if (ktxTexture2_NeedsTranscoding(payload->skyboxKtx))
				{
					error_code = ktxTexture2_TranscodeBasis(payload->skyboxKtx, target_format, 0u);
					if (error_code != KTX_SUCCESS)
					{
						TST_LOG_ERROR("Failed to transcode skybox map");
						success = false;
					}
				}

				if (success && ktxTexture2_NeedsTranscoding(payload->diffuseIrradianceKtx))
				{
					error_code = ktxTexture2_TranscodeBasis(payload->diffuseIrradianceKtx, target_format, 0u);
					if (error_code != KTX_SUCCESS)
					{
						TST_LOG_ERROR("Failed to transcode diffuse irradiance map");
						success = false;
					}
				}
			}

			if (!success)
			{
				if (payload->skyboxKtx)
					ktxTexture2_Destroy(payload->skyboxKtx);
				if (payload->diffuseIrradianceKtx)
					ktxTexture2_Destroy(payload->diffuseIrradianceKtx);

				delete payload;
				payload = nullptr;
			}

			mutex_lock(p_mngr.jobQueueMtx);
			p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eEnvironment, .success = success});
			mutex_unlock(p_mngr.jobQueueMtx);
		});
	}

	#define TSTE_RESOLVE_ASSET_HANDLE(__loaded_name, __handle_type)\
	__handle_type handle{nullptr};\
	do{\
	{\
		std::shared_lock<std::shared_mutex> lock{p_mngr.__loaded_name##Mtx};\
		auto it{p_mngr.__loaded_name.find(p_job.assetId)};\
		if (it== p_mngr.__loaded_name.end())\
		{\
		return;\
		}\
		handle = it->second;\
	}} while (false)

	auto _process_completed_texture_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		TSTE_RESOLVE_ASSET_HANDLE(loadedTextures, TextureAssetHandle);
		auto asset{p_mngr.textureAssets.try_get(handle)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedTexturePayload *>(p_job.payload)};

		const auto on_failed{
			[&]() -> void
			{
				TST_LOG_ERROR("Failed to load texture");

				if (payload && payload->ktxTexture)
					ktxTexture2_Destroy(payload->ktxTexture);

				{
					ScopedAtomic state{asset->state};
					state.store(EAssetState::eFailed);
				}
				gpu::texture_destroy(p_mngr.desc.gpuCtx, asset->texture); // Destroy the empty texture because it has failed
				asset->texture = nullptr;

				// Point the texture's heap slot to the error texture.
				const gpu::TextureHandle error_texture{p_mngr.textureAssets[p_mngr.builtinAssets.errorTexture].texture};
				gpu::resource_descriptor_heap_write_texture(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, asset->shaderReadHeapSlot, error_texture, false);
			}
		};

		// If the texture failed to load, point it's heap slot to the error texture.
		if (!p_job.success || !payload)
		{
			on_failed();
			return;
		}

		ktxTexture2 *ktx_texture{payload->ktxTexture};

		gpu::TextureDesc texture_desc{};
		texture_desc.extent      = {ktx_texture->baseWidth, ktx_texture->baseHeight, 1u};
		texture_desc.mipCount    = ktx_texture->numLevels;
		texture_desc.layerCount  = 1u;
		texture_desc.type        = gpu::ETextureType::e2D;
		texture_desc.sampleCount = gpu::ESampleCount::e1;
		texture_desc.format      = gpu::format_from_vk_format(ktx_texture->vkFormat);
		texture_desc.usage       = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst;

		// Create the texture and heap slot into the pre-allocated handles
		gpu::texture_create_into(p_mngr.desc.gpuCtx, asset->texture, texture_desc);
		gpu::resource_descriptor_heap_write_texture(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, asset->shaderReadHeapSlot, asset->texture, false);

		Vector<gpu::BufferTextureCopyRegion> copy_regions(ktx_texture->numLevels);
		for (uint32 i{0u}; i < ktx_texture->numLevels; ++i)
		{
			gpu::BufferTextureCopyRegion &copy_region{copy_regions[i]};
			ktxTexture2_GetImageOffset(ktx_texture, i, 0u, 0u, &copy_region.bufferOffset);
			copy_region.textureOffset      = {0, 0, 0};
			copy_region.textureExtent      = {std::max(1u, ktx_texture->baseWidth >> i), std::max(1u, ktx_texture->baseHeight >> i), 1u};
			copy_region.textureSubresource = {.mipLevel = i, .baseLayer = 0u, .layerCount = 1u};
		}

		const uint8 *ktx_data{ktxTexture_GetData(ktxTexture(ktx_texture))};
		const uint64 ktx_data_size{ktxTexture_GetDataSize(ktxTexture(ktx_texture))};

		{
			ScopedAtomic state{asset->state};
			state.store(EAssetState::eUploadingToGPU);
		}
		gpu::upload_data_to_textures(p_mngr.desc.uploadCtx, asset->texture,
									 gpu::TextureUploadDesc{.data = ktx_data, .size = ktx_data_size, .uploadRegions = copy_regions}, asset->stateTracker);

		ktxTexture2_Destroy(ktx_texture);
	}

	auto _process_completed_material_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		TSTE_RESOLVE_ASSET_HANDLE(loadedMaterials, MaterialAssetHandle);
		auto asset{p_mngr.materialAssets.try_get(handle)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedMaterialPayload *>(p_job.payload)};
		if (!p_job.success || !payload)
		{
			{
				ScopedAtomic state{asset->state};
				state.store(EAssetState::eFailed);
			}
			TST_LOG_ERROR("Failed to load material");
			return;
		}

		rnd::MaterialManager *material_mngr{p_mngr.desc.materialMngr};

		rnd::Material &material{rnd::material_get(p_mngr.desc.materialMngr, asset->material)};

		material.params.albedoColour = payload->assetData.albedoColour;
		material.params.roughness    = payload->assetData.roughness;
		material.params.metalness    = payload->assetData.metalness;

		material.params.flags = rnd::EMaterialFlagBits::eNoNormalMap | rnd::EMaterialFlagBits::eNoRoughnessMap | rnd::EMaterialFlagBits::eNoMetalnessMap;
		material.params.flags |= payload->assetData.flags;

		for (uint8 i{0u}; i < static_cast<uint8_t>(rnd::EMaterialTextureType::eMax); ++i)
		{
			const auto    texture_type{static_cast<rnd::EMaterialTextureType>(i)};
			const AssetID texture_id{payload->assetData.textureIds[texture_type]};

			if (texture_id == c_invalidAssetId)
				continue;

			const TextureAssetHandle texture_handle{texture_asset_load(p_mngr, texture_id)};

			if (!texture_handle)
			{
				TST_LOG_WARN("Texture {} is not valid", texture_id);
				continue;
			}
			asset->textureDeps[texture_type] = texture_handle;

			if (const auto *texture{p_mngr.textureAssets.try_get(texture_handle)})
			{
				// This is safe because the texture's heap slot and gpu handle were pre-allocated
				rnd::material_set_texture(material_mngr, asset->material, texture_type, rnd::MaterialTexture{
											  .texture = texture->texture,
											  .stateTracker = texture->stateTracker,
											  .shaderReadHeapSlot = texture->shaderReadHeapSlot
										  });
			}
		}
		// rnd::material_set_albedo_colour(material_mngr, asset->material, {1.0f, 0.0f, 1.0f, 1.0f});
		rnd::material_mark_dirty(material_mngr, asset->material);

		{
			ScopedAtomic state{asset->state};
			state.store(EAssetState::eReady);
		}
	}

	auto _process_completed_static_mesh_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		TSTE_RESOLVE_ASSET_HANDLE(loadedStaticMeshes, StaticMeshAssetHandle);
		auto asset{p_mngr.staticMeshAssets.try_get(handle)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedStaticMeshPayload *>(p_job.payload)};
		if (!p_job.success || !payload)
		{
			{
				ScopedAtomic state{asset->state};
				state.store(EAssetState::eFailed);
			}

			gpu::state_tracker_free(p_mngr.desc.uploadCtx, asset->stateTracker);
			asset->stateTracker = nullptr;

			TST_LOG_ERROR("Failed to load static mesh");
			return;
		}

		rnd::MeshManager *mesh_mngr{p_mngr.desc.meshMngr};

		asset->materialDeps.resize(payload->materialIds.size());

		material_table_create(*p_mngr.desc.materialTblMngr, payload->materialIds.size(), asset->defaultMaterialTable);

		Vector<rnd::MaterialHandle> rnd_materials(payload->materialIds.size());
		for (uint32 i{0u}; i < payload->materialIds.size(); ++i)
		{
			if (payload->materialIds[i] == c_defaultMaterialId)
			{
				TST_LOG_WARN("Invalid static mesh material");
			}

			const MaterialAssetHandle material_asset_handle{material_asset_load(p_mngr, payload->materialIds[i])};
			asset->materialDeps[i] = material_asset_handle;

			const MaterialAsset *material{material_asset_get(p_mngr, material_asset_handle)};
			rnd_materials[i] = material->material;
		}

		material_table_set_materials(*p_mngr.desc.materialTblMngr, asset->defaultMaterialTable, rnd_materials);

		math::Vector bounding_sphere{XMLoadFloat4(&payload->boundingSphere)};
		rnd::static_mesh_upload_data(mesh_mngr, asset->staticMesh, asset->stateTracker, payload->vertices, payload->meshlets, payload->meshletVertices,
									 payload->meshletTriangles, bounding_sphere);
	}

	auto _process_completed_prefab_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		TSTE_RESOLVE_ASSET_HANDLE(loadedPrefabs, PrefabAssetHandle);
		auto asset{p_mngr.prefabAssets.try_get(handle)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedPrefabPayload *>(p_job.payload)};

		if (!p_job.success || !payload)
		{
			TST_LOG_ERROR("Failed to load prefab asset!");
			return;
		}

		asset->nodes = payload->nodes;
		{
			ScopedAtomic state{asset->state};
			state.store(EAssetState::eReady);
		}
	}

	auto _process_completed_environment_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		TSTE_RESOLVE_ASSET_HANDLE(loadedEnvironments, EnvironmentAssetHandle);
		auto asset{p_mngr.environmentAssets.try_get(handle)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedEnvironmentPayload *>(p_job.payload)};

		const auto on_failed{
			[&]() -> void
			{
				TST_LOG_ERROR("Failed to load environment");

				{
					ScopedAtomic state{asset->state};
					state.store(EAssetState::eFailed);
				}

				gpu::texture_destroy_n(p_mngr.desc.gpuCtx, asset->textures); // Destroy the empty textures because they have failed
				asset->textures.fill(nullptr);

				// Point the texture's heap slot to the default environment textures.
				const EnvironmentAsset &default_environment{p_mngr.environmentAssets[p_mngr.builtinAssets.defaultEnvironment]};
				gpu::resource_descriptor_heap_write_textures(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, asset->shaderReadHeapSlots, default_environment.textures,
															 false, gpu::c_allMipLevels);
			}
		};

		// If the texture failed to load, point it's heap slot to the error texture.
		if (!p_job.success || !payload)
		{
			on_failed();
			return;
		}

		#pragma region skybox

		// ktxTexture2 *    skybox_ktx{nullptr};
		// ktx_error_code_e error_code{ktxTexture2_CreateFromMemory(payload->skyboxData, payload->skyboxDataSize, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &skybox_ktx)};
		// if (error_code != KTX_SUCCESS)
		// {
		// 	on_failed();
		// 	return;
		// }
		//
		// if (ktxTexture2_NeedsTranscoding(skybox_ktx))
		// {
		// 	ktx_transcode_fmt_e target_format{KTX_TTF_BC7_RGBA};
		// 	error_code = ktxTexture2_TranscodeBasis(skybox_ktx, target_format, 0u);
		// 	if (error_code != KTX_SUCCESS)
		// 	{
		// 		ktxTexture2_Destroy(skybox_ktx);
		// 		on_failed();
		// 		return;
		// 	}
		// }

		ktxTexture2 *skybox_ktx{payload->skyboxKtx};

		Vector<gpu::BufferTextureCopyRegion> skybox_copy_regions;
		for (uint32 level{0u}; level < skybox_ktx->numLevels; ++level)
		{
			for (uint32 face{0u}; face < skybox_ktx->numFaces; ++face)
			{
				gpu::BufferTextureCopyRegion &copy_region{skybox_copy_regions.emplace_back()};
				ktxTexture2_GetImageOffset(skybox_ktx, level, 0u, face, &copy_region.bufferOffset);
				copy_region.textureOffset      = {0, 0, 0};
				copy_region.textureExtent      = {std::max(1u, skybox_ktx->baseWidth >> level), std::max(1u, skybox_ktx->baseHeight >> level), 1u};
				copy_region.textureSubresource = {.mipLevel = level, .baseLayer = face, .layerCount = 1u};
			}
		}

		const uint8 *skybox_ktx_data{ktxTexture_GetData(ktxTexture(skybox_ktx))};
		const uint64 skybox_ktx_data_size{ktxTexture_GetDataSize(ktxTexture(skybox_ktx))};

		#pragma endregion

		#pragma region diffuse irradiance

		ktxTexture2 *diffuse_irradiance_ktx{payload->diffuseIrradianceKtx};

		Vector<gpu::BufferTextureCopyRegion> diffuse_irradiance_copy_regions;
		for (uint32 level{0u}; level < diffuse_irradiance_ktx->numLevels; ++level)
		{
			for (uint32 face{0u}; face < diffuse_irradiance_ktx->numFaces; ++face)
			{
				gpu::BufferTextureCopyRegion &copy_region{diffuse_irradiance_copy_regions.emplace_back()};
				ktxTexture2_GetImageOffset(diffuse_irradiance_ktx, level, 0u, face, &copy_region.bufferOffset);
				copy_region.textureOffset = {0, 0, 0};
				copy_region.textureExtent = {std::max(1u, diffuse_irradiance_ktx->baseWidth >> level), std::max(1u, diffuse_irradiance_ktx->baseHeight >> level), 1u};
				copy_region.textureSubresource = {.mipLevel = level, .baseLayer = face, .layerCount = 1u};
			}
		}

		const uint8 *diffuse_irradiance_ktx_data{ktxTexture_GetData(ktxTexture(diffuse_irradiance_ktx))};
		const uint64 diffuse_irradiance_ktx_data_size{ktxTexture_GetDataSize(ktxTexture(diffuse_irradiance_ktx))};

		#pragma endregion

		TST_EARRAY(gpu::TextureDesc, EEnvironmentMapType) texture_descs;

		texture_descs[EEnvironmentMapType::eSkybox] = {
			.extent = {skybox_ktx->baseWidth, skybox_ktx->baseHeight, 1u},
			.mipCount = skybox_ktx->numLevels,
			.layerCount = 6u,
			.type = gpu::ETextureType::eCube,
			.sampleCount = gpu::ESampleCount::e1,
			.format = gpu::format_from_vk_format(skybox_ktx->vkFormat),
			.usage = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst,
		};

		texture_descs[EEnvironmentMapType::eDiffuseIrradiance] = {
			.extent = {diffuse_irradiance_ktx->baseWidth, diffuse_irradiance_ktx->baseHeight, 1u},
			.mipCount = diffuse_irradiance_ktx->numLevels,
			.layerCount = 6u,
			.type = gpu::ETextureType::eCube,
			.sampleCount = gpu::ESampleCount::e1,
			.format = gpu::format_from_vk_format(diffuse_irradiance_ktx->vkFormat),
			.usage = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst,
		};

		// Create the texture and heap slot into the pre-allocated handles
		gpu::texture_create_into_n(p_mngr.desc.gpuCtx, texture_descs, asset->textures);
		gpu::resource_descriptor_heap_write_textures(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, asset->shaderReadHeapSlots, asset->textures, false,
													 gpu::c_allMipLevels);

		{
			ScopedAtomic state{asset->state};
			state.store(EAssetState::eUploadingToGPU);
		}
		gpu::upload_data_to_textures(p_mngr.desc.uploadCtx, asset->textures, {
										 gpu::TextureUploadDesc{.data = skybox_ktx_data, .size = skybox_ktx_data_size, .uploadRegions = skybox_copy_regions},
										 gpu::TextureUploadDesc{
											 .data = diffuse_irradiance_ktx_data,
											 .size = diffuse_irradiance_ktx_data_size,
											 .uploadRegions = diffuse_irradiance_copy_regions
										 }
									 }, asset->stateTracker);

		ktxTexture2_Destroy(diffuse_irradiance_ktx);
		ktxTexture2_Destroy(skybox_ktx);
	}

	auto _destroy_pending_asset(EditorAssetManager &p_mngr, const PendingDestroy &p_pending_destroy) -> void
	{
		switch (p_pending_destroy.type)
		{
			case EAssetType::eTexture:
			{
				p_mngr.textureAssets.destroy(TextureAssetHandle{p_pending_destroy.handle});
				break;
			}
			case EAssetType::eMaterial:
			{
				p_mngr.materialAssets.destroy(MaterialAssetHandle{p_pending_destroy.handle});
				break;
			}
			case EAssetType::eStaticMesh:
			{
				p_mngr.staticMeshAssets.destroy(StaticMeshAssetHandle{p_pending_destroy.handle});
				break;
			}
			default: break;
		}
	}

	auto _destroy_job_payload(const CompletedDiskJob &p_job) -> void
	{
		switch (p_job.type)
		{
			case EAssetType::eTexture:
			{
				delete static_cast<DecodedTexturePayload *>(p_job.payload);
				break;
			}
			case EAssetType::eMaterial:
			{
				delete static_cast<DecodedMaterialPayload *>(p_job.payload);
				break;
			}
			case EAssetType::eStaticMesh:
			{
				delete static_cast<DecodedStaticMeshPayload *>(p_job.payload);
				break;
			}
			case EAssetType::eEnvironment:
			{
				delete static_cast<DecodedEnvironmentPayload *>(p_job.payload);
				break;
			}
			default: break;
		}
	}

	auto asset_mngr_create(EditorAssetManager &p_out_mngr, const EditorAssetManagerDesc &p_desc, const std::filesystem::path &p_root_dir) -> void
	{
		p_out_mngr.desc = p_desc;

		asset_registry_create(p_out_mngr.registry, p_root_dir);

		p_out_mngr.textureAssets.setDestructorUserData(&p_out_mngr);
		p_out_mngr.textureAssets.setDestructorFn(+[](TextureAsset *p_data, void *p_user_data) -> void
		{
			const auto mngr{static_cast<EditorAssetManager *>(p_user_data)};

			TST_ASSERT_MSG(ScopedAtomic{p_data->refCount}.load() == 0u, "You forgot to call texture_asset_release on one of your textures");

			gpu::resource_descriptor_heap_free_texture_slot(mngr->desc.gpuCtx, mngr->desc.resourceHeap, p_data->shaderReadHeapSlot);
			gpu::texture_destroy(mngr->desc.gpuCtx, p_data->texture);
		});

		p_out_mngr.materialAssets.setDestructorUserData(&p_out_mngr);
		p_out_mngr.materialAssets.setDestructorFn(+[](MaterialAsset *p_data, void *p_user_data) -> void
		{
			const auto mngr{static_cast<EditorAssetManager *>(p_user_data)};

			TST_ASSERT_MSG(ScopedAtomic{p_data->refCount}.load() == 0u, "You forgot to call material_asset_release on one of your materials");

			rnd::material_destroy(mngr->desc.materialMngr, p_data->material);

			// Release child texture dependencies
			for (TextureAssetHandle texture: p_data->textureDeps)
			{
				if (texture.valid())
					texture_asset_release(*mngr, texture);
			}
		});

		p_out_mngr.staticMeshAssets.setDestructorUserData(&p_out_mngr);
		p_out_mngr.staticMeshAssets.setDestructorFn(+[](StaticMeshAsset *p_data, void *p_user_data) -> void
		{
			const auto mngr{static_cast<EditorAssetManager *>(p_user_data)};

			TST_ASSERT_MSG(ScopedAtomic{p_data->refCount}.load() == 0u, "You forgot to call static_mesh_asset_release on one of your static meshes");

			rnd::static_mesh_destroy(mngr->desc.meshMngr, p_data->staticMesh);

			// Release child material dependencies
			for (MaterialAssetHandle material: p_data->materialDeps)
			{
				if (material.valid())
					material_asset_release(*mngr, material);
			}

			material_table_destroy(*mngr->desc.materialTblMngr, p_data->defaultMaterialTable);
		});

		p_out_mngr.executor = std::make_unique<tf::Executor>(std::thread::hardware_concurrency() - 1u);

		mutex_create(p_out_mngr.jobQueueMtx);
		mutex_create(p_out_mngr.toastMtx);

		condition_variable_create(p_out_mngr.toastCnd);

		constexpr Array<uint32, 4u> c_error_texture_pixel_data{0xFFFF00FFu, 0xFFFF00FFu, 0x00000000u, 0x00000000u};
		p_out_mngr.builtinAssets.errorTexture = texture_asset_create_from_memory(p_out_mngr, c_errorTextureId, {2u, 2u}, gpu::EFormat::eR8G8B8A8Srgb,
																				 std::span<const uint8>{
																					 (uint8 *) c_error_texture_pixel_data.data(),
																					 c_error_texture_pixel_data.size()
																				 });

		constexpr Array<uint32, 6u> c_default_environment_skybox_pixel_data{0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
		constexpr Array<uint32, 6u> c_default_environment_diffuse_irradiance_pixel_data{0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
		p_out_mngr.builtinAssets.defaultEnvironment = environment_asset_create_from_memory(p_out_mngr, c_defaultEnvironmentId, 1u, 1u, gpu::EFormat::eR8G8B8A8Srgb,
																						   std::span<const uint8>{
																							   (uint8 *) c_default_environment_skybox_pixel_data.data(),
																							   c_default_environment_skybox_pixel_data.size()
																						   }, std::span<const uint8>{
																							   (uint8 *) c_default_environment_diffuse_irradiance_pixel_data.data(),
																							   c_default_environment_diffuse_irradiance_pixel_data.size()
																						   });

		p_out_mngr.builtinAssets.defaultMaterial = material_asset_create_from_memory(p_out_mngr, c_defaultMaterialId);
		auto material_asset{material_asset_get(p_out_mngr, p_out_mngr.builtinAssets.defaultMaterial)};
		rnd::material_set_albedo_colour(p_out_mngr.desc.materialMngr, material_asset->material, {1.0f, 0.0f, 1.0f, 1.0f});
	}

	auto asset_mngr_destroy(EditorAssetManager &p_mngr) -> void
	{
		p_mngr.executor->wait_for_all();
		p_mngr.executor.reset();

		for (const auto &job: p_mngr.completedJobs)
			_destroy_job_payload(job);

		p_mngr.completedJobs.clear();

		for (const auto &pending: p_mngr.pendingDestroys)
			_destroy_pending_asset(p_mngr, pending);

		p_mngr.pendingDestroys.clear();

		material_asset_release(p_mngr, p_mngr.builtinAssets.defaultMaterial);
		environment_asset_release(p_mngr, p_mngr.builtinAssets.defaultEnvironment);
		texture_asset_release(p_mngr, p_mngr.builtinAssets.errorTexture);

		p_mngr.environmentAssets.clear();
		p_mngr.prefabAssets.clear();
		p_mngr.staticMeshAssets.clear();
		p_mngr.materialAssets.clear();
		p_mngr.textureAssets.clear();

		p_mngr.loadedEnvironments.clear();
		p_mngr.loadedPrefabs.clear();
		p_mngr.loadedStaticMeshes.clear();
		p_mngr.loadedMaterials.clear();
		p_mngr.loadedTextures.clear();

		condition_variable_destroy(p_mngr.toastCnd);
		mutex_destroy(p_mngr.toastMtx);
		mutex_destroy(p_mngr.jobQueueMtx);

		asset_registry_destroy(p_mngr.registry);
	}

	auto asset_mngr_update(EditorAssetManager &p_mngr) -> void
	{
		static constexpr uint32 c_max_jobs_per_frame{2u};
		static constexpr auto   c_max_process_time{std::chrono::milliseconds(2)}; // Max 2 milliseconds for 4 jobs to process

		uint32 processed_count{0u};
		auto   start_time{std::chrono::high_resolution_clock::now()};

		{
			TSTE_PROFILE_SCP_N("Process completed jobs");

			while (processed_count < c_max_jobs_per_frame)
			{
				if (processed_count > 0u && (std::chrono::high_resolution_clock::now() - start_time) >= c_max_process_time)
					break;

				CompletedDiskJob job{};
				{
					mutex_lock(p_mngr.jobQueueMtx);
					if (p_mngr.completedJobs.empty())
					{
						mutex_unlock(p_mngr.jobQueueMtx);
						break;
					}
					job = p_mngr.completedJobs.front();
					p_mngr.completedJobs.pop_front();
					mutex_unlock(p_mngr.jobQueueMtx);
				}

				switch (job.type)
				{
					case EAssetType::eTexture: _process_completed_texture_job(p_mngr, job);
						break;
					case EAssetType::eMaterial: _process_completed_material_job(p_mngr, job);
						break;
					case EAssetType::eStaticMesh: _process_completed_static_mesh_job(p_mngr, job);
						break;
					case EAssetType::ePrefab: _process_completed_prefab_job(p_mngr, job);
						break;
					case EAssetType::eEnvironment: _process_completed_environment_job(p_mngr, job);
						break;
					default: break;
				}

				_destroy_job_payload(job);
				++processed_count;
			}
		}

		{
			TSTE_PROFILE_SCP_N("Remove unused assets");

			// Remove all unused assets
			#define TSTE_REMOVE_UNUSED(__name, __name_upper, __name_plural_upper){\
				std::unique_lock<std::shared_mutex> _lock{p_mngr.loaded##__name_plural_upper##Mtx};\
				for (auto __name##_it{p_mngr.loaded##__name_plural_upper.begin()}; __name##_it != p_mngr.loaded##__name_plural_upper.end();)\
				{\
				const __name_upper##Asset &asset{p_mngr.__name##Assets[__name##_it->second]};\
				if (ScopedAtomic{asset.refCount}.load() == 0u && asset.state != EAssetState::eLoading && asset.state != EAssetState::eUploadingToGPU)\
				{\
				p_mngr.pendingDestroys.emplace_back(PendingDestroy{p_mngr.frameCounter, static_cast<uint64>(__name##_it->second), EAssetType::e##__name_upper});\
				__name##_it = p_mngr.loaded##__name_plural_upper.erase(__name##_it);\
				}\
				else\
				++__name##_it;\
				}}

			TSTE_REMOVE_UNUSED(texture, Texture, Textures);
			TSTE_REMOVE_UNUSED(material, Material, Materials);
			TSTE_REMOVE_UNUSED(staticMesh, StaticMesh, StaticMeshes);
			TSTE_REMOVE_UNUSED(prefab, Prefab, Prefabs);
			TSTE_REMOVE_UNUSED(environment, Environment, Environments);

			for (auto it{p_mngr.pendingDestroys.begin()}; it != p_mngr.pendingDestroys.end();)
			{
				if (p_mngr.frameCounter - it->frame >= c_maxFramesInFlight)
				{
					_destroy_pending_asset(p_mngr, *it);
					it = p_mngr.pendingDestroys.erase(it);
				}
				else
					++it;
			}

			#undef TSTE_REMOVE_UNUSED
		}

		++p_mngr.frameCounter;
	}

	#define TSTE_FIND_EXISTING_ASSET(__loaded_name, __assets_name)\
		std::unique_lock<std::shared_mutex> _lock{p_mngr.__loaded_name##Mtx};\
		if (const auto it{p_mngr.__loaded_name.find(p_id)}; it != p_mngr.__loaded_name.end())\
		{\
		if (const auto asset{p_mngr.__assets_name.try_get(it->second)})\
		{\
		ScopedAtomic ref_count{asset->refCount};\
		++ref_count;\
		return it->second;\
		}\
		}

	#define TSTE_ASSET_ACQUIRE(__assets_name, __asset_type)\
		__asset_type *asset{p_mngr.__assets_name.try_get(p_handle)};\
		if (!asset) return;\
		ScopedAtomic ref_count{asset->refCount};\
		++ref_count;

	#define TSTE_ASSET_RELEASE(__assets_name, __asset_type)\
		__asset_type *asset{p_mngr.__assets_name.try_get(p_handle)};\
		if (!asset) return;\
		ScopedAtomic ref_count{asset->refCount};\
		TST_ASSERT_MSG(ref_count.load() > 0u, "Ref count for {} is 0", #__asset_type);\
		--ref_count

	auto texture_asset_acquire(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void
	{
		TSTE_ASSET_ACQUIRE(textureAssets, TextureAsset);
	}

	auto texture_asset_release(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void
	{
		TSTE_ASSET_RELEASE(textureAssets, TextureAsset);
	}

	auto texture_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> TextureAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		TSTE_FIND_EXISTING_ASSET(loadedTextures, textureAssets);

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		TST_LOG_TRACE("Attempting to load texture: {}", metadata->path.string());
		if (!metadata)
		{
			TST_LOG_WARN("Texture asset {} has no metadata", p_id);
			return nullptr;
		}

		TST_ASSERT_MSG(metadata->type == EAssetType::eTexture, "Texture asset's metadata is of a different type to texture!");

		const TextureImportSettings &import_settings{
			std::holds_alternative<TextureImportSettings>(metadata->importSettings) ? std::get<TextureImportSettings>(metadata->importSettings) : TextureImportSettings{}
		};

		const gpu::StateTrackerHandle state_tracker{gpu::state_tracker_register(p_mngr.desc.uploadCtx, 1u)};

		const TextureAssetHandle out_handle{
			p_mngr.textureAssets.emplace(TextureAsset{
											 .id = p_id,
											 .refCount = 1u,
											 .state = EAssetState::eLoading,
											 .texture = gpu::texture_register_null(p_mngr.desc.gpuCtx),
											 .stateTracker = state_tracker,
											 .shaderReadHeapSlot = gpu::resource_descriptor_heap_alloc_texture_slot(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap)
										 })
		};

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, state_tracker, [out_handle, &p_mngr]() -> void
		{
			const auto asset{p_mngr.textureAssets.try_get(out_handle)};
			if (!asset)
				return;

			{
				ScopedAtomic state{asset->state};
				state.store(EAssetState::eReady);
			}
			asset->stateTracker = nullptr;

			TST_LOG_INFO("Texture is ready: {}", asset->id);
		});

		{
			// std::unique_lock<std::shared_mutex> lock{p_mngr.loadedTexturesMtx};
			p_mngr.loadedTextures[p_id] = out_handle;
		}

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_texture_load_job(p_mngr, p_id, import_settings, cache_path);

		return out_handle;
	}

	auto texture_asset_reimport(EditorAssetManager &p_mngr, AssetID p_id) -> bool
	{
		AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return false;

		const std::filesystem::path texture_path{asset_registry_resolve(p_mngr.registry, p_id)};
		const std::filesystem::path metadata_path{std::filesystem::path{texture_path}.concat(".tmeta")};

		std::error_code error_code{};
		if (std::filesystem::exists(texture_path, error_code))
			metadata->sourceWriteTime = std::filesystem::last_write_time(texture_path, error_code).time_since_epoch().count();
		if (std::filesystem::exists(texture_path, error_code))
			metadata->metaWriteTime = std::filesystem::last_write_time(metadata_path, error_code).time_since_epoch().count();

		TextureAssetHandle texture_handle{nullptr};

		{
			std::shared_lock<std::shared_mutex> lock{p_mngr.loadedTexturesMtx};
			const auto                          loaded_it{p_mngr.loadedTextures.find(p_id)};
			if (loaded_it == p_mngr.loadedTextures.end())
				return false;
			texture_handle = loaded_it->second;
		}

		TextureAsset *asset{p_mngr.textureAssets.try_get(texture_handle)};
		if (!asset || std::atomic_ref<EAssetState>{asset->state}.load() == EAssetState::eLoading) // You cannot "reimport" an asset that is still importing
			return false;

		gpu::GPUContext *                       gpu_ctx{p_mngr.desc.gpuCtx};
		gpu::UploadContext *                    upload_ctx{p_mngr.desc.uploadCtx};
		gpu::FrameContext *                     frame_ctx{p_mngr.desc.frameCtx};
		const gpu::ResourceDescriptorHeapHandle resource_heap{p_mngr.desc.resourceHeap};

		gpu::defer_texture_deletion_n(frame_ctx, asset->texture);
		gpu::defer_texture_heap_slot_freeing_n(frame_ctx, resource_heap, asset->shaderReadHeapSlot);

		asset->texture            = gpu::texture_register_null(gpu_ctx);
		asset->shaderReadHeapSlot = gpu::resource_descriptor_heap_alloc_texture_slot(gpu_ctx, resource_heap);
		asset->stateTracker       = gpu::state_tracker_register(upload_ctx, 1u);

		{
			ScopedAtomic state{asset->state};
			state.store(EAssetState::eLoading);
		}

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, asset->stateTracker, [&p_mngr, texture_handle]() -> void
		{
			if (const auto texture{p_mngr.textureAssets.try_get(texture_handle)})
			{
				{
					ScopedAtomic state{texture->state};
					state.store(EAssetState::eReady);
				}
				texture->stateTracker = nullptr;
			}
		});

		// Find all the materials referencing this texture and update them with the new gpu handles
		{
			std::shared_lock<std::shared_mutex> lock{p_mngr.loadedMaterialsMtx};
			auto                                loaded_materials{p_mngr.loadedMaterials | std::views::values};
			p_mngr.materialAssets.for_each(loaded_materials, [&p_mngr, &asset, texture_handle](MaterialAsset &p_mat, uint64 p_idx) -> void
			{
				for (uint8 i{0u}; i < TST_ENUM_VAL(rnd::EMaterialTextureType::eMax); ++i)
				{
					const auto texture_type{static_cast<rnd::EMaterialTextureType>(i)};

					if (p_mat.textureDeps[texture_type] == texture_handle)
					{
						rnd::material_set_texture(p_mngr.desc.materialMngr, p_mat.material, texture_type, rnd::MaterialTexture{
													  .texture = asset->texture,
													  .stateTracker = asset->stateTracker,
													  .shaderReadHeapSlot = asset->shaderReadHeapSlot
												  });
					}
				}
			});
		}

		const TextureImportSettings &import_settings{
			std::holds_alternative<TextureImportSettings>(metadata->importSettings) ? std::get<TextureImportSettings>(metadata->importSettings) : TextureImportSettings{}
		};

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_texture_load_job(p_mngr, p_id, import_settings, cache_path);

		return true;
	}

	auto texture_asset_get(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> TextureAsset *
	{
		return p_mngr.textureAssets.try_get(p_handle);
	}

	auto texture_asset_get(const EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> const TextureAsset *
	{
		return p_mngr.textureAssets.try_get(p_handle);
	}

	auto texture_asset_create_from_memory(EditorAssetManager &   p_mngr, AssetID p_id, math::UInt2 p_extent, gpu::EFormat p_format,
										  std::span<const uint8> p_pixels) -> TextureAssetHandle
	{
		const gpu::StateTrackerHandle state_tracker{gpu::state_tracker_register(p_mngr.desc.uploadCtx, 1u)};

		TextureAsset texture_asset{
			.id = p_id,
			.refCount = 1u,
			.state = EAssetState::eUploadingToGPU,
			.texture = gpu::texture_register_null(p_mngr.desc.gpuCtx),
			.stateTracker = state_tracker,
			.shaderReadHeapSlot = gpu::resource_descriptor_heap_alloc_texture_slot(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap)
		};

		const TextureAssetHandle out_handle{p_mngr.textureAssets.emplace(texture_asset)};

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, state_tracker, [out_handle, &p_mngr]() -> void
		{
			const auto asset{p_mngr.textureAssets.try_get(out_handle)};
			if (!asset)
				return;
			{
				ScopedAtomic state{asset->state};
				state.store(EAssetState::eReady);
			}
			asset->stateTracker = nullptr;
		});

		if (p_id != c_invalidAssetId)
		{
			std::unique_lock<std::shared_mutex> lock{p_mngr.loadedTexturesMtx};
			p_mngr.loadedTextures[p_id] = out_handle;
		}

		gpu::TextureDesc texture_desc{};
		texture_desc.mipCount    = 1u;
		texture_desc.extent      = {p_extent.x, p_extent.y, 1u};
		texture_desc.layerCount  = 1u;
		texture_desc.type        = gpu::ETextureType::e2D;
		texture_desc.sampleCount = gpu::ESampleCount::e1;
		texture_desc.format      = p_format;
		texture_desc.usage       = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst;

		// Create the texture and heap slot into the pre-allocated handles
		gpu::texture_create_into(p_mngr.desc.gpuCtx, texture_asset.texture, texture_desc);
		gpu::resource_descriptor_heap_write_texture(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, texture_asset.shaderReadHeapSlot, texture_asset.texture, false);

		gpu::BufferTextureCopyRegion copy_region{
			.bufferOffset = 0ull,
			.textureOffset = {0, 0, 0},
			.textureExtent = {0u, 0u, 0u},
			.textureSubresource = {.mipLevel = 0u, .baseLayer = 0u, .layerCount = 1u}
		};

		gpu::upload_data_to_textures(p_mngr.desc.uploadCtx, texture_asset.texture,
									 gpu::TextureUploadDesc{.data = p_pixels.data(), .size = p_pixels.size(), .uploadRegions = copy_region}, texture_asset.stateTracker);

		return out_handle;
	}

	auto material_asset_acquire(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void
	{
		TSTE_ASSET_ACQUIRE(materialAssets, MaterialAsset);
	}

	auto material_asset_release(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void
	{
		TSTE_ASSET_RELEASE(materialAssets, MaterialAsset);
	}

	auto material_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		TSTE_FIND_EXISTING_ASSET(loadedMaterials, materialAssets);

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::eMaterial, "Material asset's metadata is of a different type to material!");

		rnd::MaterialManager *material_mngr{p_mngr.desc.materialMngr};

		rnd::MaterialHandle rnd_material{rnd::material_create(material_mngr)};

		MaterialAsset material_asset{};
		material_asset.id       = p_id;
		material_asset.refCount = 1u;
		material_asset.state    = EAssetState::eLoading;
		material_asset.material = rnd_material;

		const MaterialAssetHandle out_handle{p_mngr.materialAssets.emplace(material_asset)};

		{
			// std::unique_lock<std::shared_mutex> lock{p_mngr.loadedMaterialsMtx};
			p_mngr.loadedMaterials[p_id] = out_handle;
		}

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};

		_dispatch_material_load_job(p_mngr, p_id, cache_path);

		return out_handle;
	}

	auto material_asset_set_texture(EditorAssetManager &p_mngr, MaterialAssetHandle p_material, TextureAssetHandle p_texture, rnd::EMaterialTextureType p_type) -> void
	{
		MaterialAsset *material{p_mngr.materialAssets.try_get(p_material)};
		if (!material)
			return;

		TextureAsset *texture{p_mngr.textureAssets.try_get(p_texture)};
		if (!texture)
			return;

		texture_asset_release(p_mngr, material->textureDeps[p_type]);
		texture_asset_acquire(p_mngr, p_texture);
		material->textureDeps[p_type] = p_texture;
		rnd::material_set_texture(p_mngr.desc.materialMngr, material->material, p_type,
								  rnd::MaterialTexture{texture->texture, texture->stateTracker, texture->shaderReadHeapSlot});
	}

	auto material_asset_get(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> MaterialAsset *
	{
		return p_mngr.materialAssets.try_get(p_handle);
	}

	auto material_asset_get(const EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> const MaterialAsset *
	{
		return p_mngr.materialAssets.try_get(p_handle);
	}

	auto material_asset_create_new(EditorAssetManager &p_mngr, const std::filesystem::path &p_relative_dir, StringView p_name) -> AssetID
	{
		std::filesystem::path relative_path{p_relative_dir / std::format("{}.tmat", p_name)};
		// Rename if a file with the same name already exists
		uint32 number_suffix{0u};
		while (std::filesystem::exists(p_mngr.registry.rootDirectory / relative_path))
			relative_path = p_relative_dir / std::format("{}_({}).tmat", p_name, number_suffix);

		const std::filesystem::path absolute_path{p_mngr.registry.rootDirectory / relative_path};
		const std::filesystem::path metadata_path{std::filesystem::path{absolute_path}.concat(".tmeta")};

		if (!_material_asset_data_serialise(absolute_path, MaterialAssetData{}))
			return c_invalidAssetId;

		// Create and serialise the metadata
		const AssetID  new_id{asset_registry_register(p_mngr.registry, relative_path, EAssetType::eMaterial)};
		AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, new_id)};
		metadata->sourceWriteTime = std::filesystem::last_write_time(absolute_path).time_since_epoch().count();
		if (!asset_metadata_serialise(metadata_path, *metadata))
		{
			asset_registry_remove(p_mngr.registry, new_id);
			std::filesystem::remove(absolute_path);
			return c_invalidAssetId;
		}

		return new_id;
	}

	auto material_asset_save(EditorAssetManager &p_mngr, MaterialAssetHandle p_material) -> bool
	{
		const MaterialAsset *asset{p_mngr.materialAssets.try_get(p_material)};
		if (!asset)
			return false;

		const std::filesystem::path absolute_path{asset_registry_resolve(p_mngr.registry, asset->id)};
		if (absolute_path.empty())
			return false;

		const rnd::Material *material{rnd::material_try_get(p_mngr.desc.materialMngr, asset->material)};
		if (!material)
			return false;

		rnd::PerMaterialTextureArray<AssetID> texture_ids;

		for (uint8 i{0u}; i < static_cast<uint8_t>(rnd::EMaterialTextureType::eMax); ++i)
		{
			const auto          texture_type{static_cast<rnd::EMaterialTextureType>(i)};
			const TextureAsset *texture{p_mngr.textureAssets.try_get(asset->textureDeps[texture_type])};
			texture_ids[texture_type] = texture ? texture->id : c_invalidAssetId;
		}

		const rnd::MaterialParams &material_params{material->params};
		if (!_material_asset_data_serialise(absolute_path, MaterialAssetData{
												.textureIds = texture_ids,
												.albedoColour = material_params.albedoColour,
												.roughness = material_params.roughness,
												.metalness = material_params.metalness,
												.flags = material_params.flags
											}))
		{
			return false;
		}

		if (AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, asset->id)})
			metadata->sourceWriteTime = std::filesystem::last_write_time(absolute_path).time_since_epoch().count();

		return true;
	}

	auto material_asset_create_from_memory(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle
	{
		MaterialAsset             material_asset{.id = p_id, .refCount = 1u, .state = EAssetState::eReady, .material = rnd::material_create(p_mngr.desc.materialMngr)};
		const MaterialAssetHandle out_handle{p_mngr.materialAssets.emplace(material_asset)};

		if (p_id != c_invalidAssetId)
		{
			std::unique_lock<std::shared_mutex> lock{p_mngr.loadedMaterialsMtx};
			p_mngr.loadedMaterials[p_id] = out_handle;
		}

		return out_handle;
	}

	auto static_mesh_asset_acquire(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void
	{
		TSTE_ASSET_ACQUIRE(staticMeshAssets, StaticMeshAsset);
	}

	auto static_mesh_asset_release(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void
	{
		TSTE_ASSET_RELEASE(staticMeshAssets, StaticMeshAsset);
	}

	auto static_mesh_asset_get(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> StaticMeshAsset *
	{
		return p_mngr.staticMeshAssets.try_get(p_handle);
	}

	auto static_mesh_asset_get(const EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> const StaticMeshAsset *
	{
		return p_mngr.staticMeshAssets.try_get(p_handle);
	}

	auto static_mesh_asset_get_state(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> EAssetState
	{
		StaticMeshAsset *asset{p_mngr.staticMeshAssets.try_get(p_handle)};
		if (!asset)
			return EAssetState::eFailed;

		ScopedAtomic state{asset->state};
		return state.load();
	}

	auto static_mesh_asset_get_rnd_mesh(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> rnd::StaticMeshHandle
	{
		StaticMeshAsset *asset{p_mngr.staticMeshAssets.try_get(p_handle)};
		if (!asset)
			return nullptr;

		return asset->staticMesh;
	}

	auto static_mesh_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> StaticMeshAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		TSTE_FIND_EXISTING_ASSET(loadedStaticMeshes, staticMeshAssets);

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::eStaticMesh, "Static mesh asset's metadata is of a different type to static mesh!");

		rnd::MeshManager *mesh_mngr{p_mngr.desc.meshMngr};

		rnd::StaticMeshHandle rnd_static_mesh{rnd::static_mesh_register(mesh_mngr)};

		const gpu::StateTrackerHandle state_tracker{gpu::state_tracker_register(p_mngr.desc.uploadCtx, 1u)};

		const StaticMeshAssetHandle out_handle{
			p_mngr.staticMeshAssets.emplace(StaticMeshAsset{
												.id = p_id,
												.refCount = 1u,
												.state = EAssetState::eLoading,
												.staticMesh = rnd_static_mesh,
												.stateTracker = state_tracker
											})
		};

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, state_tracker, [out_handle, &p_mngr]() -> void
		{
			const auto asset{p_mngr.staticMeshAssets.try_get(out_handle)};
			if (!asset)
				return;

			{
				ScopedAtomic state{asset->state};
				state.store(EAssetState::eReady);
			}
			asset->stateTracker = nullptr;
		});

		{
			// std::unique_lock<std::shared_mutex> lock{p_mngr.loadedStaticMeshesMtx};
			p_mngr.loadedStaticMeshes[p_id] = out_handle;
		}

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};

		_dispatch_static_mesh_load_job(p_mngr, p_id, cache_path);

		return out_handle;
	}

	auto prefab_asset_acquire(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void
	{
		TSTE_ASSET_ACQUIRE(prefabAssets, PrefabAsset);
	}

	auto prefab_asset_release(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void
	{
		TSTE_ASSET_RELEASE(prefabAssets, PrefabAsset);
	}

	auto prefab_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> PrefabAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		TSTE_FIND_EXISTING_ASSET(loadedPrefabs, prefabAssets);

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::ePrefab, "Prefab asset's metadata is of a different type to prefab!");

		const PrefabAssetHandle out_handle{p_mngr.prefabAssets.emplace(PrefabAsset{.id = p_id, .refCount = 1u, .state = EAssetState::eLoading})};

		{
			// std::unique_lock<std::shared_mutex> lock{p_mngr.loadedPrefabsMtx};
			p_mngr.loadedPrefabs[p_id] = out_handle;
		}

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_prefab_load_job(p_mngr, p_id, cache_path);

		return out_handle;
	}

	auto prefab_asset_get(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> PrefabAsset *
	{
		return p_mngr.prefabAssets.try_get(p_handle);
	}

	auto prefab_asset_get(const EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> const PrefabAsset *
	{
		return p_mngr.prefabAssets.try_get(p_handle);
	}

	auto prefab_asset_get_sub_assets(EditorAssetManager &p_mngr, AssetID p_id) -> const Vector<SubAssetEntry> *
	{
		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::ePrefab, "Prefab asset's metadata is of a different type to prefab!");

		const auto &prefab_import_settings{std::get<PrefabImportSettings>(metadata->importSettings)};
		return &prefab_import_settings.subAssets;
	}

	auto environment_asset_acquire(EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> void
	{
		TSTE_ASSET_ACQUIRE(environmentAssets, EnvironmentAsset);
	}

	auto environment_asset_release(EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> void
	{
		TSTE_ASSET_RELEASE(environmentAssets, EnvironmentAsset);
	}

	auto environment_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> EnvironmentAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		TSTE_FIND_EXISTING_ASSET(loadedEnvironments, environmentAssets);

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::eEnvironment, "Environment asset's metadata is of a different type to environment!");

		const EnvironmentImportSettings &import_settings{
			std::holds_alternative<EnvironmentImportSettings>(metadata->importSettings)
				? std::get<EnvironmentImportSettings>(metadata->importSettings)
				: EnvironmentImportSettings{}
		};

		const gpu::StateTrackerHandle state_tracker{gpu::state_tracker_register(p_mngr.desc.uploadCtx, 1u)};

		EnvironmentAsset out_asset{.id = p_id, .refCount = 1u, .state = EAssetState::eLoading, .stateTracker = state_tracker};

		gpu::texture_register_null_n(p_mngr.desc.gpuCtx, out_asset.textures);
		gpu::resource_descriptor_heap_alloc_texture_slots(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, out_asset.shaderReadHeapSlots);

		const EnvironmentAssetHandle out_handle{p_mngr.environmentAssets.emplace(out_asset)};

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, state_tracker, [out_handle, &p_mngr]() -> void
		{
			const auto asset{p_mngr.environmentAssets.try_get(out_handle)};
			if (!asset)
				return;

			{
				ScopedAtomic state{asset->state};
				state.store(EAssetState::eReady);
			}
			asset->stateTracker = nullptr;
		});

		{
			// std::unique_lock<std::shared_mutex> lock{p_mngr.loadedEnvironmentsMtx};
			p_mngr.loadedEnvironments[p_id] = out_handle;
		}

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_environment_load_job(p_mngr, p_id, import_settings, cache_path);

		return out_handle;
	}

	auto environment_asset_get(EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> EnvironmentAsset *
	{
		return p_mngr.environmentAssets.try_get(p_handle);
	}

	auto environment_asset_get(const EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> const EnvironmentAsset *
	{
		return p_mngr.environmentAssets.try_get(p_handle);
	}

	auto environment_asset_create_from_memory(EditorAssetManager &   p_mngr, AssetID p_id, uint32 p_skybox_resolution, uint32 p_diffuse_irradiance_resolution,
											  gpu::EFormat           p_format, std::span<const uint8> p_skybox_pixels,
											  std::span<const uint8> p_diffuse_irradiance_pixels) -> EnvironmentAssetHandle
	{
		const gpu::StateTrackerHandle state_tracker{gpu::state_tracker_register(p_mngr.desc.uploadCtx, 1u)};

		EnvironmentAsset environment_asset{.id = p_id, .refCount = 1u, .state = EAssetState::eUploadingToGPU, .stateTracker = state_tracker};

		gpu::texture_register_null_n(p_mngr.desc.gpuCtx, environment_asset.textures);
		gpu::resource_descriptor_heap_alloc_texture_slots(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, environment_asset.shaderReadHeapSlots);

		const EnvironmentAssetHandle out_handle{p_mngr.environmentAssets.emplace(environment_asset)};

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, state_tracker, [out_handle, &p_mngr]() -> void
		{
			const auto asset{p_mngr.environmentAssets.try_get(out_handle)};
			if (!asset)
				return;

			{
				ScopedAtomic state{asset->state};
				state.store(EAssetState::eReady);
			}
			asset->stateTracker = nullptr;
		});

		if (p_id != c_invalidAssetId)
		{
			std::unique_lock<std::shared_mutex> lock{p_mngr.loadedEnvironmentsMtx};
			p_mngr.loadedEnvironments[p_id] = out_handle;
		}

		TST_EARRAY(gpu::TextureDesc, EEnvironmentMapType) texture_descs;
		texture_descs[EEnvironmentMapType::eSkybox] = {
			.extent = {p_skybox_resolution, p_skybox_resolution, 1u},
			.mipCount = 1u,
			.layerCount = 6u,
			.type = gpu::ETextureType::eCube,
			.sampleCount = gpu::ESampleCount::e1,
			.format = p_format,
			.usage = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst,
		};
		texture_descs[EEnvironmentMapType::eDiffuseIrradiance] = {
			.extent = {p_diffuse_irradiance_resolution, p_diffuse_irradiance_resolution, 1u},
			.mipCount = 1u,
			.layerCount = 6u,
			.type = gpu::ETextureType::eCube,
			.sampleCount = gpu::ESampleCount::e1,
			.format = p_format,
			.usage = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst,
		};

		// Create the texture and heap slot into the pre-allocated handles
		gpu::texture_create_into_n(p_mngr.desc.gpuCtx, texture_descs, environment_asset.textures);
		gpu::resource_descriptor_heap_write_textures(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, environment_asset.shaderReadHeapSlots, environment_asset.textures,
													 false, gpu::c_allMipLevels);

		gpu::upload_data_to_textures(p_mngr.desc.uploadCtx, environment_asset.textures, {
										 gpu::TextureUploadDesc{
											 .data = p_skybox_pixels.data(),
											 .size = p_skybox_pixels.size(),
											 .uploadRegions = gpu::BufferTextureCopyRegion{
												 .textureOffset = {0, 0, 0},
												 .textureExtent = {0u, 0u, 0u},
												 .textureSubresource = {.mipLevel = 0u, .baseLayer = 0u, .layerCount = 6u}
											 }
										 },
										 gpu::TextureUploadDesc{
											 .data = p_diffuse_irradiance_pixels.data(),
											 .size = p_diffuse_irradiance_pixels.size(),
											 .uploadRegions = gpu::BufferTextureCopyRegion{
												 .textureOffset = {0, 0, 0},
												 .textureExtent = {0u, 0u, 0u},
												 .textureSubresource = {.mipLevel = 0u, .baseLayer = 0u, .layerCount = 6u}
											 }
										 }
									 }, state_tracker);

		return out_handle;
	}
}
