local dependency = require('dependency')
catch2 = dependency.github('catchorg/Catch2', 'v3.8.1')

project('catch2')
do
    kind('StaticLib')
    includedirs({ catch2 .. '/src' })
    files({
        catch2 .. '/extras/catch_amalgamated.cpp',
    })
end
