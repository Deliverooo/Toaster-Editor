#include "toaster_editor/material_table.hpp"

#include <toast_gpu/api.hpp>
#include <toast_gpu/allocation.hpp>

#include "toaster_editor/asset/editor_asset_manager.hpp"

namespace tste
{
	auto material_table_mngr_create(MaterialTableManager &p_out_mngr, gpu::GPUContext *p_gpu_ctx, gpu::AllocationContext *p_alloc_ctx) -> void
	{
		p_out_mngr.gpuCtx   = p_gpu_ctx;
		p_out_mngr.allocCtx = p_alloc_ctx;

		constexpr gpu::BufferDesc c_material_table_buffer_desc{
			.size = c_materialTableBufferSize,
			.usage = gpu::EBufferUsageFlagBits::eStorageBuffer,
			.memoryType = gpu::EMemoryType::eHostVisibleCoherent
		};

		p_out_mngr.materialTableBuffer        = gpu::buffer_create(p_gpu_ctx, c_material_table_buffer_desc);
		p_out_mngr.materialTableBufferAddress = gpu::buffer_get_address(p_gpu_ctx, p_out_mngr.materialTableBuffer);
		p_out_mngr.materialTableMappedData    = gpu::buffer_get_mapped_data(p_gpu_ctx, p_out_mngr.materialTableBuffer);
		p_out_mngr.materialTableBlock         = gpu::virtual_block_create(p_alloc_ctx, c_materialTableBufferSize);
	}

	auto material_table_mngr_destroy(MaterialTableManager &p_mngr) -> void
	{
		gpu::virtual_block_destroy(p_mngr.allocCtx, p_mngr.materialTableBlock);
		gpu::buffer_destroy(p_mngr.gpuCtx, p_mngr.materialTableBuffer);
	}

	auto material_table_mngr_get_material_table_buffer_address(MaterialTableManager &p_mngr) -> gpu::DeviceAddress
	{
		return p_mngr.materialTableBufferAddress;
	}

	auto material_table_create(MaterialTableManager &p_mngr, uint32 p_material_count, MaterialTable &p_out_material_table) -> void
	{
		p_out_material_table.allocation = gpu::virtual_block_allocate(p_mngr.allocCtx, p_mngr.materialTableBlock, p_material_count * sizeof(uint32), alignof(uint32));
		p_out_material_table.allocationOffset = gpu::virtual_allocation_get_offset(p_mngr.allocCtx, p_out_material_table.allocation);
		p_out_material_table.mapped = static_cast<uint32 *>(reinterpret_cast<void *>(
			reinterpret_cast<uintptr>(p_mngr.materialTableMappedData) + static_cast<uintptr>(p_out_material_table.allocationOffset)));
	}

	auto material_table_destroy(MaterialTableManager &p_mngr, MaterialTable &p_material_table) -> void
	{
		gpu::virtual_block_free(p_mngr.allocCtx, p_material_table.allocation);
		p_material_table.materials.clear();
	}

	auto material_table_set_materials(MaterialTable &                            p_material_table, const EditorAssetManager &p_asset_mngr,
									  InitialiserList<const MaterialAssetHandle> p_materials) -> void
	{
		p_material_table.materials.assign_range(p_materials);

		for (uint32 i{0u}; i < p_materials.size(); ++i)
		{
			const MaterialAsset &asset{p_asset_mngr.materialAssets[p_materials[i]]};
			p_material_table.mapped[i] = asset.material.getId();
		}
	}
}
