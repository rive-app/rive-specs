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

filter({})
