// Copyright 2012-2023 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC

#ifndef PUGL_GL_H
#define PUGL_GL_H

#include <pugl/attributes.h>
#include <pugl/pugl.h>

// IWYU pragma: begin_exports

/* Unfortunately, GL includes vary across platforms, so include them here to
   enable pure portable programs. */

#ifndef PUGL_NO_INCLUDE_GL_H
#  ifdef __APPLE__
#    include <OpenGL/gl.h>
#  else
#    ifdef _WIN32
#      include <windows.h>
#    endif
#    include <GL/gl.h>
#  endif
#endif

// IWYU pragma: end_exports

PUGL_BEGIN_DECLS

/**
   @defgroup pugl_gl OpenGL
   OpenGL graphics support.
   @ingroup pugl
   @{
*/

/**
   OpenGL graphics backend.

   Pass the returned value to puglSetBackend() to draw to a view with OpenGL.
*/
PUGL_CONST_FUNC const PuglBackend*
puglGlBackend(void);

PUGL_END_DECLS

/**
   @}
*/

#endif // PUGL_GL_H
