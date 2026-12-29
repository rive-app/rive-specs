-- Extra linkage for the live link. evi's app premake dofiles this from
-- inside the app project, so these apply to the player binary.

filter({ 'system:windows' })
do
    links({ 'ws2_32' })
end

filter({ 'system:emscripten' })
do
    -- The browser reaches the baker over a WebSocket instead of TCP.
    linkoptions({ '-lwebsocket.js' })
end

filter({ 'system:android' })
do
    -- Reads a file's script modules to compile them on the device.
    files({
        path.join(
            path.getdirectory(_SCRIPT),
            '../../runtime/utils/no_op_factory.cpp'
        ),
    })
end

filter({ 'system:ios' })
do
    files({ path.join(path.getdirectory(_SCRIPT), 'src/**.mm') })
end

filter({})

-- The Rive Runtime Extensions `rive build --android|--ios` ships: the CLI
-- writes a manifest naming each enabled extension's native sources, the
-- libraries they link and the registration table it generated
-- (rive-cli/src/library/runtime_extension/app_runtime_extensions.hpp). Every other
-- build has none.
local runtimeExtensions = os.getenv('RIVE_PLAYER_RUNTIME_EXTENSIONS')
if runtimeExtensions ~= nil and runtimeExtensions ~= '' then
    local text = io.readfile(runtimeExtensions)
    local manifest = text and json.decode(text)
    if manifest == nil or manifest.table == nil then
        error('RIVE_PLAYER_RUNTIME_EXTENSIONS: cannot read ' .. runtimeExtensions)
    end
    defines({ 'RIVE_PLAYER_RUNTIME_EXTENSIONS' })
    files({ manifest.table })
    files(manifest.sources or {})
    links(manifest.libraries or {})
end
