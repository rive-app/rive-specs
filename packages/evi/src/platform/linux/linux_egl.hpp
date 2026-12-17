#ifndef _EVI_LINUX_EGL_HPP_
#define _EVI_LINUX_EGL_HPP_

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <cstdio>

namespace evi
{
// Desktop GL first, since that is the path Mesa's software renderer compiles
// our shaders on, then GLES 3 for drivers without a desktop profile.
struct EGLChoice
{
  EGLConfig config = nullptr;
  EGLenum api = EGL_OPENGL_API;
};

inline bool chooseEGLConfig(EGLDisplay display, EGLChoice& choice)
{
  struct Candidate
  {
    EGLenum api;
    EGLint renderable;
  };
  const Candidate candidates[] = {
      {EGL_OPENGL_API, EGL_OPENGL_BIT},
      {EGL_OPENGL_ES_API, EGL_OPENGL_ES3_BIT},
  };
  for (const Candidate& candidate : candidates)
  {
    if (!eglBindAPI(candidate.api))
    {
      continue;
    }
    const EGLint attribs[] = {
        EGL_SURFACE_TYPE,
        EGL_WINDOW_BIT,
        EGL_RED_SIZE,
        8,
        EGL_GREEN_SIZE,
        8,
        EGL_BLUE_SIZE,
        8,
        EGL_ALPHA_SIZE,
        8,
        EGL_DEPTH_SIZE,
        24,
        EGL_STENCIL_SIZE,
        8,
        EGL_RENDERABLE_TYPE,
        candidate.renderable,
        EGL_NONE,
    };
    EGLint count = 0;
    if (eglChooseConfig(display, attribs, &choice.config, 1, &count) &&
        count > 0)
    {
      choice.api = candidate.api;
      return true;
    }
  }
  return false;
}

inline EGLContext createEGLContext(EGLDisplay display, const EGLChoice& choice)
{
  eglBindAPI(choice.api);
  if (choice.api == EGL_OPENGL_API)
  {
    const EGLint attribs[] = {
        EGL_CONTEXT_MAJOR_VERSION,
        4,
        EGL_CONTEXT_MINOR_VERSION,
        2,
        EGL_CONTEXT_OPENGL_PROFILE_MASK,
        EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
        EGL_NONE,
    };
    return eglCreateContext(display, choice.config, EGL_NO_CONTEXT, attribs);
  }
  const EGLint attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  return eglCreateContext(display, choice.config, EGL_NO_CONTEXT, attribs);
}
} // namespace evi

#endif
