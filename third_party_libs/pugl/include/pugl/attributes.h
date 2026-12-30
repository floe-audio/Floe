// Copyright 2012-2022 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC

#ifndef PUGL_ATTRIBUTES_H
#define PUGL_ATTRIBUTES_H

// Public declaration scope
#ifdef __cplusplus
#  define PUGL_BEGIN_DECLS extern "C" {
#  define PUGL_END_DECLS }
#else
#  define PUGL_BEGIN_DECLS ///< Begin public API definitions
#  define PUGL_END_DECLS   ///< End public API definitions
#endif

// GCC function attributes
#if defined(__GNUC__)
#  define PUGL_CONST_FUNC __attribute__((const))
#  define PUGL_MALLOC_FUNC __attribute__((malloc))
#else
#  define PUGL_CONST_FUNC  ///< Only reads its parameters
#  define PUGL_MALLOC_FUNC ///< Allocates memory
#endif

#endif // PUGL_ATTRIBUTES_H
