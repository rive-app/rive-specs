newoption({
    trigger = 'for_specs',
    description = 'build a Snap Specs package: no window, shown through OpenXR',
})

dofile('rive_build_config.lua')

-- A console package sets its platform up here, ahead of the runtime.
if evi_platform_prelude then
    dofile(evi_platform_prelude)
end

dofile('../runtime/premake5.lua')
dofile('../runtime/renderer/premake5_pls_renderer.lua')
dofile('../runtime/decoders/premake5.lua')
dofile('premake5_catch2.lua')

local rive = '../runtime'

-- Runtime's `rive` static library compiles files like
-- src/lua/lua_scripted_context.cpp that include renderer/ore headers.
-- When --with_rive_canvas + --with_vulkan are set, ore_buffer.hpp pulls
-- in <vulkan/vulkan.h>, but runtime/premake5.lua runs before the
-- renderer file declares `vulkan_headers`, so the `rive` project never
-- gets the Vulkan include path. Re-enter the project here (after
-- premake5_pls_renderer.lua has loaded vulkan_headers) and patch it in.
-- vulkan_headers is only declared when --with_vulkan is passed, hence
-- the conditional.
if _OPTIONS['with_vulkan'] then
    project('rive')
    do
        filter({ 'options:with_rive_canvas' })
        do
            externalincludedirs({
                vulkan_headers .. '/include',
                vulkan_memory_allocator .. '/include',
            })
        end
        filter({})
    end
end

-- The runtime draws iOS's emoji, which are not PNGs, only with this set.
project('rive')
do
    filter({ 'system:ios' })
    do
        defines({ 'RIVE_IMAGEIO' })
    end
    filter({})
end

function file_exists(name)
    local f = io.open(name, 'r')
    if f ~= nil then
        io.close(f)
        return true
    else
        return false
    end
end

-- ==========================================================================
-- evi static library (new cross-platform architecture)
-- ==========================================================================
dofile('premake5_evi_lib.lua')

-- ==========================================================================
-- App project (the user's app linked against evi)
-- ==========================================================================
local currentProjectName = os.getenv('APP_NAME')

function subproject(name, closure)
    local resetProjectName = currentProjectName
    project(name)
    currentProjectName = name
    closure()
    project(resetProjectName)
    currentProjectName = resetProjectName
    filter({})
end

function evilib(path)
    if file_exists(path .. '/premake5.lua') then
        dofile(path .. '/premake5.lua')
        filter({})
        project(currentProjectName)
    end

    includedirs({ path .. '/include' })
    files({
        path .. '/src/**.cpp',
    })
end

project(currentProjectName)
do
    if os.target() == 'ios' then
        kind('StaticLib')
    elseif _OPTIONS['for_android'] or _OPTIONS['for_specs'] then
        -- Loaded by the system, which calls ANativeActivity_onCreate on
        -- Android and start_xr on Specs, not main.
        kind('SharedLib')
    else
        kind('ConsoleApp')
    end
    filter({})

    evilib(os.getenv('APP_DIR'))

    includedirs({
        rive .. '/renderer/include',
        rive .. '/include',
        './include',
        libpng,
        zlib,
        miniaudio,
        '%{cfg.targetdir}/include/libpng',
    })
    if _OPTIONS['with_rive_scripting'] then
        includedirs({
            luau .. '/VM/include',
            libhydrogen,
        })
        defines({ 'WITH_RIVE_SCRIPTING' })
    end

    if os.target() ~= 'ios' then
        -- Link order matters on GNU ld (Linux): libraries that depend
        -- on others must come BEFORE the ones they depend on. evi pulls
        -- in rive_pls_renderer which needs symbols from rive.
        links({
            'evi',
            'rive_pls_renderer',
            'rive_decoders',
            'rive',
            'rive_harfbuzz',
            'rive_sheenbidi',
            'rive_yoga',
            'miniaudio',
            'libwebp',
            'libpng',
            'libjpeg',
            'zlib',
        })
        if
            _OPTIONS['with_rive_scripting']
            and _OPTIONS['scripting_vm'] ~= 'wasm'
        then
            links({ 'luau_vm' })
        end
        if wamr then
            links({ 'wamr' })
        end
        -- rive + rive_pls_renderer have circular references (Ore lives in
        -- pls_renderer but librive's lua bindings reference ore::Context).
        -- Wrap the lot in --start-group/--end-group on GNU ld so it cycles
        -- through until fixpoint. premake's linkgroups('On') emits this on
        -- GNU ld and is a no-op on Apple/MSVC linkers.
        filter({ 'system:linux' })
        do
            linkgroups('On')
        end
        filter({})
    end

    files({
        os.getenv('APP_DIR') .. '/*.cpp',
        'app/**.cpp',
    })
    filter({ 'system:macosx or ios' })
    do
        files({ os.getenv('APP_DIR') .. '/*.mm' })
    end
    filter({})

    defines({ 'EVI_APP_TITLE="' .. os.getenv('EVI_APP_TITLE') .. '"' })

    -- macOS
    filter({ 'system:macosx' })
    do
        defines({ 'EVI_PLATFORM_MACOS', 'EVI_BACKEND_METAL' })
        links({
            'Cocoa.framework',
            'Metal.framework',
            'MetalKit.framework',
            'QuartzCore.framework',
            'GameController.framework',
        })
    end

    -- iOS (the XcodeGen project links this static lib into the app)
    filter({ 'system:ios' })
    do
        defines({ 'EVI_PLATFORM_IOS', 'EVI_BACKEND_METAL' })
    end

    -- Emscripten
    filter('system:emscripten')
    do
        targetextension('.js')
        defines({ 'EVI_PLATFORM_WEB', 'EVI_BACKEND_GL', 'RIVE_WEBGL' })
        links({ 'GL' })
        linkoptions({
            '-s USE_WEBGL2=1',
            '-s MIN_WEBGL_VERSION=2',
            '-s MAX_WEBGL_VERSION=2',
            '-s FETCH',
            '-s ASSERTIONS=0',
            -- The runtime's EM_JS image decoder hands decoded pixels back
            -- through these; without them every decode throws in its own
            -- callback and no texture ever arrives.
            '-s EXPORTED_RUNTIME_METHODS=wasmMemory,lengthBytesUTF8,stringToUTF8',
            '-s EXPORTED_FUNCTIONS=_malloc,_free,_main',
        })
    end

    -- Windows
    filter({ 'system:windows' })
    do
        defines({ 'EVI_PLATFORM_WINDOWS', 'EVI_BACKEND_D3D11', 'EVI_BACKEND_D3D12' })
        -- main_windows.cpp must be compiled into the app directly; Windows
        -- linkers won't pull it in transitively from the evi static lib.
        files({
            'src/platform/windows/**.cpp',
        })
        links({
            'd3d11',
            'd3d12',
            'xinput',
            'd3dcompiler',
            'dxgi',
            'dxguid',
            'user32',
            'gdi32',
            'shell32',
            'ole32',
            -- WIC decodes App::iconPng.
            'windowscodecs',
        })
    end

    -- Android (NativeActivity .so)
    filter({ 'system:android' })
    do
        defines({ 'EVI_PLATFORM_ANDROID', 'EVI_BACKEND_GL' })
        -- main_android.cpp must live in the app so ANativeActivity_onCreate
        -- ends up in the final .so's dynamic symbol table. Linking it via
        -- the static evi lib would --gc-sections it out.
        files({
            'src/platform/android/**.cpp',
        })
        links({
            'android',
            'log',
            'EGL',
            'GLESv3',
        })
        -- Android 15 devices with 16 KB pages refuse, or warn over, a library
        -- aligned for 4 KB ones.
        linkoptions({ '-Wl,-z,max-page-size=16384' })
        if _OPTIONS['with_vulkan'] then
            defines({ 'EVI_BACKEND_VK' })
            externalincludedirs({
                vulkan_headers .. '/include',
                vulkan_memory_allocator .. '/include',
                rive .. '/renderer/rive_vk_bootstrap/include',
            })
            -- rive_vk_bootstrap does dlopen("libvulkan.so") at runtime
            -- (see vulkan_library.cpp), so no -lvulkan at link time on
            -- Android. libvulkan.so is present on API 24+ devices.
        end
        -- Set by bin/evi for an app whose evi.yml says `openxr: true`.
        local openxr = os.getenv('EVI_OPENXR')
        if openxr then
            defines({ 'EVI_OPENXR' })
            externalincludedirs({ openxr .. '/prefab/modules/headers/include' })
            local abi = _OPTIONS['arch'] == 'arm' and 'armeabi-v7a' or 'arm64-v8a'
            libdirs({ openxr .. '/jni/' .. abi })
            links({ 'openxr_loader' })
        end
    end

    -- Linux
    filter({ 'system:linux' })
    do
        if _OPTIONS['for_specs'] then
            defines({ 'EVI_PLATFORM_SPECS' })
            links({ 'openxr_loader', 'pthread', 'dl' })
            -- The system calls start_xr and stop_xr and nothing else.
            visibility('Hidden')
            linkoptions({ '-Wl,--no-undefined', '-Wl,--exclude-libs,ALL' })
        else
            defines({ 'EVI_PLATFORM_LINUX', 'EVI_BACKEND_GL' })
            links({
                'EGL',
                'GLESv2',
                'X11',
                'wayland-client',
                'wayland-egl',
                'xkbcommon',
                'pthread',
                'dl',
            })
        end
        includedirs({
            rive .. '/renderer/glad/include',
            rive .. '/renderer/glad',
        })
        if _OPTIONS['with_vulkan'] then
            defines({ 'EVI_BACKEND_VK' })
            externalincludedirs({
                vulkan_headers .. '/include',
                vulkan_memory_allocator .. '/include',
                rive .. '/renderer/rive_vk_bootstrap/include',
            })
            -- Mesa provides libvulkan.so on SteamOS/Arch by default.
            links({ 'vulkan' })
        end
    end
end

-- ==========================================================================
-- Tests (macOS and Windows for now, Catch2-based)
-- ==========================================================================
-- Skip tests on non-native builds. os.target() stays as the host OS even when
-- targeting Android (which sets system('android') via --for_android), so check
-- _OPTIONS['for_android'] too.
if (os.target() ~= 'macosx' and os.target() ~= 'windows')
   or _OPTIONS['arch'] == 'wasm' or _OPTIONS['arch'] == 'js'
   or _OPTIONS['for_android'] then
    return
end

currentProjectName = os.getenv('APP_NAME') .. '_tests'
project(currentProjectName)
do
    kind('ConsoleApp')

    filter({})

    evilib(os.getenv('APP_DIR'))

    includedirs({
        rive .. '/renderer/include',
        rive .. '/include',
        './include',
        './test/',
        catch2 .. '/extras',
        libpng,
        zlib,
        miniaudio,
        '%{cfg.targetdir}/include/libpng',
    })
    if _OPTIONS['with_rive_scripting'] then
        includedirs({
            luau .. '/VM/include',
            libhydrogen,
        })
        defines({ 'WITH_RIVE_SCRIPTING' })
    end
    links({
        'rive_pls_renderer',
        'rive_decoders',
        'rive',
        'rive_harfbuzz',
        'rive_sheenbidi',
        'rive_yoga',
        'miniaudio',
        'libwebp',
        'libpng',
        'libjpeg',
        'zlib',
        'catch2',
    })
    if
        _OPTIONS['with_rive_scripting']
        and _OPTIONS['scripting_vm'] ~= 'wasm'
    then
        links({ 'luau_vm' })
    end
    if wamr then
        links({ 'wamr' })
    end

    files({
        os.getenv('APP_DIR') .. '/*.cpp',
        os.getenv('APP_DIR') .. '/src/**.cpp',
        os.getenv('APP_DIR') .. '/test/**.cpp',
        'app/**.cpp',
    })
    defines({ 'EVI_APP_TITLE="' .. os.getenv('EVI_APP_TITLE') .. '"' })

    filter({ 'system:macosx' })
    do
        files({
            'src/resource.cpp',
            'src/frame.cpp',
            'src/deferred_presenter.cpp',
            'src/graphics_context_factory.cpp',
            'src/main_thread.cpp',
            'src/screenshot.cpp',
            'src/platform/macos/appearance_macos.mm',
            'src/platform/macos/attention_macos.mm',
            'src/platform/macos/clipboard_macos.mm',
            'src/platform/macos/cursor_macos.mm',
            'src/platform/macos/system_fonts_macos.mm',
            'src/backend/metal/**.mm',
            'test/**.cpp',
        })
        defines({ 'TESTING', 'EVI_PLATFORM_MACOS', 'EVI_BACKEND_METAL' })
        links({
            'Cocoa.framework',
            'Metal.framework',
            'MetalKit.framework',
            'QuartzCore.framework',
            'GameController.framework',
        })
    end

    -- The app's tests and our presenter's: the rest of ours need a Metal
    -- device. TESTING is left out because the runtime's test counters have
    -- no definition to link here.
    filter({ 'system:windows' })
    do
        files({
            'src/platform/windows/cursor_windows.cpp',
            'test/deferred_presenter_test.cpp',
        })
        defines({ 'EVI_PLATFORM_WINDOWS', 'EVI_BACKEND_D3D11', 'EVI_BACKEND_D3D12' })
        links({
            'evi',
            'd3d11',
            'd3d12',
            'd3dcompiler',
            'dxgi',
            'dxguid',
            'user32',
            'gdi32',
            'shell32',
            'ole32',
        })
    end
    filter({})
end
