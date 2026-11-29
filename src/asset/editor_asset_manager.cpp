#include "toaster_editor/asset/editor_asset_manager.hpp"
#include "toaster_editor/asset/ddc.hpp"

#include <execution>
#include <print>
#include <fstream>
#include <toast_gpu/api.hpp>
#include <toast_gpu/frame.hpp>
#include <toast_gpu/upload.hpp>

#include <stb/stb_image.h>

#include <simdjson.h>

#include <fastgltf/core.hpp>
#include <fastgltf/types.hpp>
#include <fastgltf/tools.hpp>

#include <meshoptimizer.h>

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

	auto _decode_texture_from_disk(const std::filesystem::path &p_path, const TextureImportSettings &p_import_settings, DecodedTexturePayload *p_payload) -> bool
	{
		int32 width{0};
		int32 height{0};
		int32 num_channels{0};

		uint8 *data{stbi_load(p_path.string().c_str(), &width, &height, &num_channels, 4)};
		if (!data)
			return false;

		const uint64 buffer_size{width * height * sizeof(uint32)};
		p_payload->pixelData.resize(buffer_size);
		std::memcpy(p_payload->pixelData.data(), data, buffer_size);

		p_payload->format    = p_import_settings.srgb ? gpu::EFormat::eR8G8B8A8Srgb : gpu::EFormat::eR8G8B8A8Unorm;
		p_payload->extent    = {static_cast<uint32>(width), static_cast<uint32>(height)};
		p_payload->mipLevels = p_import_settings.generateMips ? static_cast<uint32>(std::floor(std::log2(std::max(width, height)))) + 1u : 1u;

		stbi_image_free(data);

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

			AssetID material_id{c_invalidAssetId};
			if (primitive.materialIndex.has_value())
			{
				const uint64 gltf_material_index{primitive.materialIndex.value()};
				if (gltf_material_index < p_scene_material_ids.size())
					material_id = p_scene_material_ids[gltf_material_index];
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
														  &height, &num_channels, 4);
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
																			 static_cast<int32>(buffer_view.byteLength), &width, &height, &num_channels, 4);
										  },
										  [&](const fastgltf::sources::ByteView &byteView) -> void
										  {
											  pixels = stbi_load_from_memory(reinterpret_cast<const uint8 *>(byteView.bytes.data() + buffer_view.byteOffset),
																			 static_cast<int32>(buffer_view.byteLength), &width, &height, &num_channels, 4);
										  }
									  }, buffer.data);
					   }
				   }, image.data);

		if (!pixels || width == 0 || height == 0)
		{
			stbi_image_free(pixels);
			return false;
		}

		const uint64 buffer_size{width * height * sizeof(uint32)};
		p_payload->pixelData.resize(buffer_size);
		std::memcpy(p_payload->pixelData.data(), pixels, buffer_size);

		p_payload->extent    = {static_cast<uint32>(width), static_cast<uint32>(height)};
		p_payload->format    = p_import_settings.srgb ? gpu::EFormat::eR8G8B8A8Srgb : gpu::EFormat::eR8G8B8A8Unorm;
		p_payload->mipLevels = p_import_settings.generateMips ? static_cast<uint32>(std::floor(std::log2(std::max(width, height)))) + 1u : 1u;

		stbi_image_free(pixels);

		return true;
	}

	auto _resolve_gltf_texture_asset_id(const fastgltf::Asset &        p_gltf, uint32 p_index, const std::filesystem::path &p_gltf_dir, const AssetRegistry &p_registry,
										std::span<const SubAssetEntry> p_sub_assets) -> AssetID
	{
		if (p_index >= p_gltf.textures.size())
			return c_invalidAssetId;

		const fastgltf::Texture &texture{p_gltf.textures[p_index]};
		if (!texture.imageIndex.has_value())
			return c_invalidAssetId;

		const uint32 image_index{static_cast<uint32>(texture.imageIndex.value())};
		if (image_index >= p_gltf.images.size())
			return c_invalidAssetId;

		const fastgltf::Image &image{p_gltf.images[image_index]};

		if (const auto uri{std::get_if<fastgltf::sources::URI>(&image.data)})
		{
			const std::filesystem::path relative_uri{uri->uri->path()};
			const std::filesystem::path full_texture_path{p_gltf_dir / relative_uri};
			return asset_registry_get_from_path(p_registry, full_texture_path);
		}

		for (const auto &sub_asset: p_sub_assets)
		{
			if (sub_asset.type == EAssetType::eTexture && sub_asset.index == image_index)
				return sub_asset.id;
		}

		return c_invalidAssetId;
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
		p_out_payload->assetData.metalness = material.pbrData.metallicFactor;
		if (material.doubleSided)
			p_out_payload->assetData.flags &= ~rnd::EMaterialFlagBits::eBackfaceCulling;

		p_out_payload->assetData.textureIds.fill(c_invalidAssetId);

		if (material.pbrData.baseColorTexture.has_value())
		{
			p_out_payload->assetData.textureIds[rnd::EMaterialTextureType::eAlbedoMap] =
					_resolve_gltf_texture_asset_id(p_gltf, material.pbrData.baseColorTexture->textureIndex, p_gltf_dir, p_registry, p_sub_assets);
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
		mtx_lock(&p_mngr.toastMtx);
		if (p_mngr.activeToastings.contains(p_id))
		{
			while (p_mngr.activeToastings.contains(p_id))
				cnd_wait(&p_mngr.toastCnd, &p_mngr.toastMtx);

			mtx_unlock(&p_mngr.toastMtx);
			return true;
		}

		p_mngr.activeToastings.insert(p_id);

		mtx_unlock(&p_mngr.toastMtx);

		const auto release_toast_lock{
			[&p_mngr, p_id]() -> void
			{
				mtx_lock(&p_mngr.toastMtx);
				p_mngr.activeToastings.erase(p_id);
				mtx_unlock(&p_mngr.toastMtx);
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

		fastgltf::Parser parser{};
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
		Vector<AssetID> scene_material_ids{asset.materials.size(), c_invalidAssetId};
		for (const auto &sub_asset: prefab_import_settings.subAssets)
		{
			if (sub_asset.type == EAssetType::eMaterial && sub_asset.index < scene_material_ids.size())
				scene_material_ids[sub_asset.index] = sub_asset.id;
		}

		// Decode and serialise each sub asset to .tcache in parallel
		std::for_each(std::execution::par_unseq, prefab_import_settings.subAssets.begin(), prefab_import_settings.subAssets.end(),
					  [&](const SubAssetEntry &p_sub_asset) -> void
					  {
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
								  if (_decode_embedded_gltf_texture(asset, p_sub_asset.index, std::get<TextureImportSettings>(sub_asset_metadata->importSettings),
																	&payload))
									  texture_binary_serialise(sub_asset_cache_path, p_sub_asset.id, payload);
								  break;
							  }
							  case EAssetType::eMaterial:
							  {
								  DecodedMaterialPayload payload{};
								  if (_decode_gltf_material(asset, p_sub_asset.index, absolute_path.parent_path(), p_mngr.registry, prefab_import_settings.subAssets,
															&payload))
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
					  });

		// Extract the prefab nodes from the prefab's .gltf file and serialise them to .tcache
		Vector<PrefabNode> prefab_nodes;
		_flatten_gltf_scene_node_hierarchy(asset, prefab_import_settings, prefab_nodes);

		const std::filesystem::path prefab_cache_path{ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata))};
		const bool                  success{prefab_binary_serialise(prefab_cache_path, p_id, {prefab_nodes})};

		release_toast_lock();

		return success;
	}

	auto _dispatch_texture_load_job(EditorAssetManager &         p_mngr, AssetID p_id, const TextureImportSettings &p_import_settings,
									const std::filesystem::path &p_cache_path) -> void
	{
		std::thread{
			[&p_mngr, texture_path = asset_registry_resolve(p_mngr.registry, p_id), p_id, p_import_settings, p_cache_path]()
			{
				auto payload{new DecodedTexturePayload{}};
				bool success{false};

				const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
				TST_PERMA_ASSERT(metadata);

				// If the texture is a sub asset of a prefab (Embedded texture), it does not have an associated texture source file
				const bool is_virtual{metadata->parentId != c_invalidAssetId};

				// Check if the texture was previously cached and attempt to deserialise
				std::error_code error_code{};
				if (!p_cache_path.empty() && std::filesystem::exists(p_cache_path, error_code))
					success = texture_binary_deserialise(p_cache_path, *payload);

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

				if (!success)
				{
					delete payload;
					payload = nullptr;
				}

				mtx_lock(&p_mngr.jobQueueMtx);
				p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eTexture, .success = success});
				mtx_unlock(&p_mngr.jobQueueMtx);
			}
		}.detach();
	}

	auto _dispatch_material_load_job(EditorAssetManager &p_mngr, AssetID p_id, const std::filesystem::path &p_cache_path) -> void
	{
		const std::filesystem::path material_path{asset_registry_resolve(p_mngr.registry, p_id)};

		auto payload{new DecodedMaterialPayload{}};
		bool success{false};

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		TST_PERMA_ASSERT(metadata);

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

		mtx_lock(&p_mngr.jobQueueMtx);
		p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eMaterial, .success = success});
		mtx_unlock(&p_mngr.jobQueueMtx);
	}

	auto _dispatch_static_mesh_load_job(EditorAssetManager &p_mngr, AssetID p_id, const std::filesystem::path &p_cache_path) -> void
	{
		std::thread{
			[&p_mngr, p_id, p_cache_path]()
			{
				auto payload{new DecodedStaticMeshPayload{}};
				bool success{false};

				const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
				TST_PERMA_ASSERT(metadata);

				// If the static mesh is a sub asset of a prefab (it always is), it does not have an associated source file
				const bool is_virtual{metadata->parentId != c_invalidAssetId};
				TST_PERMA_ASSERT_MSG(is_virtual, "Static meshes have to be virtual, being a child asset of a prefab!");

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

				mtx_lock(&p_mngr.jobQueueMtx);
				p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eStaticMesh, .success = success});
				mtx_unlock(&p_mngr.jobQueueMtx);
			}
		}.detach();
	}

	auto _dispatch_prefab_load_job(EditorAssetManager &p_mngr, AssetID p_id, const std::filesystem::path &p_cache_path) -> void
	{
		std::thread{
			[&p_mngr, prefab_path = asset_registry_resolve(p_mngr.registry, p_id), p_id, p_cache_path]()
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

				mtx_lock(&p_mngr.jobQueueMtx);
				p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::ePrefab, .success = success});
				mtx_unlock(&p_mngr.jobQueueMtx);
			}
		}.detach();
	}

	auto _process_completed_texture_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		auto it{p_mngr.loadedTextures.find(p_job.assetId)};
		if (it == p_mngr.loadedTextures.end())
			return;

		auto asset{p_mngr.textureAssets.try_get(it->second)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedTexturePayload *>(p_job.payload)};

		// If the texture failed to load, we still create it, just with a new error payload.
		if (!p_job.success || !payload)
		{
			asset->state = EAssetState::eFailed; // Technically only for the editor
			payload      = &p_mngr.errorTexturePayload;
		}

		gpu::TextureDesc texture_desc{};
		texture_desc.extent      = {payload->extent.x, payload->extent.y, 1u};
		texture_desc.mipCount    = payload->mipLevels;
		texture_desc.layerCount  = 1u;
		texture_desc.type        = gpu::ETextureType::e2D;
		texture_desc.sampleCount = gpu::ESampleCount::e1;
		texture_desc.format      = payload->format;
		texture_desc.usage       = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferSrc | gpu::ETextureUsageFlagBits::eTransferDst;

		// Create the texture and heap slot into the pre-allocated handles
		gpu::texture_create_into(p_mngr.desc.gpuCtx, asset->texture, texture_desc);
		gpu::resource_descriptor_heap_write_texture(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, asset->shaderReadHeapSlot, asset->texture, false);

		constexpr gpu::BufferTextureCopyRegion copy_region{
			.bufferOffset = 0ull,
			.textureOffset = {0, 0, 0},
			.textureExtent = {0u, 0u, 0u},
			.textureSubresource = {.mipLevel = 0u, .baseLayer = 0u, .layerCount = 1u}
		};

		asset->state = EAssetState::eUploadingToGPU;
		gpu::upload_data_to_textures(p_mngr.desc.uploadCtx, asset->texture,
									 gpu::TextureUploadDesc{.data = payload->pixelData.data(), .size = payload->pixelData.size(), .uploadRegions = copy_region},
									 asset->stateTracker);
	}

	auto _process_completed_material_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		auto it{p_mngr.loadedMaterials.find(p_job.assetId)};
		if (it == p_mngr.loadedMaterials.end())
			return;

		auto asset{p_mngr.materialAssets.try_get(it->second)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedMaterialPayload *>(p_job.payload)};
		if (!p_job.success || !payload)
		{
			asset->state = EAssetState::eFailed;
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

			if (texture_id == 0)
				continue;

			const TextureAssetHandle texture_handle{texture_asset_load(p_mngr, texture_id)};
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
		rnd::material_mark_dirty(material_mngr, asset->material);
		asset->state = EAssetState::eReady;
	}

	auto _process_completed_static_mesh_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		auto it{p_mngr.loadedStaticMeshes.find(p_job.assetId)};
		if (it == p_mngr.loadedStaticMeshes.end())
			return;

		auto asset{p_mngr.staticMeshAssets.try_get(it->second)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedStaticMeshPayload *>(p_job.payload)};
		if (!p_job.success || !payload)
		{
			asset->state = EAssetState::eFailed;
			gpu::state_tracker_free(p_mngr.desc.uploadCtx, asset->stateTracker);
			asset->stateTracker = nullptr;
			return;
		}

		rnd::MeshManager *mesh_mngr{p_mngr.desc.meshMngr};

		asset->materialDeps.resize(payload->materialIds.size());

		for (uint32 i{0u}; i < payload->materialIds.size(); ++i)
		{
			const MaterialAssetHandle material_asset_handle{material_asset_load(p_mngr, payload->materialIds[i])};
			asset->materialDeps[i] = material_asset_handle;
		}

		math::Vector bounding_sphere{XMLoadFloat4(&payload->boundingSphere)};
		rnd::static_mesh_upload_data(mesh_mngr, asset->staticMesh, asset->stateTracker, payload->vertices, payload->meshlets, payload->meshletVertices,
									 payload->meshletTriangles, bounding_sphere);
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
				// Avoid deleting the default fallback texture's payload
				if (p_job.success && p_job.payload)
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

			TST_ASSERT_MSG(p_data->refCount == 0u, "You forgot to call texture_asset_release on one of your textures");

			gpu::resource_descriptor_heap_free_texture_slot(mngr->desc.gpuCtx, mngr->desc.resourceHeap, p_data->shaderReadHeapSlot);
			gpu::texture_destroy(mngr->desc.gpuCtx, p_data->texture);
		});

		p_out_mngr.materialAssets.setDestructorUserData(&p_out_mngr);
		p_out_mngr.materialAssets.setDestructorFn(+[](MaterialAsset *p_data, void *p_user_data) -> void
		{
			const auto mngr{static_cast<EditorAssetManager *>(p_user_data)};

			TST_ASSERT_MSG(p_data->refCount == 0u, "You forgot to call material_asset_release on one of your materials");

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

			TST_ASSERT_MSG(p_data->refCount == 0u, "You forgot to call static_mesh_asset_release on one of your static meshes");

			rnd::static_mesh_destroy(mngr->desc.meshMngr, p_data->staticMesh);

			// Release child material dependencies
			for (MaterialAssetHandle material: p_data->materialDeps)
			{
				if (material.valid())
					material_asset_release(*mngr, material);
			}
		});

		mtx_init(&p_out_mngr.jobQueueMtx, mtx_plain);
		mtx_init(&p_out_mngr.toastMtx, mtx_plain);
		cnd_init(&p_out_mngr.toastCnd);

		constexpr Array<uint32, 4u> c_error_texture_pixel_data{0xFFFF00FFu, 0xFFFF00FFu, 0x00000000u, 0x00000000u};

		Vector<uint8> pixel_data_bytes(c_error_texture_pixel_data.size_bytes());
		std::memcpy(pixel_data_bytes.data(), c_error_texture_pixel_data.data(), c_error_texture_pixel_data.size_bytes());

		p_out_mngr.errorTexturePayload = DecodedTexturePayload{.pixelData = pixel_data_bytes, .extent = {2u, 2u}, .mipLevels = 1u, .format = gpu::EFormat::eR8G8B8A8Srgb};
	}

	auto asset_mngr_destroy(EditorAssetManager &p_mngr) -> void
	{
		for (const auto &job: p_mngr.completedJobs)
			_destroy_job_payload(job);

		p_mngr.completedJobs.clear();

		for (const auto &pending: p_mngr.pendingDestroys)
			_destroy_pending_asset(p_mngr, pending);

		p_mngr.pendingDestroys.clear();

		p_mngr.staticMeshAssets.clear();
		p_mngr.materialAssets.clear();
		p_mngr.textureAssets.clear();
		p_mngr.loadedStaticMeshes.clear();
		p_mngr.loadedMaterials.clear();
		p_mngr.loadedTextures.clear();

		cnd_destroy(&p_mngr.toastCnd);
		mtx_destroy(&p_mngr.toastMtx);
		mtx_destroy(&p_mngr.jobQueueMtx);

		asset_registry_destroy(p_mngr.registry);
	}

	auto asset_mngr_update(EditorAssetManager &p_mngr) -> void
	{
		Vector<CompletedDiskJob> completed_jobs;

		mtx_lock(&p_mngr.jobQueueMtx);
		completed_jobs.swap(p_mngr.completedJobs);
		mtx_unlock(&p_mngr.jobQueueMtx);

		for (const auto &job: completed_jobs)
		{
			switch (job.type)
			{
				case EAssetType::eTexture:
				{
					_process_completed_texture_job(p_mngr, job);
					break;
				}
				case EAssetType::eMaterial:
				{
					_process_completed_material_job(p_mngr, job);
					break;
				}
				case EAssetType::eStaticMesh:
				{
					_process_completed_static_mesh_job(p_mngr, job);
					break;
				}
				default: break;
			}

			_destroy_job_payload(job);
		}

		// Remove all unused textures
		for (auto texture_it{p_mngr.loadedTextures.begin()}; texture_it != p_mngr.loadedTextures.end();)
		{
			const TextureAsset &asset{p_mngr.textureAssets[texture_it->second]};
			if (asset.refCount == 0u && asset.state != EAssetState::eLoading && asset.state != EAssetState::eUploadingToGPU)
			{
				p_mngr.pendingDestroys.emplace_back(PendingDestroy{p_mngr.frameCounter, static_cast<uint64>(texture_it->second), EAssetType::eTexture});
				texture_it = p_mngr.loadedTextures.erase(texture_it);
			}
			else
				++texture_it;
		}

		// Remove all unused materials
		for (auto material_it{p_mngr.loadedMaterials.begin()}; material_it != p_mngr.loadedMaterials.end();)
		{
			const MaterialAsset &asset{p_mngr.materialAssets[material_it->second]};
			if (asset.refCount == 0u && asset.state != EAssetState::eLoading && asset.state != EAssetState::eUploadingToGPU)
			{
				p_mngr.pendingDestroys.emplace_back(PendingDestroy{p_mngr.frameCounter, static_cast<uint64>(material_it->second), EAssetType::eMaterial});
				material_it = p_mngr.loadedMaterials.erase(material_it);
			}
			else
				++material_it;
		}

		// Remove all unused static meshes
		for (auto static_mesh_it{p_mngr.loadedStaticMeshes.begin()}; static_mesh_it != p_mngr.loadedStaticMeshes.end();)
		{
			const StaticMeshAsset &asset{p_mngr.staticMeshAssets[static_mesh_it->second]};
			if (asset.refCount == 0u && asset.state != EAssetState::eLoading && asset.state != EAssetState::eUploadingToGPU)
			{
				p_mngr.pendingDestroys.emplace_back(PendingDestroy{p_mngr.frameCounter, static_cast<uint64>(static_mesh_it->second), EAssetType::eStaticMesh});
				static_mesh_it = p_mngr.loadedStaticMeshes.erase(static_mesh_it);
			}
			else
				++static_mesh_it;
		}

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

		++p_mngr.frameCounter;
	}

	auto texture_asset_acquire(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void
	{
		TextureAsset &asset{p_mngr.textureAssets[p_handle]};
		++asset.refCount;
	}

	auto texture_asset_release(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void
	{
		TextureAsset *asset{p_mngr.textureAssets.try_get(p_handle)};
		if (!asset)
			return;

		TST_ASSERT_MSG(asset->refCount > 0u, "Ref count is 0");
		--asset->refCount;
	}

	auto texture_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> TextureAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		if (const auto it{p_mngr.loadedTextures.find(p_id)}; it != p_mngr.loadedTextures.end())
		{
			if (const auto asset{p_mngr.textureAssets.try_get(it->second)})
			{
				++asset->refCount;
				return it->second;
			}
		}

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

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

			asset->state        = EAssetState::eReady;
			asset->stateTracker = nullptr;
		});

		p_mngr.loadedTextures[p_id] = out_handle;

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

		const auto loaded_it{p_mngr.loadedTextures.find(p_id)};
		if (loaded_it == p_mngr.loadedTextures.end())
			return false;

		const TextureAssetHandle texture_handle{loaded_it->second};
		TextureAsset *           asset{p_mngr.textureAssets.try_get(texture_handle)};
		if (!asset || asset->state == EAssetState::eLoading) // You cannot "reimport" an asset that is still importing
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
		asset->state              = EAssetState::eLoading;

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, asset->stateTracker, [&p_mngr, texture_handle]() -> void
		{
			if (const auto texture{p_mngr.textureAssets.try_get(texture_handle)})
			{
				texture->state        = EAssetState::eReady;
				texture->stateTracker = nullptr;
			}
		});

		// Find all the materials referencing this texture and update them with the new gpu handles
		auto loaded_materials{p_mngr.loadedMaterials | std::views::values};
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

		const TextureImportSettings &import_settings{
			std::holds_alternative<TextureImportSettings>(metadata->importSettings) ? std::get<TextureImportSettings>(metadata->importSettings) : TextureImportSettings{}
		};

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_texture_load_job(p_mngr, p_id, import_settings, cache_path);

		return true;
	}

	auto material_asset_acquire(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void
	{
		MaterialAsset &asset{p_mngr.materialAssets[p_handle]};
		++asset.refCount;
	}

	auto material_asset_release(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void
	{
		MaterialAsset *asset{p_mngr.materialAssets.try_get(p_handle)};
		if (!asset)
			return;

		TST_ASSERT_MSG(asset->refCount > 0u, "Ref count is 0");
		--asset->refCount;
	}

	auto material_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		if (const auto it{p_mngr.loadedMaterials.find(p_id)}; it != p_mngr.loadedMaterials.end())
		{
			if (const auto asset{p_mngr.materialAssets.try_get(it->second)})
			{
				++asset->refCount;
				return it->second;
			}
		}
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

		p_mngr.loadedMaterials[p_id] = out_handle;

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

	auto static_mesh_asset_acquire(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void
	{
		StaticMeshAsset &asset{p_mngr.staticMeshAssets[p_handle]};
		++asset.refCount;
	}

	auto static_mesh_asset_release(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void
	{
		StaticMeshAsset *asset{p_mngr.staticMeshAssets.try_get(p_handle)};
		if (!asset)
			return;

		TST_ASSERT_MSG(asset->refCount > 0u, "Ref count is 0");
		--asset->refCount;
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

		return asset->state;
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

		if (const auto it{p_mngr.loadedStaticMeshes.find(p_id)}; it != p_mngr.loadedStaticMeshes.end())
		{
			if (const auto asset{p_mngr.staticMeshAssets.try_get(it->second)})
			{
				++asset->refCount;
				return it->second;
			}
		}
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

			asset->state        = EAssetState::eReady;
			asset->stateTracker = nullptr;
		});

		p_mngr.loadedStaticMeshes[p_id] = out_handle;

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};

		_dispatch_static_mesh_load_job(p_mngr, p_id, cache_path);

		return out_handle;
	}

	auto prefab_asset_acquire(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void
	{
		PrefabAsset &asset{p_mngr.prefabAssets[p_handle]};
		++asset.refCount;
	}

	auto prefab_asset_release(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void
	{
		PrefabAsset *asset{p_mngr.prefabAssets.try_get(p_handle)};
		if (!asset)
			return;

		TST_ASSERT_MSG(asset->refCount > 0u, "Ref count is 0");
		--asset->refCount;
	}

	auto prefab_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> PrefabAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		if (const auto it{p_mngr.loadedPrefabs.find(p_id)}; it != p_mngr.loadedPrefabs.end())
		{
			if (const auto asset{p_mngr.prefabAssets.try_get(it->second)})
			{
				++asset->refCount;
				return it->second;
			}
		}
		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::ePrefab, "Prefab asset's metadata is of a different type to prefab!");

		const PrefabAssetHandle out_handle{p_mngr.prefabAssets.emplace(PrefabAsset{.id = p_id, .refCount = 1u, .state = EAssetState::eLoading})};

		p_mngr.loadedPrefabs[p_id] = out_handle;

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_prefab_load_job(p_mngr, p_id, cache_path);

		return out_handle;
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
}
