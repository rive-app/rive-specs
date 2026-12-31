-- Declares the `evi` StaticLib (new cross-platform windowing layer).
-- Callers must have loaded runtime/premake5.lua,
-- renderer/premake5_pls_renderer.lua and decoders/premake5.lua (for
-- libpng, which the screenshot encoder needs) first. Safe to dofile from
-- other packages; all paths resolve relative to this script.

local evi = path.getdirectory(_SCRIPT)
local rive = evi .. '/../runtime'

local dependency = require('dependency')
local dx12_headers
if os.host() == 'windows' then
    dx12_headers = dependency.github('microsoft/DirectX-Headers', 'v1.615.0')
end

project('evi')
do
    kind('StaticLib')
    includedirs({
        rive .. '/renderer/include',
        rive .. '/include',
        evi .. '/include',
        libpng,
        zlib,
        '%{cfg.targetdir}/include/libpng',
    })

    -- Core sources (shared across all platforms).
    files({
        evi .. '/src/resource.cpp',
        evi .. '/src/frame.cpp',
        evi .. '/src/deferred_presenter.cpp',
        evi .. '/src/graphics_context_factory.cpp',
        evi .. '/src/screenshot.cpp',
        evi .. '/src/system_fonts.cpp',
        evi .. '/src/clipboard.cpp',
        evi .. '/src/appearance.cpp',
        evi .. '/src/attention.cpp',
        evi .. '/src/cursor.cpp',
        evi .. '/src/on_screen_keyboard.cpp',
        evi .. '/src/safe_area.cpp',
        evi .. '/src/main_thread.cpp',
    })

    -- macOS
    filter({ 'system:macosx' })
    do
        defines({ 'EVI_PLATFORM_MACOS', 'EVI_BACKEND_METAL' })
        files({
            evi .. '/src/platform/macos/**.mm',
            evi .. '/src/backend/metal/**.mm',
        })
    end

    -- iOS — only the backend (Metal) and the fonts go in the static lib; main_ios.mm
    -- lives in the XcodeGen-generated project so xcodebuild compiles it
    -- with the right UIKit/PrivateFrameworks search paths.
    filter({ 'system:ios' })
    do
        defines({ 'EVI_PLATFORM_IOS', 'EVI_BACKEND_METAL' })
        files({
            evi .. '/src/platform/macos/system_fonts_macos.mm',
            evi .. '/src/backend/metal/**.mm',
        })
    end

    -- Linux
    filter({ 'system:linux' })
    do
        -- Specs has no window system: Vulkan only, shown through OpenXR.
        local specs = _OPTIONS['for_specs']
        defines({ specs and 'EVI_PLATFORM_SPECS' or 'EVI_PLATFORM_LINUX' })
        -- GL is always available on desktop Linux. Vulkan is optional and
        -- gated on `--with_vulkan` (same option the runtime uses to pull in
        -- vulkan headers + VMA + rive_vk_bootstrap).
        if not specs then
            defines({ 'EVI_BACKEND_GL' })
            files({ evi .. '/src/backend/gl/**.cpp' })
        end
        includedirs({
            rive .. '/renderer/glad/include',
            rive .. '/renderer/glad',
        })
        if _OPTIONS['with_vulkan'] then
            defines({ 'EVI_BACKEND_VK' })
            files({ evi .. '/src/backend/vulkan/**.cpp' })
            -- Compile vk_bootstrap sources into the evi static library.
            -- The bootstrap_project.lua resolves paths relative to itself.
            dofile(rive .. '/renderer/rive_vk_bootstrap/bootstrap_project.lua')
            externalincludedirs({
                vulkan_headers .. '/include',
                vulkan_memory_allocator .. '/include',
                rive .. '/renderer/rive_vk_bootstrap/include',
                -- vk_bootstrap's vulkan_device.cpp #includes "shaders/constants.glsl"
                -- which lives under renderer/src/.
                rive .. '/renderer/src',
            })
        end
        -- A Specs app brings its own entry point.
        if not specs then
            files({
                evi .. '/src/platform/linux/**.cpp',
                -- Generated from the vendored XMLs by protocols/generate.sh.
                evi .. '/src/platform/linux/wayland/protocols/*.c',
            })
        end
    end

    -- Android (GLES3, optional Vulkan)
    filter({ 'system:android' })
    do
        defines({ 'EVI_PLATFORM_ANDROID', 'EVI_BACKEND_GL' })
        files({ evi .. '/src/backend/gl/**.cpp' })
        if _OPTIONS['with_vulkan'] then
            defines({ 'EVI_BACKEND_VK' })
            files({ evi .. '/src/backend/vulkan/**.cpp' })
            dofile(rive .. '/renderer/rive_vk_bootstrap/bootstrap_project.lua')
            externalincludedirs({
                vulkan_headers .. '/include',
                vulkan_memory_allocator .. '/include',
                rive .. '/renderer/rive_vk_bootstrap/include',
                rive .. '/renderer/src',
            })
        end
    end

    -- A console package brings its own platform main and SDK, so only the
    -- neutral parts build here. Vulkan only.
    filter({})
    if _OPTIONS['_nx_platform'] then
        defines({ 'EVI_PLATFORM_EXTERNAL', 'EVI_BACKEND_VK' })
        files({ evi .. '/src/backend/vulkan/**.cpp' })
        dofile(rive .. '/renderer/rive_vk_bootstrap/bootstrap_project.lua')
        externalincludedirs({
            vulkan_headers .. '/include',
            vulkan_memory_allocator .. '/include',
            rive .. '/renderer/rive_vk_bootstrap/include',
            rive .. '/renderer/src',
        })
    end

    -- Windows
    filter({ 'system:windows' })
    do
        defines({
            'EVI_PLATFORM_WINDOWS',
            'EVI_BACKEND_D3D11',
            'EVI_BACKEND_D3D12',
        })
        if dx12_headers then
            externalincludedirs({
                dx12_headers .. '/include/directx',
            })
        end
        files({
            evi .. '/src/backend/d3d11/**.cpp',
            evi .. '/src/backend/d3d12/**.cpp',
        })
    end

    -- Web / Emscripten
    filter({ 'system:emscripten' })
    do
        defines({ 'EVI_PLATFORM_WEB', 'EVI_BACKEND_GL', 'RIVE_WEBGL' })
        files({
            evi .. '/src/platform/web/**.cpp',
            evi .. '/src/backend/gl/**.cpp',
        })
    end

    filter({})
end
