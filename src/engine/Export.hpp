#pragma once

#ifdef _WIN32
#ifdef GCK_ENGINE_EXPORTS
#define GCK_ENGINE_API __declspec(dllexport)
#else
#define GCK_ENGINE_API __declspec(dllimport)
#endif
#else
#define GCK_ENGINE_API
#endif
