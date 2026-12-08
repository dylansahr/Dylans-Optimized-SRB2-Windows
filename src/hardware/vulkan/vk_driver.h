// Windows Vulkan experiment using SRB2's hardware scene renderer.
#ifndef SRB2_VK_DRIVER_H
#define SRB2_VK_DRIVER_H

#include "../../i_video.h"

#ifdef HAVE_NATIVE_VULKAN
#include "SDL3/SDL.h"
#include <windows.h>
struct GLMipmap_s;
void VK_BindDriver(void);
void VK_DeleteCachedTexture(struct GLMipmap_s *mipmap);
void VK_ClearTextureCache(void);
void VK_ClearTextureCacheForLevelSwitch(void);
void VID_DeleteParkedGLTexture(struct GLMipmap_s *mipmap);
void VID_ClearParkedGLTextures(void);
boolean VK_Prepare(HWND surface_window, SDL_Window *game_window);
boolean VK_InitDrawingResources(void);
void VK_RequestLevelTexturePreload(void);
void VK_BeginLevelTexturePreload(void);
void VK_ResetSoftwareLevelPreload(void);
boolean VK_CanPrepareSoftwareLevel(void);
boolean VK_BeginSoftwareLevelPreload(void);
boolean VK_LevelPreloadHasBudget(void);
void VK_PreloadLevelTexture(struct GLMipmap_s *mipmap);
void VK_EndLevelTexturePreload(void);
void VK_SetMode(int width, int height);
boolean VK_Present(boolean vsync);
void VK_WaitForPresentedFrame(void);
void VK_Park(void);
void VK_Shutdown(void);
boolean VK_VSyncProvidesPacing(void);
float VK_MaxAnisotropy(void);
boolean VK_HasVisuportals(void);
void VK_DrawableSize(int *width, int *height);
void VK_BatchVertices(const FOutVector *vertices, unsigned count);
#endif

#endif

