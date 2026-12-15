#include "toaster_editor/tste_layer.hpp"

#include <toast_gpu/api.hpp>
#include <toast_gpu/allocation.hpp>
#include <toast_gpu/upload.hpp>

#include <backends/imgui_impl_toaster.h>
#include <backends/imgui_impl_glfw.h>

#include "toaster_editor/ui/ui_core.hpp"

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

#undef min
#undef max

namespace tste
{
	auto prefab_instantiation_system_update(Application &p_app, TSTELayer &p_layer) -> void
	{
		Scene &scene{p_layer.scene};

		auto view{scene.registry.view<PrefabInstanceComponent, TransformComponent>()};
		for (auto [root_entity, pic, root_tc]: view.each())
		{
			if (pic.isInstantiated)
				continue;

			const PrefabAsset *prefab{prefab_asset_get(p_layer.assetMngr, pic.prefab)};
			if (!prefab || prefab->state != EAssetState::eReady)
				continue;

			Vector<entt::entity> spawned(prefab->nodes.size(), entt::null);

			for (uint32 i{0u}; i < prefab->nodes.size(); ++i)
			{
				const PrefabNode & node{prefab->nodes[i]};
				const entt::entity child{entity_create(scene)};
				spawned[i] = child;

				auto &tc{entity_add_component<TransformComponent>(scene, child)};
				tc.translation = node.translation;
				tc.orientation = node.orientation;
				tc.scale       = node.scale;

				const entt::entity parent{(node.parentIndex == UINT32_MAX) ? root_entity : spawned[node.parentIndex]};
				entity_attach_child(scene, parent, child);

				if (node.flags & EPrefabNodeFlagBits::eHasMesh && node.meshId != c_invalidAssetId)
				{
					auto &smc{entity_add_component<StaticMeshComponent>(scene, child)};
					smc.staticMesh = static_mesh_asset_load(p_layer.assetMngr, node.meshId);

					entity_add_component<GPUTransformComponent>(scene, child, rnd::transform_create(p_app.transformMngr, tc.getTransform()));
				}

				if (node.flags & EPrefabNodeFlagBits::eHasPointLight)
				{
					auto &plc{entity_add_component<PointLightComponent>(scene, child)};
					plc.colour = node.pointLightColour;
				}
			}

			pic.isInstantiated = true;
		}
	}

	auto tste_init(Application &p_app, TSTELayer &p_layer) -> void
	{
		constexpr gpu::TextureDesc colour_render_target_desc{
			.extent = {1280u, 720u, 1u},
			.mipCount = 1u,
			.layerCount = 1u,
			.type = gpu::ETextureType::e2D,
			.sampleCount = gpu::ESampleCount::e1,
			.format = gpu::EFormat::eR8G8B8A8Srgb,
			.usage = gpu::ETextureUsageFlagBits::eColourAttachment | gpu::ETextureUsageFlagBits::eSampled
		};

		p_layer.colourRenderTarget         = gpu::texture_create(p_app.gpuCtx, colour_render_target_desc);
		p_layer.colourRenderTargetHeapSlot = gpu::resource_descriptor_heap_alloc_texture_slot(p_app.gpuCtx, p_app.resourceHeap);
		gpu::resource_descriptor_heap_write_texture(p_app.gpuCtx, p_app.resourceHeap, p_layer.colourRenderTargetHeapSlot, p_layer.colourRenderTarget, false);

		samplers_create(p_layer.samplers, p_app.gpuCtx, p_app.samplerHeap);

		p_layer.singleTimeCommandAllocator = gpu::cmd_allocator_get_or_create(p_app.gpuCtx, gpu::EQueueType::eGraphics);

		shader_library_create(p_layer.shaderLib, p_app.gpuCtx);

		material_table_mngr_create(p_layer.materialTableMngr, p_app.gpuCtx, p_app.allocCtx, p_app.materialMngr);

		asset_mngr_create(p_layer.assetMngr, EditorAssetManagerDesc{
							  .samplers = &p_layer.samplers,
							  .shaderLib = &p_layer.shaderLib,
							  .materialTblMngr = &p_layer.materialTableMngr,
							  .materialMngr = p_app.materialMngr,
							  .meshMngr = p_app.meshMngr,
							  .gpuCtx = p_app.gpuCtx,
							  .allocCtx = p_app.allocCtx,
							  .uploadCtx = p_app.uploadCtx,
							  .frameCtx = p_app.frameCtx,
							  .resourceHeap = p_app.resourceHeap,
							  .samplerHeap = p_app.samplerHeap,
							  .cacheDirectory = "C:/dev/Toaster-Editor/test_project/cache"
						  }, "C:/dev/Toaster-Editor/test_project/assets");

		scene_create(p_layer.scene, p_layer.assetMngr, p_app.transformMngr, "Test_Scene");

		scene_renderer_create(p_layer.sceneRenderer, p_app.frameCtx, p_layer.scene, p_layer.shaderLib, p_layer.samplers, {.initialSize = {1280u, 720u}});
		#pragma region camera

		p_layer.editorCamera = EditorCamera{90.0f, 1280.0f / 720.0f, 0.1f, 1000.0f};

		constexpr gpu::BufferDesc camera_buffer_desc{
			.size = sizeof(CameraCB),
			.usage = gpu::EBufferUsageFlagBits::eUniformBuffer,
			.memoryType = gpu::EMemoryType::eHostVisibleCoherent
		};
		gpu::buffer_create_n(p_app.gpuCtx, camera_buffer_desc, p_layer.cameraUBOs);
		gpu::buffer_get_address_n(p_app.gpuCtx, p_layer.cameraUBOs, p_layer.cameraBDAs);

		#pragma endregion

		asset_registry_scan(p_layer.assetMngr.registry);

		AssetID environment_asset_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "meshes/main_sponza/main_sponza/textures/kloppenheim_05_4k.hdr")};
		// AssetID                environment_asset_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "environments/overcast_soil_puresky_2k.hdr")};
		EnvironmentAssetHandle environment_asset{environment_asset_load(p_layer.assetMngr, environment_asset_id)};
		scene_set_environment(p_layer.scene, environment_asset);
		environment_asset_release(p_layer.assetMngr, environment_asset);

		AssetID texture_asset_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "textures/olive_delights.jpg")};
		p_layer.testTexture = texture_asset_load(p_layer.assetMngr, texture_asset_id);

		// AssetID prefab_asset_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "meshes/Orbo_Geo.gltf")};
		AssetID prefab_asset_id{asset_registry_get_from_path(p_layer.assetMngr.registry, "meshes/main_sponza/main_sponza/NewSponza_Main_glTF_003.gltf")};
		p_layer.testPrefab = prefab_asset_load(p_layer.assetMngr, prefab_asset_id);

		p_layer.testEntity                                                                      = entity_create(p_layer.scene);
		entity_add_component<PrefabInstanceComponent>(p_layer.scene, p_layer.testEntity).prefab = p_layer.testPrefab;
		entity_add_component<TransformComponent>(p_layer.scene, p_layer.testEntity);
	}

	auto tste_destroy(Application &p_app, TSTELayer &p_layer) -> void
	{
		entity_destroy(p_layer.scene, p_layer.testEntity);
		texture_asset_release(p_layer.assetMngr, p_layer.testTexture);

		material_asset_release(p_layer.assetMngr, p_layer.defaultMaterial);

		gpu::buffer_destroy_n(p_app.gpuCtx, p_layer.cameraUBOs);

		scene_renderer_destroy(p_layer.sceneRenderer);
		scene_destroy(p_layer.scene);

		asset_mngr_destroy(p_layer.assetMngr);

		material_table_mngr_destroy(p_layer.materialTableMngr);

		shader_library_destroy(p_layer.shaderLib, p_app.gpuCtx);

		gpu::cmd_allocator_destroy(p_app.gpuCtx, p_layer.singleTimeCommandAllocator);

		samplers_destroy(p_layer.samplers);

		gpu::texture_destroy(p_app.gpuCtx, p_layer.colourRenderTarget);
		gpu::resource_descriptor_heap_free_texture_slot(p_app.gpuCtx, p_app.resourceHeap, p_layer.colourRenderTargetHeapSlot);
	}

	auto tste_on_update(Application &p_app, TSTELayer &p_layer, float32 p_dt) -> void
	{
		knl::InputContext *input_ctx{&p_app.window.cbData.inputCtx};

		if (knl::input_is_key_down(input_ctx, knl::EKeyCode::eLeftAlt) && knl::input_is_key_pressed(input_ctx, knl::EKeyCode::eE))
			p_app.isRunning = false;

		// TST_LOG_INFO("Hovered: {} | Focused: {}", p_layer.viewportHovered, p_layer.viewportFocused);

		// if (p_layer.viewportHovered && p_layer.viewportFocused)
		{
			if (knl::input_is_mouse_button_pressed(input_ctx, knl::EMouseButton::eRight))
			{
				knl::input_set_cursor_mode(input_ctx, knl::ECursorMode::eDisabled);
				ig::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
			}
			if (knl::input_is_mouse_button_released(input_ctx, knl::EMouseButton::eRight))
			{
				knl::input_set_cursor_mode(input_ctx, knl::ECursorMode::eNormal);
				ig::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
			}

			if (knl::input_is_mouse_button_down(input_ctx, knl::EMouseButton::eRight))
			{
				p_layer.editorCamera.onUpdate(input_ctx, 0.1f, p_dt);
			}
		}

		prefab_instantiation_system_update(p_app, p_layer);
	}

	auto tste_on_render(Application &p_app, TSTELayer &p_layer, gpu::CommandListHandle p_cmd) -> void
	{
		asset_mngr_update(p_layer.assetMngr);

		if (p_layer.needResize)
		{
			p_layer.needResize = false;

			scene_renderer_on_resize(p_layer.sceneRenderer, p_layer.viewportSize);
			gpu::defer_texture_deletion_n(p_app.frameCtx, p_layer.colourRenderTarget);
			const gpu::TextureDesc colour_render_target_desc{
				.extent = {p_layer.viewportSize.x, p_layer.viewportSize.y, 1u},
				.mipCount = 1u,
				.layerCount = 1u,
				.type = gpu::ETextureType::e2D,
				.sampleCount = gpu::ESampleCount::e1,
				.format = gpu::EFormat::eR8G8B8A8Srgb,
				.usage = gpu::ETextureUsageFlagBits::eColourAttachment | gpu::ETextureUsageFlagBits::eSampled
			};
			p_layer.colourRenderTarget = gpu::texture_create(p_app.gpuCtx, colour_render_target_desc);

			gpu::defer_texture_heap_slot_freeing_n(p_app.frameCtx, p_app.resourceHeap, p_layer.colourRenderTargetHeapSlot);
			p_layer.colourRenderTargetHeapSlot = gpu::resource_descriptor_heap_alloc_texture_slot(p_app.gpuCtx, p_app.resourceHeap);
			gpu::resource_descriptor_heap_write_texture(p_app.gpuCtx, p_app.resourceHeap, p_layer.colourRenderTargetHeapSlot, p_layer.colourRenderTarget, false);
		}

		const uint32 frame_index{p_app.frameIndex};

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

		{
			const auto view{p_layer.scene.registry.view<HierarchyComponent, TransformComponent>()};
			view.each([](const HierarchyComponent &p_hc, TransformComponent &p_tc) -> void
			{
				if (p_tc.framesDirty > 0u)
				{
				}
			});
		}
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
			view.each([&p_app, &p_layer, frame_index](entt::entity p_entity, TransformComponent &p_tc, const GPUTransformComponent &p_gpu_tc) -> void
			{
				if (p_tc.framesDirty > 0u)
				{
					--p_tc.framesDirty;
					rnd::transform_update(p_app.transformMngr, frame_index, p_gpu_tc.transformId, entity_get_world_transform(p_layer.scene, p_entity));
				}
			});
		}

		const uintptr camera_buffer_address{p_layer.cameraBDAs[frame_index]};
		const uintptr transform_buffer_address{rnd::transform_mngr_get_transform_buffer_address(p_app.transformMngr, frame_index)};
		const uintptr material_buffer_address{rnd::material_mngr_get_material_buffer_address(p_app.materialMngr, frame_index)};
		const uintptr mesh_metadata_buffer_address{rnd::mesh_mngr_get_mesh_metadata_buffer_address(p_app.meshMngr)};
		const uintptr material_table_buffer_address{material_table_mngr_get_material_table_buffer_address(p_layer.materialTableMngr)};

		scene_renderer_setup_render_state(p_layer.sceneRenderer, p_cmd);

		scene_renderer_execute_skybox_pass(p_layer.sceneRenderer, SkyboxPassExecutionInfo{
											   .targetColourAttachment = p_layer.colourRenderTarget,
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
												  .targetColourAttachment = p_layer.colourRenderTarget,
												  .frameIndex = frame_index,
												  .cmd = p_cmd
											  });
	}

	auto tste_on_ui_render(Application &p_app, TSTELayer &p_layer, gpu::CommandListHandle p_cmd) -> void
	{
		ImGui_ImplToaster_NewFrame();
		ImGui_ImplGlfw_NewFrame();
		ig::NewFrame();

		const ImGuiViewport *viewport{ig::GetMainViewport()};
		ig::SetNextWindowPos(viewport->WorkPos);
		ig::SetNextWindowSize(viewport->WorkSize);
		ig::SetNextWindowViewport(viewport->ID);
		ig::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ig::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

		constexpr ImGuiWindowFlags window_flags{
			ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus
		};

		ig::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});

		static bool dockspace_open{true};
		ig::Begin("DockSpace", &dockspace_open, window_flags);
		ig::PopStyleVar();

		ig::PopStyleVar(2);

		ImGuiIO &io{ig::GetIO()};

		ImGuiID                      dockspace_id{ig::GetID("Tste_Dockspace")};
		constexpr ImGuiDockNodeFlags dockspace_flags{ImGuiDockNodeFlags_None};
		ig::DockSpace(dockspace_id, ImVec2{0.0f, 0.0f}, dockspace_flags);

		if (ig::BeginMenuBar())
		{
			if (ig::BeginMenu("File"))
			{
				if (ig::MenuItem("Exit"))
					p_app.isRunning = false;

				ig::EndMenu();
			}
			ig::EndMenuBar();
		}

		ig::Begin("Settings");

		// ig::Text("FPS: %d", p_app.fps);

		ig::End(); // Settings

		constexpr ImGuiWindowFlags viewport_flags{ImGuiWindowFlags_NoScrollbar};
		ig::Begin("Viewport", nullptr, viewport_flags);

		p_layer.viewportHovered = ig::IsWindowHovered();
		p_layer.viewportFocused = ig::IsWindowFocused();

		const ImVec2      im_viewport_size{ig::GetWindowSize()};
		const math::UInt2 viewport_size{static_cast<uint32>(im_viewport_size.x), static_cast<uint32>(im_viewport_size.y)};

		const bool valid_viewport_size{viewport_size.x > 0u && viewport_size.y > 0u};
		const bool viewport_size_changed{p_layer.viewportSize.x != viewport_size.x || p_layer.viewportSize.y != viewport_size.y};

		if (valid_viewport_size && viewport_size_changed)
		{
			p_layer.needResize = true;
			p_layer.editorCamera.onResize(im_viewport_size.x / im_viewport_size.y);
		}

		p_layer.viewportSize = viewport_size;

		if (valid_viewport_size)
			ig::Image(ImGui_ImplToaster_MakeTextureID(p_layer.colourRenderTargetHeapSlot, p_layer.samplers.heapSlots[ESamplerType::eTextureSamplerLinear]),
					  im_viewport_size);

		ig::End(); // Viewport

		ig::Begin("Test");

		const TextureAsset *texture_asset{texture_asset_get(p_layer.assetMngr, p_layer.testTexture)};
		if (texture_asset)
		{
			ImTextureID texture_id{ImGui_ImplToaster_MakeTextureID(texture_asset->shaderReadHeapSlot, p_layer.samplers.heapSlots[ESamplerType::eTextureSamplerNearest])};
			ig::Image(texture_id, {100u, 100u});
		}
		ig::End(); // Test

		ig::End(); // Dockspace

		ig::Render();

		// Render the ImGui draw data for the main viewport to the swapchain
		const gpu::TextureHandle swapchain_target{p_app.window.currentTexture};

		const gpu::RenderingInfo rendering_info{
			.renderArea = knl::window_get_rendering_area_size(p_app.window),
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
		ImGui_ImplToaster_RenderDrawData(ig::GetDrawData(), p_cmd);
		gpu::cmd_end_rendering(p_app.gpuCtx, p_cmd);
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

		ed.dispatch<knl::WindowFileDropEvent>([&p_layer](knl::WindowFileDropEvent &p_e)-> bool
		{
			const Vector<String> &paths{p_e.getFilepaths()};

			// TODO: Drag and drop

			return true;
		});
	}
}
