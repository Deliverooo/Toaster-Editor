#include "toaster_editor/tste_layer.hpp"

#include <toast_gpu/api.hpp>
#include <toast_gpu/allocation.hpp>
#include <toast_gpu/upload.hpp>

#include <print>

#include <backends/imgui_impl_toaster.h>
#include <backends/imgui_impl_glfw.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <filesystem>
#include <GLFW/glfw3native.h>
#include <toast_gpu/frame.hpp>

#include <toast_kernel/events/event.hpp>
#include <toast_kernel/events/key_event.hpp>
#include <toast_kernel/events/window_event.hpp>
#include <toast_render/material.hpp>
#include <toast_render/mesh.hpp>
#include <toast_render/transform.hpp>

#include "toaster_editor/components.hpp"
#include "toaster_editor/environment.hpp"

#undef min
#undef max

namespace tste
{
	auto tste_init(Application &p_app, TSTELayer &p_layer) -> void
	{
		samplers_create(p_layer.samplers, p_app.gpuCtx, p_app.samplerHeap);

		p_layer.singleTimeCommandAllocator = gpu::cmd_allocator_create(p_app.gpuCtx, gpu::EQueueType::eGraphics);

		shader_library_create(p_layer.shaderLib, p_app.gpuCtx);
		environment_ctx_create(p_layer.environmentCtx, p_app.gpuCtx, p_app.uploadCtx, p_app.resourceHeap);

		material_table_mngr_create(p_layer.materialTableMngr, p_app.gpuCtx, p_app.allocCtx);

		scene_create(p_layer.scene, p_layer.environmentCtx, "Test_Scene");

		const math::UInt2 window_size{knl::window_get_size(p_app.window)};
		scene_renderer_create(p_layer.sceneRenderer, p_layer.scene, p_layer.shaderLib, p_layer.samplers, {.initialSize = window_size});

		asset_mngr_create(p_layer.assetMngr, EditorAssetManagerDesc{
							  .materialMngr = p_app.materialMngr,
							  .meshMngr = p_app.meshMngr,
							  .gpuCtx = p_app.gpuCtx,
							  .allocCtx = p_app.allocCtx,
							  .uploadCtx = p_app.uploadCtx,
							  .frameCtx = p_app.frameCtx,
							  .resourceHeap = p_app.resourceHeap,
							  .cacheDirectory = "C:/ToasterEngine/Test/cache"
						  }, "C:/ToasterEngine/Test/assets");

		#pragma region camera

		p_layer.editorCamera = EditorCamera{90.0f, knl::window_get_aspect_ratio(p_app.window), 0.1f, 1000.0f};

		constexpr gpu::BufferDesc camera_buffer_desc{
			.size = sizeof(CameraCB),
			.usage = gpu::EBufferUsageFlagBits::eUniformBuffer,
			.memoryType = gpu::EMemoryType::eHostVisibleCoherent
		};
		gpu::buffer_create_n(p_app.gpuCtx, camera_buffer_desc, p_layer.cameraUBOs);
		gpu::buffer_get_address_n(p_app.gpuCtx, p_layer.cameraUBOs, p_layer.cameraBDAs);

		#pragma endregion

		(void) ImGui::CreateContext();
		ImGui_ImplToaster_InitInfo imgui_toaster_init_info{
			.gpuCtx = p_app.gpuCtx,
			.uploadCtx = p_app.uploadCtx,
			.resourceHeap = p_app.resourceHeap,
			.samplerHeap = p_app.samplerHeap,
			.maxFramesInFlight = c_maxFramesInFlight
		};
		ImGui_ImplToaster_Init(imgui_toaster_init_info);
		ImGui_ImplGlfw_InitForVulkan(p_app.window.window, true);

		asset_registry_scan(p_layer.assetMngr.registry);

		AssetID             material_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "materials/Test_Material.tmat")};
		MaterialAssetHandle material_asset{material_asset_load(p_layer.assetMngr, material_id)};

		// AssetID            texture_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "textures/faces/0019.png")};
		// TextureAssetHandle texture_asset{texture_asset_load(p_layer.assetMngr, texture_id)};

		// material_asset_set_texture(p_layer.assetMngr, material_asset, texture_asset, rnd::EMaterialTextureType::eAlbedoMap);

		// texture_asset_release(p_layer.assetMngr, texture_asset);
		p_layer.defaultMaterial = material_asset;

		AssetID prefab_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "meshes/Orbo_Geo.gltf")};

		const auto sub_assets{prefab_asset_get_sub_assets(p_layer.assetMngr, prefab_id)};

		const AssetID         asset_id{(*sub_assets)[2u].id};
		StaticMeshAssetHandle static_mesh_handle{static_mesh_asset_load(p_layer.assetMngr, asset_id)};

		const StaticMeshAsset *static_mesh{static_mesh_asset_get(p_layer.assetMngr, static_mesh_handle)};

		// auto &scene_registry{p_layer.scene.registry};
		// p_layer.testEntity = scene_registry.create();
		//
		// auto &mtc{scene_registry.emplace<MaterialTableComponent>(p_layer.testEntity)};
		// material_table_create(p_layer.materialTableMngr, static_mesh->materialDeps.size(), mtc.materialTable);
		// material_table_set_materials(mtc.materialTable, p_layer.assetMngr, static_mesh->materialDeps);
		//
		// auto &smc{scene_registry.emplace<StaticMeshComponent>(p_layer.testEntity)};
		// smc.staticMesh = static_mesh_handle;
		//
		// auto &gpu_tc{scene_registry.emplace<GPUTransformComponent>(p_layer.testEntity)};
		// gpu_tc.transformId = rnd::transform_create(p_app.transformMngr);
		//
		// auto &tc{scene_registry.emplace<TransformComponent>(p_layer.testEntity)};
		// const std::filesystem::path mesh_path{R"(C:\Users\Oliver\Downloads\main_sponza\main_sponza\NewSponza_Main_glTF_003.gltf)"};
		// p_layer.testEntity = load_gltf_scene_entity(p_app, p_layer, mesh_path);
		// texture_asset_reimport(p_layer.assetMngr, texture_id);
	}

	auto tste_destroy(Application &p_app, TSTELayer &p_layer) -> void
	{
		material_asset_release(p_layer.assetMngr, p_layer.defaultMaterial);

		ImGui_ImplToaster_Shutdown();
		ImGui_ImplGlfw_Shutdown();
		ImGui::DestroyContext();

		gpu::buffer_destroy_n(p_app.gpuCtx, p_layer.cameraUBOs);

		asset_mngr_destroy(p_layer.assetMngr);

		scene_renderer_destroy(p_layer.sceneRenderer);
		scene_destroy(p_layer.scene);

		shader_library_destroy(p_layer.shaderLib, p_app.gpuCtx);

		material_table_mngr_destroy(p_layer.materialTableMngr);
		environment_ctx_destroy(p_layer.environmentCtx);

		gpu::cmd_allocator_destroy(p_app.gpuCtx, p_layer.singleTimeCommandAllocator);

		samplers_destroy(p_layer.samplers);
	}

	auto tste_on_update(Application &p_app, TSTELayer &p_layer, float32 p_dt) -> void
	{
		knl::InputContext *input_ctx{&p_app.window.cbData.inputCtx};

		if (knl::input_is_key_down(input_ctx, knl::EKeyCode::eLeftAlt) && knl::input_is_key_pressed(input_ctx, knl::EKeyCode::eE))
			p_app.isRunning = false;

		if (knl::input_is_mouse_button_pressed(input_ctx, knl::EMouseButton::eRight))
			knl::input_set_cursor_mode(input_ctx, knl::ECursorMode::eDisabled);
		if (knl::input_is_mouse_button_released(input_ctx, knl::EMouseButton::eRight))
			knl::input_set_cursor_mode(input_ctx, knl::ECursorMode::eNormal);

		if (knl::input_is_mouse_button_down(input_ctx, knl::EMouseButton::eRight))
		{
			p_layer.editorCamera.onUpdate(input_ctx, 0.1f, p_dt);
		}
	}

	auto tste_on_render(Application &p_app, TSTELayer &p_layer, gpu::CommandListHandle p_cmd) -> void
	{
		asset_mngr_update(p_layer.assetMngr);

		#pragma region ImGui

		ImGui_ImplToaster_NewFrame();
		ImGui_ImplGlfw_NewFrame();
		ImGui::NewFrame();

		{
		}

		ImGui::Render();

		#pragma endregion

		const uint32             frame_index{p_app.frameIndex};
		const gpu::TextureHandle swapchain_target{p_app.window.currentTexture};

		#pragma region camera buffers

		math::Matrix camera_view{p_layer.editorCamera.getViewMatrix()};
		math::Matrix camera_proj{p_layer.editorCamera.getProjectionMatrix()};
		math::Matrix camera_inverse_proj{XMMatrixInverse(nullptr, camera_proj)};
		math::Vector camera_position{p_layer.editorCamera.getPosition()};

		CameraCB camera_cb{};
		XMStoreFloat4x4(&camera_cb.view, camera_view);
		XMStoreFloat4x4(&camera_cb.proj, camera_proj);
		XMStoreFloat4x4(&camera_cb.invProj, camera_inverse_proj);
		XMStoreFloat4(&camera_cb.position, camera_position);

		const auto planes{p_layer.editorCamera.getFrustumPlanes()};
		for (uint32 i{0u}; i < 6u; ++i)
			XMStoreFloat4(&camera_cb.frustumPlanes[i], planes[i]);

		gpu::buffer_write_data(p_app.gpuCtx, p_layer.cameraUBOs[frame_index], &camera_cb, sizeof(CameraCB));

		#pragma endregion

		uint32 active_point_light_count{0u};
		{
			auto mapped{static_cast<PointLight *>(p_layer.scene.lightEnvironment.pointLightMappedDatas[frame_index])};

			const auto view{p_layer.scene.registry.view<PointLightComponent, TransformComponent>()};
			view.each([mapped, &active_point_light_count](PointLightComponent &p_plc, const TransformComponent &p_tc) -> void
			{
				PointLight &point_light_data{mapped[active_point_light_count]};

				point_light_data.position = p_tc.translation;
				point_light_data.colour   = p_plc.colour;

				++active_point_light_count;
			});
		}
		{
			const auto view{p_layer.scene.registry.view<TransformComponent, GPUTransformComponent>()};
			view.each([&p_app, frame_index](TransformComponent &p_tc, const GPUTransformComponent &p_gpu_tc) -> void
			{
				if (p_tc.framesDirty > 0u)
				{
					--p_tc.framesDirty;
					rnd::transform_update(p_app.transformMngr, frame_index, p_gpu_tc.transformId, p_tc.getTransform());
				}
			});
		}

		const uintptr camera_buffer_address{p_layer.cameraBDAs[frame_index]};
		const uintptr transform_buffer_address{rnd::transform_mngr_get_transform_buffer_address(p_app.transformMngr, frame_index)};
		const uintptr material_buffer_address{rnd::material_mngr_get_material_buffer_address(p_app.materialMngr, frame_index)};
		const uintptr mesh_metadata_buffer_address{rnd::mesh_mngr_get_mesh_metadata_buffer_address(p_app.meshMngr)};
		const uintptr material_table_buffer_address{material_table_mngr_get_material_table_buffer_address(p_layer.materialTableMngr)};

		Environment &environment{p_layer.environmentCtx.environments[p_layer.environmentCtx.defaultEnvironment]};

		scene_renderer_setup_render_state(p_layer.sceneRenderer, p_cmd);

		scene_renderer_execute_skybox_pass(p_layer.sceneRenderer, SkyboxPassExecutionInfo{
											   .targetColourAttachment = swapchain_target,
											   .cameraBufferAddress = camera_buffer_address,
											   .frameIndex = frame_index,
											   .cmd = p_cmd
										   });

		uint32 active_object_count{0u};
		scene_renderer_execute_object_culling_pre_pass(p_layer.sceneRenderer, ObjectCullingPrePassExecutionInfo{
														   .cameraBufferAddress = camera_buffer_address,
														   .transformBufferAddress = transform_buffer_address,
														   .meshMetadataBufferAddress = mesh_metadata_buffer_address,
														   .assetMngr = &p_layer.assetMngr,
														   .frameIndex = frame_index,
														   .cmd = p_cmd
													   }, active_object_count);

		scene_renderer_execute_depth_pre_pass(p_layer.sceneRenderer, DepthPrePassExecutionInfo{
												  .cameraBufferAddress = camera_buffer_address,
												  .transformBufferAddress = transform_buffer_address,
												  .materialBufferAddress = material_buffer_address,
												  .meshMetadataBufferAddress = mesh_metadata_buffer_address,
												  .materialTableBufferAddress = material_table_buffer_address,
												  .frameIndex = frame_index,
												  .cmd = p_cmd,
												  .activeObjectCount = active_object_count
											  });

		const uintptr point_light_buffer_address{p_layer.scene.lightEnvironment.pointLightBDAs[frame_index]};
		const uint32  diffuse_irradiance_map_heap_slot{environment.shaderReadHeapSlots[EEnvironmentMapType::eDiffuseIrradiance]};

		scene_renderer_execute_opaque_geometry_pass(p_layer.sceneRenderer, GeometryPassExecutionInfo{
														.cameraBufferAddress = camera_buffer_address,
														.transformBufferAddress = transform_buffer_address,
														.materialBufferAddress = material_buffer_address,
														.meshMetadataBufferAddress = mesh_metadata_buffer_address,
														.materialTableBufferAddress = material_table_buffer_address,
														.pointLightBufferAddress = point_light_buffer_address,
														.frameIndex = frame_index,
														.cmd = p_cmd,
														.activeObjectCount = active_object_count,
														.activePointLightCount = active_point_light_count
													});

		scene_renderer_execute_transparent_geometry_pass(p_layer.sceneRenderer, TransparentGeometryPassExecutionInfo{
															 .cameraBufferAddress = camera_buffer_address,
															 .transformBufferAddress = transform_buffer_address,
															 .materialBufferAddress = material_buffer_address,
															 .meshMetadataBufferAddress = mesh_metadata_buffer_address,
															 .materialTableBufferAddress = material_table_buffer_address,
															 .pointLightBufferAddress = point_light_buffer_address,
															 .frameIndex = frame_index,
															 .cmd = p_cmd,
															 .activeObjectCount = active_object_count,
															 .activePointLightCount = active_point_light_count
														 });

		scene_renderer_execute_OIT_resolve_pass(p_layer.sceneRenderer, OITResolvePassExecutionInfo{.frameIndex = frame_index, .cmd = p_cmd});

		scene_renderer_execute_composite_pass(p_layer.sceneRenderer, CompositePassExecutionInfo{
												  .targetColourAttachment = swapchain_target,
												  .frameIndex = frame_index,
												  .cmd = p_cmd
											  });

		{
			const gpu::RenderingInfo rendering_info{
				.renderArea = knl::window_get_size(p_app.window),
				.colourAttachments = {
					gpu::RenderingAttachmentInfo{
						.clearValue = gpu::ClearColourValue{1.0f, 0.0f, 1.0f, 1.0f},
						.renderTarget = swapchain_target,
						.resolveTarget = nullptr,
						.usageOp = gpu::EAttachmentUsageOP::eLoadStore,
						.resolveMode = gpu::EAttachmentResolveMode::eNone
					}
				}
			};

			gpu::cmd_begin_rendering(p_app.gpuCtx, p_cmd, rendering_info);

			ImGui_ImplToaster_RenderDrawData(ImGui::GetDrawData(), p_cmd);

			gpu::cmd_end_rendering(p_app.gpuCtx, p_cmd);
		}
	}

	auto tste_on_event(Application &p_app, TSTELayer &p_layer, knl::Event &p_event) -> void
	{
		knl::EventDispatcher ed{p_event};

		// This has to happen here, so it gets called outside of the frame loop because the swapchain will experience issues
		ed.dispatch<knl::KeyPressEvent>([&p_app](knl::KeyPressEvent &p_e) -> bool
		{
			if (p_e.getKeyCode() == knl::EKeyCode::eF11)
			{
				knl::Window &window{p_app.window};

				if (knl::window_is_fullscreen(window))
				{
					knl::window_set_windowed(window);
					knl::window_maximise(window);
				}
				else
					knl::window_set_fullscreen(window);
			}

			return false;
		});

		ed.dispatch<knl::WindowResizeEvent>([&p_layer](knl::WindowResizeEvent &p_e)-> bool
		{
			const math::UInt2 size{p_e.getSize()};
			if (size.x > 0u && size.y > 0u)
			{
				scene_renderer_on_resize(p_layer.sceneRenderer, size);
				p_layer.editorCamera.onResize(p_e.getAspectRatio());
			}

			return true;
		});

		ed.dispatch<knl::WindowFileDropEvent>([&p_layer](knl::WindowFileDropEvent &p_e)-> bool
		{
			const Vector<String> &paths{p_e.getFilepaths()};

			return true;
		});
	}
}
