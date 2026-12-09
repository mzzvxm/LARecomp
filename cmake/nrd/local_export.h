#pragma once

#ifdef _WIN32
#define NRD_LOCAL_EXPORT extern "C" __declspec(dllexport)
#else
#define NRD_LOCAL_EXPORT extern "C" __attribute__((visibility("default")))
#endif
