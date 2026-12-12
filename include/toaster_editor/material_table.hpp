#pragma once

#include "tste_common.hpp"
#include <toast_gpu/allocation.hpp>
#include <toast_render/material.hpp>

#include "material_table.hpp"

namespace tste
{
	struct EditorAssetManager;

	struct MaterialTable
	{
		gpu::VirtualAllocationHandle allocation{nullptr};
		uint32 *                     mapped{nullptr};
		uint32                       allocationOffset{0u};
	};

	constexpr uint64 c_materialTableBufferSize{1024u * 10u * sizeof(uint32)};

	struct MaterialTableManager
	{
		TST_DEPENDS(gpu::GPUContext*, gpuCtx);
		TST_DEPENDS(gpu::AllocationContext*, allocCtx);
		TST_DEPENDS(rnd::MaterialManager*, materialMngr);

		gpu::VirtualBlockHandle materialTableBlock{nullptr};
		gpu::BufferHandle       materialTableBuffer{nullptr};
		gpu::DeviceAddress      materialTableBufferAddress{gpu::nullGpuPtr};
		void *                  materialTableMappedData{nullptr};
	};

	auto material_table_mngr_create(MaterialTableManager &p_out_mngr, gpu::GPUContext *p_gpu_ctx, gpu::AllocationContext *p_alloc_ctx,
									rnd::MaterialManager *p_material_mngr) -> void;
	auto material_table_mngr_destroy(MaterialTableManager &p_mngr) -> void;
	auto material_table_mngr_get_material_table_buffer_address(MaterialTableManager &p_mngr) -> gpu::DeviceAddress;

	auto material_table_create(MaterialTableManager &p_mngr, uint32 p_material_count, MaterialTable &p_out_material_table) -> void;
	auto material_table_destroy(MaterialTableManager &p_mngr, MaterialTable &p_material_table) -> void;

	auto material_table_set_materials(MaterialTableManager &p_mngr, MaterialTable &p_material_table, InitialiserList<const rnd::MaterialHandle> p_materials) -> void;
}
