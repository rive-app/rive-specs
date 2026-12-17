-- The XR player is the player itself, built with a headset host. evi's app
-- premake dofiles this from inside the app project.

defines({ 'RIVE_OPENXR' })
includedirs({ '../rive_player/include', '../../evi/src' })
files({
    '../rive_player/rive_player.cpp',
    '../rive_player/src/**.cpp',
    -- Empty in the runtime's library, which is built without RIVE_OPENXR.
    '../../runtime/src/xr/openxr_session.cpp',
})

dofile('../rive_player/premake5.lua')
