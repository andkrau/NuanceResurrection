#include "basetypes.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mutex>
#include <vector>
#include "gl_headers.h"

#include "GLWindow.h"
#include "Bios.h"
#include "byteswap.h"
#include "media.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "pe_loader.h"
#include "NuonMemoryMap.h"
#include "ShaderProgram.h"
#ifdef LIBRETRO
void libretro_log_info(const char* text); // libretro.cpp
#endif
#include "video.h"
#include "miniz.h"
//---------------------------------------------------------------------------

extern NuonEnvironment nuonEnv;
extern GLWindow display;
extern _LARGE_INTEGER tickFrequency;

std::mutex gfx_lock;

vidTexInfo videoTexInfo;

uint32 vdgCLUT[256];
static const uint8* presentationOverlayPixels; // a presentation's overlay in host memory, or nullptr
// A presentation's MPEG frame: its chroma map (0: after the luma map), its lines, and the display
// lines it shows in (a letterbox), see VidShowPresentationFrame
static uint32 presentationChroma;
static uint32 presentationFrameHeight;
static uint32 presentationTop;
static uint32 presentationShownHeight;
static PresentationColumns presentationColumns;

bool bMainChannelActive = false;
bool bOverlayChannelActive = false;

VidDisplay structMainDisplay;
VidChannel structMainChannel;
VidChannel structOverlayChannel;

VidChannel structMainChannelPrev;
VidChannel structOverlayChannelPrev;

// Row length of a channel's framebuffer in pixels, from its DMA flags (the same
// field the bilinear DMA uses: bits 16-23 = width / 8).  A channel may show only
// part of each row (e.g. VLM-2 shows 180x120 of a 360-wide buffer), so rows are
// stepped by this, not by src_width.  Falls back to src_width when the flags
// give 0 or less than the displayed width.
static inline uint32 ChannelStride(const VidChannel &c)
{
  const uint32 s = ((uint32)c.dmaflags >> 13) & 0x7F8U;
  return (s >= (uint32)c.src_width) ? s : (uint32)c.src_width;
}

// Copy a strided framebuffer into a packed buffer (rows of width * bpp bytes).
static void CopyPacked(uint8 *dst, const uint8 *src, uint32 width, uint32 height, uint32 stride, uint32 bpp)
{
  if (stride == width)
  {
    memcpy(dst, src, (size_t)width * height * bpp);
    return;
  }
  for (uint32 y = 0; y < height; y++)
    memcpy(dst + (size_t)y * width * bpp, src + (size_t)y * stride * bpp, (size_t)width * bpp);
}

#define TEXTURE_TARGET (GL_TEXTURE_2D)

constexpr GLint mainInternalTextureFormat32 = GL_RGBA8;
constexpr GLint mainInternalTextureFormat16 = GL_RG8;
constexpr GLint mainInternalTextureBPC32 = 4;
constexpr GLint mainInternalTextureBPC16 = 2;
// OpenGL ES has no BGRA at all, so the same bytes are uploaded as RGBA and the
// fragment shader skips the swizzle it does on desktop (NUON_TEXEL3/4).
#if defined(NUANCE_GLES)
constexpr GLint mainExternalTextureFormat32 = GL_RGBA;
#else
constexpr GLint mainExternalTextureFormat32 = GL_BGRA;
#endif
constexpr GLint mainExternalTextureFormat16 = GL_RG;
constexpr GLint mainPixelType32 = GL_UNSIGNED_BYTE;
constexpr GLint mainPixelType16 = GL_UNSIGNED_BYTE;
constexpr GLint mainTextureUnit = GL_TEXTURE0;

constexpr GLint osdInternalTextureFormat32 = GL_RGBA8;
constexpr GLint osdInternalTextureFormat16 = GL_RG8;
constexpr GLint osdInternalTextureBPC32 = 4;
constexpr GLint osdInternalTextureBPC16 = 2;
#if defined(NUANCE_GLES)
constexpr GLint osdExternalTextureFormat32 = GL_RGBA;
#else
constexpr GLint osdExternalTextureFormat32 = GL_BGRA;
#endif
constexpr GLint osdExternalTextureFormat16 = GL_RG;
constexpr GLint osdPixelType32 = GL_UNSIGNED_BYTE;
constexpr GLint osdPixelType16 = GL_UNSIGNED_BYTE;
constexpr GLint osdTextureUnit = GL_TEXTURE1;

constexpr GLint windowTextureUnit = GL_TEXTURE2;

constexpr GLint lutTextureUnit = GL_TEXTURE3;

static bool bTexturesInitialized = false;
static bool bShadersInstalled = false;
static bool bSetupViewport = false;

bool bVideoKeep4x3 = false;

// The part of the window the picture is drawn into: all of it, or with
// bVideoKeep4x3 the largest centred 4:3 rectangle
static void GetVideoViewport(const int winwidth, const int winheight, int &x, int &y, int &w, int &h)
{
  x = 0;
  y = 0;
  w = winwidth;
  h = winheight;
  if(!bVideoKeep4x3 || winwidth <= 0 || winheight <= 0)
    return;
  if(winwidth * 3 > winheight * 4)      // wider than 4:3: bars left and right
  {
    w = (winheight * 4 + 1) / 3;
    x = (winwidth - w) / 2;
  }
  else if(winwidth * 3 < winheight * 4) // taller than 4:3: bars top and bottom
  {
    h = (winwidth * 3 + 2) / 4;
    y = (winheight - h) / 2;
  }
}

static uint32 mainChannelBuffer[ALLOCATED_TEXTURE_WIDTH*ALLOCATED_TEXTURE_HEIGHT];
static uint32 overlayChannelBuffer[ALLOCATED_TEXTURE_WIDTH*ALLOCATED_TEXTURE_HEIGHT];

static int bMainTexturePixType = -1;
static int bOverlayTexturePixType = -1;

static bool bCanDisplayVideo = false;

#define CHANNELSTATE_OVERLAY_ACTIVE (0x02)
#define CHANNELSTATE_MAIN_ACTIVE (0x01)

static uint32 channelState = 0;
static uint32 channelStatePrev = 0;

static float mainChannelScaleX = 1.0;
static float mainChannelScaleY = 1.0;
static float overlayChannelScaleX = 1.0;
static float overlayChannelScaleY = 1.0;

static uint32 LUT16[256][256];

static ShaderProgram shaderProgram;

static constexpr GLubyte transparencyTexture[] = {0x00,0x00,0x00,0xFF,0x00,0x00,0x00,0xFF,0x00,0x00,0x00,0xFF,0x00,0x00,0x00,0xFF};
static GLubyte borderTexture[] = {0x10,0x80,0x80,0x00,0x10,0x80,0x80,0x00,0x10,0x80,0x80,0x00,0x10,0x80,0x80,0x00};

void InitializeColorSpaceTables()
{
  for(uint32 i = 0; i < 256; i++)
    vdgCLUT[i] = 0;

  for (uint32 i = 0; i < 256; ++i)
    for (uint32 i2 = 0; i2 < 256; ++i2)
    {
      const uint8 Y = (uint8)i & 0xFC;
      const uint8 CR = ((uint8)i << 6) | (((uint8)i2 >> 2) & 0x38);
      const uint8 CB = (uint8)i2 << 3;
      // Alpha can differ, so leave out!
      LUT16[i][i2] = ((uint32)CB << 16) | ((uint32)CR << 8) | (uint32)Y;
    }
}

void UpdateTextureStates()
{
  GLint uniformLoc;
  constexpr GLint filterType = GL_NEAREST; // otherwise 16bit formats will be screwed! do filtering on our own in the pixel shader instead!

  if(bUseSeparateThread) gfx_lock.lock();

  if(!bShadersInstalled)
  {
    shaderProgram.Initialize();
    shaderProgram.InstallShaderSourceFromFile("video_generic.vs",GL_VERTEX_SHADER);
    shaderProgram.InstallShaderSourceFromFile(nuonEnv.bUseCRTshader ? "video_m32_o32_crt.fs" : "video_m32_o32.fs",GL_FRAGMENT_SHADER);
    shaderProgram.AttachShader(GL_VERTEX_SHADER);
    shaderProgram.AttachShader(GL_FRAGMENT_SHADER);
    bool status = shaderProgram.CompileAndLinkShaders();
    if(status)
    {
      status = shaderProgram.StartShaderProgram();
      if(status)
      {
        uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(),"mainChannelSampler");
        glUniform1i(uniformLoc, mainTextureUnit-GL_TEXTURE0);
        uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(),"overlayChannelSampler");
        glUniform1i(uniformLoc, osdTextureUnit-GL_TEXTURE0);
        uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(),"LUTSampler");
        glUniform1i(uniformLoc, lutTextureUnit-GL_TEXTURE0);
        bShadersInstalled = true;
      }
    }
    if(!bShadersInstalled)
      shaderProgram.Uninitalize();
#ifdef LIBRETRO
    // Once a context: a picture that never shows is often a program that
    // never linked, and the compile or link error is logged just before this.
    libretro_log_info(bShadersInstalled ? "video shaders installed" : "video shaders could NOT be installed - nothing will be drawn");
#endif
  }

  // Only push uniforms if a valid program is bound. If shader install failed
  // (e.g. source not found) GetProgramObject() is 0, and glGetUniformLocation
  // on program 0 raises GL_INVALID_VALUE every frame.
  if(bShadersInstalled)
  {
  uint32 pixType = (structOverlayChannel.dmaflags >> 4) & 0x0F;
  uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(), "structOverlayChannelAlpha");
  glUniform1f(uniformLoc, bOverlayChannelActive ? ((pixType == 2) ? (float)((double)structOverlayChannel.alpha*(1.0/255.0)) : -1.0f) : 1.0f);
  pixType = (structMainChannel.dmaflags >> 4) & 0x0F;
  uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(), "mainIs16bit");
  glUniform1f(uniformLoc, bMainChannelActive ? ((pixType == 2) ? 1.0f : 0.0f) : -1.0f);
  uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(), "resy");
  glUniform1f(uniformLoc, VIDEO_HEIGHT);
  int vx, vy, vw, vh;
  GetVideoViewport(display.clientWidth, display.clientHeight, vx, vy, vw, vh);
  uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(), "windowRes");
  glUniform2f(uniformLoc, (float)vw, (float)vh);
  uniformLoc = glGetUniformLocation(shaderProgram.GetProgramObject(), "scaleInternal");
  glUniform4f(uniformLoc, (float)((double)structMainChannel.src_width * (1.0 / ALLOCATED_TEXTURE_WIDTH)), (float)((double)structMainChannel.src_height * (1.0 / ALLOCATED_TEXTURE_HEIGHT)), (float)((double)structOverlayChannel.src_width * (1.0 / ALLOCATED_TEXTURE_WIDTH)), (float)((double)structOverlayChannel.src_height * (1.0 / ALLOCATED_TEXTURE_HEIGHT)));
  }

  glActiveTexture(mainTextureUnit);

  if(bMainChannelActive)
  {
    const GLfloat x0 = (GLfloat)((-((double)structMainChannel.dest_xoff * (double)structMainChannel.src_width)/(double)structMainChannel.dest_width) * (1.0 / ALLOCATED_TEXTURE_WIDTH));
    const GLfloat xf = (GLfloat)(((double)(structMainDisplay.dispwidth - structMainChannel.dest_xoff) * (double)structMainChannel.src_width/(double)structMainChannel.dest_width) * (1.0 / ALLOCATED_TEXTURE_WIDTH));
    const GLfloat y0 = (GLfloat)(((double)(structMainDisplay.dispheight - structMainChannel.dest_yoff) * (double)structMainChannel.src_height/(double)structMainChannel.dest_height) * (1.0 / ALLOCATED_TEXTURE_HEIGHT));
    const GLfloat yf = (GLfloat)((-((double)structMainChannel.dest_yoff * (double)structMainChannel.src_height)/(double)structMainChannel.dest_height) * (1.0 / ALLOCATED_TEXTURE_HEIGHT));

    //uint8 *pBuffer = (uint8 *)mainChannelBuffer;
    //for(uint32 i = 0; i < (ALLOCATED_TEXTURE_WIDTH * ALLOCATED_TEXTURE_HEIGHT); i++)
    //{
    //  pBuffer[0] = videoTexInfo.borderColor[0];
    //  pBuffer[1] = videoTexInfo.borderColor[1];
    //  pBuffer[2] = videoTexInfo.borderColor[2];
    //  pBuffer[3] = videoTexInfo.borderColor[3];
    //  pBuffer += 4;
    //}

    videoTexInfo.mainTexCoords[0] = x0;
    videoTexInfo.mainTexCoords[1] = y0;
    videoTexInfo.mainTexCoords[2] = x0;
    videoTexInfo.mainTexCoords[3] = yf;
    videoTexInfo.mainTexCoords[4] = xf;
    videoTexInfo.mainTexCoords[5] = yf;
    videoTexInfo.mainTexCoords[6] = xf;
    videoTexInfo.mainTexCoords[7] = y0;
#if !defined(NUANCE_GLES)

    glEnable(TEXTURE_TARGET);
#endif
    glBindTexture(TEXTURE_TARGET, videoTexInfo.mainTexName);
  }
  else
  {
    glBindTexture(TEXTURE_TARGET, videoTexInfo.borderTexName);
    glTexImage2D(TEXTURE_TARGET,0,mainInternalTextureFormat32,2,2,0,mainExternalTextureFormat32, mainPixelType32,borderTexture);
#if !defined(NUANCE_GLES)
    glDisable(TEXTURE_TARGET);
#endif
  }

#if defined(NUANCE_GLES)
  // Neither the border colour nor GL_CLAMP_TO_BORDER exists in the OpenGL ES
  // core. Clamping to the edge is the nearest behaviour, and it differs only
  // where the quad samples outside the buffer.
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
#else
  glTexParameterfv(TEXTURE_TARGET, GL_TEXTURE_BORDER_COLOR, videoTexInfo.borderColor);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
#endif
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_MIN_FILTER, filterType);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_MAG_FILTER, filterType);
#if !defined(NUANCE_GLES)
  glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); // fixed-function, no-shader path only
#endif

  glActiveTexture(osdTextureUnit);

  if(bOverlayChannelActive)
  {
    const GLfloat x0 = (GLfloat)((-((double)structOverlayChannel.dest_xoff * (double)structOverlayChannel.src_width)/(double)structOverlayChannel.dest_width) * (1.0 / ALLOCATED_TEXTURE_WIDTH));
    const GLfloat xf = (GLfloat)(((double)(structMainDisplay.dispwidth - structOverlayChannel.dest_xoff) * (double)structOverlayChannel.src_width/(double)structOverlayChannel.dest_width) * (1.0 / ALLOCATED_TEXTURE_WIDTH));
    const GLfloat y0 = (GLfloat)(((double)(structMainDisplay.dispheight - structOverlayChannel.dest_yoff) * (double)structOverlayChannel.src_height/(double)structOverlayChannel.dest_height) * (1.0 / ALLOCATED_TEXTURE_HEIGHT));
    const GLfloat yf = (GLfloat)((-((double)structOverlayChannel.dest_yoff * (double)structOverlayChannel.src_height)/(double)structOverlayChannel.dest_height) * (1.0 / ALLOCATED_TEXTURE_HEIGHT));

    videoTexInfo.osdTexCoords[0] = x0;
    videoTexInfo.osdTexCoords[1] = y0;
    videoTexInfo.osdTexCoords[2] = x0;
    videoTexInfo.osdTexCoords[3] = yf;
    videoTexInfo.osdTexCoords[4] = xf;
    videoTexInfo.osdTexCoords[5] = yf;
    videoTexInfo.osdTexCoords[6] = xf;
    videoTexInfo.osdTexCoords[7] = y0;

    //uint8 *pBuffer = (uint8 *)overlayChannelBuffer;
    //for(uint32 i = 0; i < (ALLOCATED_TEXTURE_WIDTH * ALLOCATED_TEXTURE_HEIGHT); i++)
    //{
    //  pBuffer[0] = videoTexInfo.transColor[0];
    //  pBuffer[1] = videoTexInfo.transColor[1];
    //  pBuffer[2] = videoTexInfo.transColor[2];
    //  pBuffer[3] = videoTexInfo.transColor[3];
    //  pBuffer += 4;
    //}
#if !defined(NUANCE_GLES)

    glEnable(TEXTURE_TARGET);
#endif
    glBindTexture(TEXTURE_TARGET, videoTexInfo.osdTexName);
  }
  else
  {
    glBindTexture(TEXTURE_TARGET, videoTexInfo.transparencyTexName);
    glTexImage2D(TEXTURE_TARGET,0,osdInternalTextureFormat32,2,2,0,osdExternalTextureFormat32, osdPixelType32,transparencyTexture);
#if !defined(NUANCE_GLES)
    glDisable(TEXTURE_TARGET);
#endif
  }

#if defined(NUANCE_GLES)
  // As above: no border colour and no GL_CLAMP_TO_BORDER in the ES core.
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
#else
  glTexParameterfv(TEXTURE_TARGET, GL_TEXTURE_BORDER_COLOR, videoTexInfo.transColor);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
#endif
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_MIN_FILTER, filterType);
  glTexParameteri(TEXTURE_TARGET, GL_TEXTURE_MAG_FILTER, filterType);
#if !defined(NUANCE_GLES)
  glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL); // fixed-function, no-shader path only
#endif

  glActiveTexture(lutTextureUnit);
#if !defined(NUANCE_GLES)
  glEnable(GL_TEXTURE_2D);
#endif
  glBindTexture(GL_TEXTURE_2D, videoTexInfo.LUTTexName);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
#if !defined(NUANCE_GLES)
  glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); // fixed-function, no-shader path only
#endif

  if(bUseSeparateThread) gfx_lock.unlock();
}

void UpdateDisplayList()
{
  // Where each corner is on the output, in pixels. The scanline shader draws
  // its lines, mask and vignette from these, so they are needed on every
  // path: left at zero (as they were on OpenGL ES) it only darkens the picture.
  int vx, vy, vw, vh;
  GetVideoViewport(display.clientWidth, display.clientHeight, vx, vy, vw, vh);
  videoTexInfo.windowTexCoords[0] = 0.f;
  videoTexInfo.windowTexCoords[1] = 0.f;
  videoTexInfo.windowTexCoords[2] = 0.f;
  videoTexInfo.windowTexCoords[3] = (float)vh;
  videoTexInfo.windowTexCoords[4] = (float)vw;
  videoTexInfo.windowTexCoords[5] = (float)vh;
  videoTexInfo.windowTexCoords[6] = (float)vw;
  videoTexInfo.windowTexCoords[7] = 0.f;

#if defined(NUANCE_GLES)
  // Display lists went out with the compatibility profile and OpenGL ES never
  // had them. They are only still built for the no-shader fallback, which
  // cannot run here either - DrawChannelQuadWithAttributes is what draws on ES.
  return;
#else
  if(bUseSeparateThread) gfx_lock.lock();

  if(!glIsList(videoTexInfo.displayListName[0]))
  {
    videoTexInfo.displayListName[0] = glGenLists(1);
    videoTexInfo.displayListName[1] = glGenLists(1);
    videoTexInfo.displayListName[2] = glGenLists(1);
    videoTexInfo.displayListName[3] = glGenLists(1);
  }

  if(channelState == (CHANNELSTATE_MAIN_ACTIVE|CHANNELSTATE_OVERLAY_ACTIVE))
  {
    glNewList(videoTexInfo.displayListName[CHANNELSTATE_MAIN_ACTIVE|CHANNELSTATE_OVERLAY_ACTIVE],GL_COMPILE);
    glBegin(GL_QUADS);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[0]);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[0]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[0]);
    glVertex2f(0.0,0.0);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[2]);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[2]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[2]);
    glVertex2f(0.0,1.0);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[4]);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[4]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[4]);
    glVertex2f(1.0,1.0);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[6]);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[6]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[6]);
    glVertex2f(1.0,0.0);
    glEnd();
    glEndList();
  }
  else if(channelState == CHANNELSTATE_OVERLAY_ACTIVE)
  {
    glNewList(videoTexInfo.displayListName[CHANNELSTATE_OVERLAY_ACTIVE],GL_COMPILE);
    glBegin(GL_QUADS);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[0]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[0]);
    glVertex2f(0.0,0.0);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[2]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[2]);
    glVertex2f(0.0,1.0);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[4]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[4]);
    glVertex2f(1.0,1.0);
    glMultiTexCoord2fv(osdTextureUnit, &videoTexInfo.osdTexCoords[6]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[6]);
    glVertex2f(1.0,0.0);
    glEnd();
    glEndList();
  }
  else if(channelState == CHANNELSTATE_MAIN_ACTIVE)
  {
    glNewList(videoTexInfo.displayListName[CHANNELSTATE_MAIN_ACTIVE],GL_COMPILE);
    glBegin(GL_QUADS);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[0]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[0]);
    glVertex2f(0.0,0.0);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[2]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[2]);
    glVertex2f(0.0,1.0);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[4]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[4]);
    glVertex2f(1.0,1.0);
    glMultiTexCoord2fv(mainTextureUnit, &videoTexInfo.mainTexCoords[6]);
    glMultiTexCoord2fv(windowTextureUnit, &videoTexInfo.windowTexCoords[6]);
    glVertex2f(1.0,0.0);
    glEnd();
    glEndList();
  }
  else if(channelState == 0)
  {
    glNewList(videoTexInfo.displayListName[0],GL_COMPILE);
    glBegin(GL_QUADS);
    glEnd();
    glEndList();
  }

  if(bUseSeparateThread) gfx_lock.unlock();
#endif
}

void InitTextures()
{
  videoTexInfo.borderColor[0] = (GLfloat)(borderTexture[0] / 255.0);
  videoTexInfo.borderColor[1] = (GLfloat)(borderTexture[1] / 255.0);
  videoTexInfo.borderColor[2] = (GLfloat)(borderTexture[2] / 255.0);
  videoTexInfo.borderColor[3] = (GLfloat)(borderTexture[3] / 255.0);
  videoTexInfo.transColor[0] = (GLfloat)(transparencyTexture[0] / 255.0);
  videoTexInfo.transColor[1] = (GLfloat)(transparencyTexture[1] / 255.0);
  videoTexInfo.transColor[2] = (GLfloat)(transparencyTexture[2] / 255.0);
  videoTexInfo.transColor[3] = (GLfloat)(transparencyTexture[3] / 255.0);

  if(bUseSeparateThread) gfx_lock.lock();

  glGenTextures(1,&videoTexInfo.mainTexName);
  glGenBuffers(1, &videoTexInfo.mainTexPBO);
  glGenTextures(1,&videoTexInfo.osdTexName);
  glGenBuffers(1, &videoTexInfo.osdTexPBO);
  glGenTextures(1,&videoTexInfo.borderTexName);
  glGenTextures(1,&videoTexInfo.LUTTexName);
  glGenTextures(1,&videoTexInfo.transparencyTexName);
  
  glActiveTexture(mainTextureUnit);
  glBindTexture(TEXTURE_TARGET, videoTexInfo.borderTexName);
  glTexImage2D(TEXTURE_TARGET, 0, mainInternalTextureFormat32, 2, 2, 0, mainExternalTextureFormat32, mainPixelType32, borderTexture);
  glActiveTexture(osdTextureUnit);
  glBindTexture(TEXTURE_TARGET, videoTexInfo.transparencyTexName);
  glTexImage2D(TEXTURE_TARGET, 0, osdExternalTextureFormat32, 2, 2, 0, osdExternalTextureFormat32, osdPixelType32, transparencyTexture);
  glActiveTexture(lutTextureUnit);
  glBindTexture(GL_TEXTURE_2D, videoTexInfo.LUTTexName);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, &(LUT16[0][0]));

  if(bUseSeparateThread) gfx_lock.unlock();

  UpdateTextureStates();
  videoTexInfo.bUpdateTextureStates = false;

  UpdateDisplayList();
  videoTexInfo.bUpdateDisplayList = false;
}

void IncrementVideoFieldCounter()
{
  //if(nuonEnv.systemBusDRAM)
  {
    uint32 fieldCounter = SwapBytes(*((uint32 *)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]));
    fieldCounter++;
    SwapScalarBytes(&fieldCounter);
    *((uint32 *)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]) = fieldCounter;
  }
}

// The fragment shader depends on nuonEnv.bUseCRTshader. After changing that,
// call this and the next frame installs the right one.
void VideoReinstallShaders()
{
  bShadersInstalled = false;
  // The install happens in UpdateTextureStates, which otherwise only runs
  // when a game changes its display. Without this nothing put a program
  // back, and the picture stayed black whichever way the option went next.
  videoTexInfo.bUpdateTextureStates = true;
}

void VideoInvalidateGLState()
{
  // The GL context was (re)created, so every GL object name created by the
  // previous context (textures in InitTextures, the YCrCbA->RGB shader, etc.)
  // is now invalid. Clear the lazy-init guards so RenderVideo regenerates them
  // against the new context on the next frame; otherwise we would keep drawing
  // with dead handles and present a black screen.
  bTexturesInitialized = false;
  bShadersInstalled = false;
  // The program and shader names died with the old context too. Left in place,
  // Initialize() sees a non-zero program and creates nothing, and the install
  // then fails against names the new context has never heard of.
  shaderProgram.ContextLost();
  bSetupViewport = false;
  // The freshly generated mainTexName/osdTexName have no storage until
  // glTexImage2D runs. Force the glTexImage2D upload path (rather than
  // glTexSubImage2D, which is a no-op on a texture without storage and would
  // leave the shader sampling all-zero) by resetting the cached pixel types.
  bMainTexturePixType = -1;
  bOverlayTexturePixType = -1;
}


// Draws the output quad with explicit vertex attributes instead of a display
// list full of glMultiTexCoord2fv/glVertex2f. Immediate mode, display lists and
// the fixed-function matrix are compatibility-profile features that OpenGL ES
// does not have, so this is the path that can run on Android and iOS; it feeds
// video_generic.vs exactly the values the display list used to pass.
//
// Only usable with the shader program - the no-shader fallback still relies on
// the fixed-function texture environment, and keeps the display list below.
static void DrawChannelQuadWithAttributes(const uint32 activeChannels)
{
  const GLuint program = shaderProgram.GetProgramObject();
  if(!program)
    return;

  // The corners the display list emitted, in the same order: (0,0) (0,1) (1,1) (1,0).
  static const float positions[8] = { 0.f,0.f, 0.f,1.f, 1.f,1.f, 1.f,0.f };
  // glOrtho(0,1, 0,1, -1,1), which is what the client set on the fixed-function
  // projection matrix, written out column-major for glUniformMatrix4fv.
  static const float orthoMvp[16] = {
    2.f, 0.f,  0.f, 0.f,
    0.f, 2.f,  0.f, 0.f,
    0.f, 0.f, -1.f, 0.f,
   -1.f,-1.f,  0.f, 1.f };

  const bool bMain = (activeChannels & CHANNELSTATE_MAIN_ACTIVE) != 0;
  const bool bOverlay = (activeChannels & CHANNELSTATE_OVERLAY_ACTIVE) != 0;

  // A channel that is not active gets its coordinates from an active one rather
  // than a dangling pointer; the shader ignores them in that case.
  const float * const mainTC = bMain ? videoTexInfo.mainTexCoords : videoTexInfo.osdTexCoords;
  const float * const osdTC = bOverlay ? videoTexInfo.osdTexCoords : videoTexInfo.mainTexCoords;

  const GLint locMvp = glGetUniformLocation(program, "u_mvp");
  if(locMvp >= 0)
    glUniformMatrix4fv(locMvp, 1, GL_FALSE, orthoMvp);

  const GLint locPos = glGetAttribLocation(program, "a_position");
  const GLint locTc0 = glGetAttribLocation(program, "a_texcoord0");
  const GLint locTc1 = glGetAttribLocation(program, "a_texcoord1");
  const GLint locTc2 = glGetAttribLocation(program, "a_texcoord2");
  if(locPos < 0)
    return;

  glEnableVertexAttribArray(locPos);
  glVertexAttribPointer(locPos, 2, GL_FLOAT, GL_FALSE, 0, positions);
  if(locTc0 >= 0) { glEnableVertexAttribArray(locTc0); glVertexAttribPointer(locTc0, 2, GL_FLOAT, GL_FALSE, 0, mainTC); }
  if(locTc1 >= 0) { glEnableVertexAttribArray(locTc1); glVertexAttribPointer(locTc1, 2, GL_FLOAT, GL_FALSE, 0, osdTC); }
  if(locTc2 >= 0) { glEnableVertexAttribArray(locTc2); glVertexAttribPointer(locTc2, 2, GL_FLOAT, GL_FALSE, 0, videoTexInfo.windowTexCoords); }

  glDrawArrays(GL_TRIANGLE_FAN, 0, 4);

  glDisableVertexAttribArray(locPos);
  if(locTc0 >= 0) glDisableVertexAttribArray(locTc0);
  if(locTc1 >= 0) glDisableVertexAttribArray(locTc1);
  if(locTc2 >= 0) glDisableVertexAttribArray(locTc2);
}

#ifdef LIBRETRO
// For the core's log: whether there is a picture to show, and whether the
// Nuon's main channel holds anything but zeros (issue #79, a black screen)
void VideoDebugState(char *out, size_t size)
{
  const uint32 w = structMainChannel.src_width, h = structMainChannel.src_height;
  const uint32 pixType = (structMainChannel.dmaflags >> 4) & 0x0F;
  uint32 nonzero = 0, sampled = 0;
  if(bMainChannelActive && w && h)
  {
    const uint8 *p = (const uint8 *)nuonEnv.GetPointerToSystemMemory((uint32)structMainChannel.base);
    const uint32 bytes = (w * h * 2 < (1u << 20)) ? w * h * 2 : (1u << 20);
    if(p)
      for(uint32 i = 0; i < bytes; i += 7, sampled++)
        nonzero += p[i] != 0;
  }
  snprintf(out, size, "video state: can display %d, shaders %d, main %d (%ux%u, pixtype %u, %u of %u sampled bytes nonzero), overlay %d",
    (int)bCanDisplayVideo, (int)bShadersInstalled, (int)bMainChannelActive, (unsigned)w, (unsigned)h, (unsigned)pixType,
    (unsigned)nonzero, (unsigned)sampled, (int)bOverlayChannelActive);
}
#endif

// Streams one channel's pixels into the currently bound texture. The fast path
// goes through a pixel unpack buffer mapped with glMapBufferRange, which is
// OpenGL 3.0 / ES 3.0. A 2.1 context without ARB_map_buffer_range - which is
// what macOS hands out for a compatibility context - fails the map with
// GL_INVALID_OPERATION, so the first failure switches to a plain
// glTexSubImage2D from client memory for the rest of the session.
// srcStride: pixels per row in pixels (the DMA-flags stride when they come straight from NUON memory)
static void UploadChannelTexture(const GLuint pbo, const GLsizei width, const GLsizei height, const GLint bytesPerPixel,
                                 const GLenum externalFormat, const GLenum pixelType, const void * const pixels, const GLsizei srcStride)
{
  static bool bMapBufferRangeWorks = true;

  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  if(bMapBufferRangeWorks)
  {
    const size_t size = (size_t)width * height * bytesPerPixel;
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, size, nullptr, GL_STREAM_DRAW);
    GLubyte* const ptr = (GLubyte*)glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, size, GL_MAP_WRITE_BIT);
    if(ptr)
    {
      CopyPacked(ptr, (const uint8 *)pixels, width, height, srcStride, bytesPerPixel);
      glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
      glTexSubImage2D(TEXTURE_TARGET,0,0,0,width,height,externalFormat,pixelType, nullptr);
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
      return;
    }

    bMapBufferRangeWorks = false;
    while(glGetError() != GL_NO_ERROR) {} // drop the error the failed map left behind
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  }

  glPixelStorei(GL_UNPACK_ROW_LENGTH, (srcStride != width) ? srcStride : 0);
  glTexSubImage2D(TEXTURE_TARGET,0,0,0,width,height,externalFormat,pixelType, pixels);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}

void RenderVideo(const int winwidth, const int winheight)
{
  PE_RefreshDisplay();
  if(!bCanDisplayVideo)
  {
    // No rendered frame yet - so clear the back buffer to black and present so
    // we don't display whatever uninitialised contents the video driver left behind
    if(bUseSeparateThread) gfx_lock.lock();
    glViewport(0, 0, winwidth, winheight);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
#if defined(_WIN32) && !defined(LIBRETRO)
    SwapBuffers(display.hDC);
#endif
    if(bUseSeparateThread) gfx_lock.unlock();
    return;
  }

  if(!bTexturesInitialized)
  {
    InitTextures();
    bTexturesInitialized = true;
  }

  // Re-bind the shader program every frame: In standalone, the GL context
  // keeps the shader bound from InitTextures forever, but the libretro HW
  // render path can swap GL state between frames (RetroArch may bind its own
  // shader for menu/UI), so without this re-bind the YCrCbA -> RGB pixel
  // shader is missing
  if(bShadersInstalled)
    shaderProgram.StartShaderProgram();

  if(!bSetupViewport)
  {
    if(bUseSeparateThread) gfx_lock.lock();

    glViewport(0,0,winwidth,winheight);
#if !defined(NUANCE_GLES)
    // The shader path gets this same projection through u_mvp; the matrix stack
    // is only still set up for the no-shader fallback, and ES has none.
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0,1.0,0.0,1.0,-1.0,1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
#endif

    if(bUseSeparateThread) gfx_lock.unlock();
    bSetupViewport = true;
  }

  if(bVideoKeep4x3)
  {
    // Clear the whole window (the bars), then draw into the centred 4:3 rectangle.
    // Done every frame: resize handlers reset the viewport to the whole window.
    int vx, vy, vw, vh;
    GetVideoViewport(winwidth, winheight, vx, vy, vw, vh);
    if(bUseSeparateThread) gfx_lock.lock();
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(vx, vy, vw, vh);
    if(bUseSeparateThread) gfx_lock.unlock();
  }

  if (videoTexInfo.bUpdateTextureStates)
  {
    UpdateTextureStates();
    videoTexInfo.bUpdateTextureStates = false;
  }

  const void* pMainChannelBuffer;
  if(bMainChannelActive)
  {
    const uint32 pixType = (structMainChannel.dmaflags >> 4) & 0x0F;
    //bool useCannedAlpha = false;
    uint32 pixWidthShift;
    uint32 pixWidth;

    switch(pixType)
    {
      case 0:
        //mpeg: converted below
        pixWidthShift = 0;
        pixWidth = 1;
        break;
      case 1:
        //4 bit
        //!! not supported
        bMainChannelActive = false;
        goto process_overlay_buffer;
        break;
      case 2:
        //16 bit
        pixWidthShift = 1;
        pixWidth = 2;
        //useCannedAlpha = true;
        break;
      case 3:
        //8 bit
        pixWidthShift = 0;
        pixWidth = 1;
        break;
      case 4:
        //32 bit
        pixWidthShift = 2;
        pixWidth = 4;
        break;
      case 5:
        //16 bit+16z
        pixWidthShift = 2;
        pixWidth = 4;
        //useCannedAlpha = true;
        break;
      case 6:
        //32 bit+32z
        pixWidthShift = 3;
        pixWidth = 8;
        break;
      default:
        pixWidthShift = 2;
        pixWidth = 4;
        break;
    }

    const uint32 mainStride = ChannelStride(structMainChannel);
    const uint8* ptrNuonFrameBuffer =
      (uint8 *)(nuonEnv.GetPointerToSystemMemory((uint32)structMainChannel.base + (((structMainChannel.src_yoff * mainStride) + structMainChannel.src_xoff) << pixWidthShift)));

    pMainChannelBuffer = ptrNuonFrameBuffer;
    if (pixType == 4 || pixType == 2) // pixel shader does the color conversion?
    {
      goto process_overlay_buffer;
    }

    if (pixType == 0)
    {
      //MPEG frame buffer: the luma map is followed by a map of interleaved Cr,Cb pairs
      //with one pair per 2x2 luma pixels (4:2:0). The whole frame buffer is the source.
      const uint32 w = (structMainChannel.src_width < ALLOCATED_TEXTURE_WIDTH) ? structMainChannel.src_width : ALLOCATED_TEXTURE_WIDTH;
      const uint32 h = (structMainChannel.src_height < ALLOCATED_TEXTURE_HEIGHT) ? structMainChannel.src_height : ALLOCATED_TEXTURE_HEIGHT;
      const PresentationColumns& columns = presentationColumns;
      const uint32 stride = columns.stride ? columns.stride : structMainChannel.src_width;
      const uint8* const luma = (const uint8*)nuonEnv.GetPointerToSystemMemory((uint32)structMainChannel.base);
      const uint32 frameHeight = presentationFrameHeight ? presentationFrameHeight : structMainChannel.src_height;
      const uint8* const chroma = presentationChroma ? (const uint8*)nuonEnv.GetPointerToSystemMemory(presentationChroma) : luma + stride * frameHeight;
      const bool interlaced = (structMainChannel.dmaflags & 1) != 0;
      const uint32 top = presentationShownHeight ? presentationTop : 0;
      const uint32 shown = presentationShownHeight ? presentationShownHeight : h;
      uint32* ptrMainDisplayBuffer = mainChannelBuffer;

      for(uint32 line = 0; line < h; line++)
      {
        //letterbox: black outside the lines the frame shows in, the frame scaled to them
        if(line < top || line >= top + shown)
        {
          for(uint32 col = 0; col < w; col++)
            *ptrMainDisplayBuffer++ = (0xFFu << 24) | (0x80u << 16) | (0x80u << 8) | 0x10u;
          continue;
        }
        uint32 row = (line - top) * frameHeight / shown;
        //keep the field of the display line
        if(interlaced && ((row ^ line) & 1))
          row = (row + 1 < frameHeight) ? (row + 1) : (row - 1);
        //interlaced source: take the chroma line from the same field
        const uint32 crow = interlaced ? (((row >> 2) << 1) | (row & 1)) : (row >> 1);
        const uint8* const pY = luma + row * stride;
        const uint8* const pC = chroma + crow * stride;
        if(columns.shownWidth)
        {
          //the frame's columns left to left + shownWidth - 1 scaled across the display from x
          const uint32 end = columns.left + columns.shownWidth;
          for(uint32 col = 0; col < w; col++)
          {
            const int32 shown = (int32)col - columns.x;
            const uint32 src = columns.left + (uint32)(((uint64)(shown < 0 ? 0 : shown) * columns.step) / PRESENTATION_STEP_ONE);
            if(shown < 0 || src >= end || src >= stride)
            {
              *ptrMainDisplayBuffer++ = (0xFFu << 24) | (0x80u << 16) | (0x80u << 8) | 0x10u;
              continue;
            }
            *ptrMainDisplayBuffer++ = (0xFFu << 24) | ((uint32)pC[src | 1U] << 16) | ((uint32)pC[src & ~1U] << 8) | (uint32)pY[src];
          }
          continue;
        }
        for(uint32 col = 0; col < w; col++)
        {
          const uint8 Y  = pY[col];
          const uint8 CR = pC[col & ~1U];
          const uint8 CB = pC[col | 1U];
          //Alpha for main channel is opaque
          *ptrMainDisplayBuffer++ = (0xFFu << 24) | ((uint32)CB << 16) | ((uint32)CR << 8) | (uint32)Y;
        }
      }
      goto process_overlay_buffer;
    }

    const uint32 maxCol = structMainChannel.src_width;
    const uint32 maxRow = structMainChannel.src_height;
    //const uint32 rowWidth = (structMainChannel.src_width << pixWidthShift);
    uint32* ptrMainDisplayBuffer = mainChannelBuffer;

    for(uint32 rowCount = 0; rowCount < maxRow; rowCount++)
    {
      for(uint32 colCount = 0; colCount < maxCol; colCount++)
      {
        switch(pixType)
        {
          case 2:
          case 5:
            //16 or 16+16Z
            //Alpha for main channel is opaque
            *ptrMainDisplayBuffer = (0xFFu << 24) | LUT16[ptrNuonFrameBuffer[0]][ptrNuonFrameBuffer[1]];
            break;
          case 4:
          case 6:
          default:
            //32 or 32+32Z
            const uint8 Y  = ptrNuonFrameBuffer[0];
            const uint8 CR = ptrNuonFrameBuffer[1];
            const uint8 CB = ptrNuonFrameBuffer[2];
            //Alpha for main channel is opaque
            *ptrMainDisplayBuffer = (0xFFu << 24) | ((uint32)CB << 16) | ((uint32)CR << 8) | (uint32)Y;
            break;
        }

        ptrNuonFrameBuffer += pixWidth;
        ptrMainDisplayBuffer++; //Always RGBA 32 bit
      }
      ptrNuonFrameBuffer += (mainStride - maxCol) * pixWidth; // rest of the row (DMA-flags stride)
    }
  }

process_overlay_buffer:
  const void* pOverlayChannelBuffer;
  if(bOverlayChannelActive)
  {
    const uint32 pixType = (structOverlayChannel.dmaflags >> 4) & 0x0F;
    uint32 maxRow = structOverlayChannel.src_height;
    uint32 pixWidthShift;
    uint32 pixWidth;
    //uint32 rowWidth;

    switch(pixType)
    {
      case 0:
        //mpeg
        //!! not supported
        bOverlayChannelActive = false;
        goto render_main_buffer;
        break;
      case 1:
        //4 bit
        pixWidthShift = 1;
        pixWidth = 1;
        //rowWidth = (structOverlayChannel.src_width >> 1);
        maxRow >>= 1;
        break;
      case 2:
        //16 bit
        pixWidthShift = 1;
        pixWidth = 2;
        //rowWidth = (structOverlayChannel.src_width << pixWidthShift);
        break;
      case 3:
        //8 bit
        pixWidthShift = 0;
        pixWidth = 1;
        //rowWidth = structOverlayChannel.src_width;
        break;
      case 4:
        //32 bit
        pixWidthShift = 2;
        pixWidth = 4;
        //rowWidth = (structOverlayChannel.src_width << pixWidthShift);
        break;
      case 5:
        //16 bit+16z
        pixWidthShift = 2;
        pixWidth = 4;
        //rowWidth = (structOverlayChannel.src_width << pixWidthShift);
        break;
      case 6:
        //32 bit+32z
        pixWidthShift = 3;
        pixWidth = 8;
        //rowWidth = (structOverlayChannel.src_width << pixWidthShift);
        break;
      default:
        pixWidthShift = 2;
        pixWidth = 4;
        //rowWidth = (structOverlayChannel.src_width << pixWidthShift);
        break;
    }

    const uint8* ptrNuonFrameBuffer;
    if(presentationOverlayPixels)
      ptrNuonFrameBuffer = presentationOverlayPixels;
    else if(pixType != 1)
    {
      ptrNuonFrameBuffer =
        (uint8 *)(nuonEnv.GetPointerToSystemMemory((uint32)structOverlayChannel.base + (((structOverlayChannel.src_yoff * ChannelStride(structOverlayChannel)) + structOverlayChannel.src_xoff) << pixWidthShift)));
    }
    else
    {
      ptrNuonFrameBuffer =
        (uint8 *)(nuonEnv.GetPointerToSystemMemory((uint32)structOverlayChannel.base + (((structOverlayChannel.src_yoff * structOverlayChannel.src_width) + structOverlayChannel.src_xoff) >> pixWidthShift)));
    }

    pOverlayChannelBuffer = ptrNuonFrameBuffer;
    if (pixType == 4 || pixType == 2) // pixel shader does the color conversion ?
    {
      goto render_main_buffer;
    }

    const uint32 maxCol = structOverlayChannel.src_width;
    uint32* ptrMainDisplayBuffer = overlayChannelBuffer;

    for(uint32 rowCount = 0; rowCount < maxRow; rowCount++)
    {
      for(uint32 colCount = 0; colCount < maxCol; colCount++)
      {
        uint8 Y, CR, CB, A, Y2, CR2, CB2, A2;
        switch(pixType)
        {
          case 1:
          {
            //4-bit
            const uint8* clutPtr = (uint8 *)&vdgCLUT[ptrNuonFrameBuffer[0] >> 4];
            Y  = clutPtr[0];
            CR = clutPtr[1];
            CB = clutPtr[2];
            A  = clutPtr[3];
            clutPtr = (uint8 *)&vdgCLUT[ptrNuonFrameBuffer[0] & 0xF];
            Y2  = clutPtr[0];
            CR2 = clutPtr[1];
            CB2 = clutPtr[2];
            A2  = clutPtr[3];
            break;
          }
          case 2:
            //16-bit
            Y  = ptrNuonFrameBuffer[0] & 0xFC;
            CR = (ptrNuonFrameBuffer[0] << 6) | ((ptrNuonFrameBuffer[1] >> 2) & 0x38);
            CB = ptrNuonFrameBuffer[1] << 3;
            A  = structOverlayChannel.alpha;
            break;
          case 3:
          {
            //8-bit
            const uint8* clutPtr = (uint8 *)&vdgCLUT[ptrNuonFrameBuffer[0]];
            Y  = clutPtr[0];
            CR = clutPtr[1];
            CB = clutPtr[2];
            A  = clutPtr[3];
            break;
          }
          case 4:
            //32-bit
            Y  = ptrNuonFrameBuffer[0];
            CR = ptrNuonFrameBuffer[1];
            CB = ptrNuonFrameBuffer[2];
            A  = ptrNuonFrameBuffer[3];
            break;
          case 5:
            //16+16Z
            Y  = ptrNuonFrameBuffer[0] & 0xFC;
            CR = (ptrNuonFrameBuffer[0] << 6) | ((ptrNuonFrameBuffer[1] >> 2) & 0x38);
            CB = ptrNuonFrameBuffer[1] << 3;
            A  = 0; //Z buffered pixels are always opaque
            break;
          case 6:
            //32+32Z
            Y  = ptrNuonFrameBuffer[0];
            CR = ptrNuonFrameBuffer[1];
            CB = ptrNuonFrameBuffer[2];
            A  = 0; //Z buffered pixels are always opaque
            break;
          default:
            assert(false);
            break;
        }

        uint32 pixel = ((uint32)CB << 16) | ((uint32)CR << 8) | (uint32)Y;
        //Color (0,0,0) is always transparent per Nuon architecture document. The pixel shader
        //takes alpha as the Nuon does (transparency), the fixed function blend as opacity.
        if(pixel)
        {
          pixel |= (bShadersInstalled ? (uint32)A : (0xFFu - (uint32)A)) << 24;
        }

        *ptrMainDisplayBuffer = pixel;
        ptrMainDisplayBuffer++; //Always RGBA 32 bit

        if(pixType == 1)
        {
          pixel = ((uint32)CB2 << 16) | ((uint32)CR2 << 8) | (uint32)Y2;
          //Color (0,0,0) is always transparent per Nuon architecture document
          if(pixel)
          {
            pixel |= (bShadersInstalled ? (uint32)A2 : (0xFFu - (uint32)A2)) << 24;
          }

          *ptrMainDisplayBuffer = pixel;
          ptrMainDisplayBuffer++; //Always RGBA 32 bit
        }

        ptrNuonFrameBuffer += pixWidth;
      }
      if(pixType != 1)
        ptrNuonFrameBuffer += (ChannelStride(structOverlayChannel) - maxCol) * pixWidth; // DMA-flags stride
    }
  }

render_main_buffer:
  if(bMainChannelActive)
  {
    if(bUseSeparateThread) gfx_lock.lock();

    glActiveTexture(mainTextureUnit);
    glBindTexture(TEXTURE_TARGET,videoTexInfo.mainTexName);

    const uint32 pixType = (structMainChannel.dmaflags >> 4) & 0x0F;
    const GLint mainInternalTextureFormat = (pixType == 2) ? mainInternalTextureFormat16 : mainInternalTextureFormat32;
    const GLint mainExternalTextureFormat = (pixType == 2) ? mainExternalTextureFormat16 : mainExternalTextureFormat32;
    const GLint mainInternalTextureBPC = (pixType == 2) ? mainInternalTextureBPC16 : mainInternalTextureBPC32;
    const GLint mainPixelType = (pixType == 2) ? mainPixelType16 : mainPixelType32;
    const void* const mainPixels = (pixType == 4 || pixType == 2) // pixel shader does color conversion?
        ? pMainChannelBuffer : (void*)mainChannelBuffer;
    if(bMainTexturePixType != pixType) // format change or never created?
    {
      // Storage only: the frame holds src_width x src_height pixels (at its own stride), not the
      // allocated size, so filling the whole texture from it read rows at the wrong stride and past
      // its end (a frame of garbage at each pixel type change). The upload below fills it.
      glTexImage2D(TEXTURE_TARGET,0,mainInternalTextureFormat, ALLOCATED_TEXTURE_WIDTH, ALLOCATED_TEXTURE_HEIGHT, 0,mainExternalTextureFormat,mainPixelType, nullptr);
      bMainTexturePixType = pixType;
    }
    UploadChannelTexture(videoTexInfo.mainTexPBO, structMainChannel.src_width, structMainChannel.src_height, mainInternalTextureBPC, mainExternalTextureFormat, mainPixelType, mainPixels,
      (mainPixels == pMainChannelBuffer) ? (GLsizei)ChannelStride(structMainChannel) : structMainChannel.src_width); // direct from NUON memory: honour the DMA-flags stride

    if(bUseSeparateThread) gfx_lock.unlock();
  }

  if(bOverlayChannelActive)
  {
    if(bUseSeparateThread) gfx_lock.lock();

    glActiveTexture(osdTextureUnit);
    glBindTexture(TEXTURE_TARGET,videoTexInfo.osdTexName);

    const uint32 pixType = (structOverlayChannel.dmaflags >> 4) & 0x0F;
    const GLint osdInternalTextureFormat = (pixType == 2) ? osdInternalTextureFormat16 : osdInternalTextureFormat32;
    const GLint osdExternalTextureFormat = (pixType == 2) ? osdExternalTextureFormat16 : osdExternalTextureFormat32;
    const GLint osdInternalTextureBPC = (pixType == 2) ? osdInternalTextureBPC16 : osdInternalTextureBPC32;
    const GLint osdPixelType = (pixType == 2) ? osdPixelType16 : osdPixelType32;
    const void* const osdPixels = (pixType == 4 || pixType == 2) // pixel shader does color conversion?
        ? pOverlayChannelBuffer : (void*)overlayChannelBuffer;
    if(bOverlayTexturePixType != pixType) // format change or never created?
    {
      // Storage only, as the main channel's: the upload below fills it
      glTexImage2D(TEXTURE_TARGET,0,osdInternalTextureFormat, ALLOCATED_TEXTURE_WIDTH, ALLOCATED_TEXTURE_HEIGHT, 0,osdExternalTextureFormat, osdPixelType, nullptr);
      bOverlayTexturePixType = pixType;
    }
    UploadChannelTexture(videoTexInfo.osdTexPBO, structOverlayChannel.src_width, structOverlayChannel.src_height, osdInternalTextureBPC, osdExternalTextureFormat, osdPixelType, osdPixels,
      (osdPixels == pOverlayChannelBuffer) ? (GLsizei)ChannelStride(structOverlayChannel) : structOverlayChannel.src_width);

    if(bUseSeparateThread) gfx_lock.unlock();
  }

  if(videoTexInfo.bUpdateDisplayList)
  {
    UpdateDisplayList();
    videoTexInfo.bUpdateDisplayList = false;
  }

  const uint32 activeChannels = (bOverlayChannelActive ? CHANNELSTATE_OVERLAY_ACTIVE: 0) | (bMainChannelActive ? CHANNELSTATE_MAIN_ACTIVE : 0);

  if(bUseSeparateThread) gfx_lock.lock();

#if defined(NUANCE_GLES)
  // There is no fallback on ES: without the shader program there is nothing to
  // draw with, and the display list it would call does not exist.
  DrawChannelQuadWithAttributes(activeChannels);
#else
  if(bShadersInstalled)
    DrawChannelQuadWithAttributes(activeChannels);
  else
    glCallList(videoTexInfo.displayListName[activeChannels]);
#endif
  //glFlush();
#if defined(_WIN32) && !defined(LIBRETRO)
  SwapBuffers(display.hDC);
#endif
  // On Linux, swap is done in OnDisplayPaint after ImGui overlay render

  if(bUseSeparateThread) gfx_lock.unlock();
}

void UpdateBufferLengths()
{
  static constexpr uint32 pixTypeToPixWidth[] = { 16,2,2,2,4,4,8 };

  if(bMainChannelActive)
  {
    nuonEnv.mainChannelLowerLimit = structMainChannel.base;
    assert(((structMainChannel.dmaflags >> 4) & 0x7) < 7);
    nuonEnv.mainChannelUpperLimit = nuonEnv.mainChannelLowerLimit + (ChannelStride(structMainChannel) * structMainChannel.src_height * pixTypeToPixWidth[(structMainChannel.dmaflags >> 4) & 0x7]) - 1;
  }
  else
  {
    nuonEnv.mainChannelLowerLimit = 0;
    nuonEnv.mainChannelUpperLimit = 0;
  }

  if(bOverlayChannelActive)
  {
    nuonEnv.overlayChannelLowerLimit = structOverlayChannel.base;
    assert(((structOverlayChannel.dmaflags >> 4) & 0x7) < 7);
    nuonEnv.overlayChannelUpperLimit = nuonEnv.overlayChannelLowerLimit + (ChannelStride(structOverlayChannel) * structOverlayChannel.src_height * pixTypeToPixWidth[(structOverlayChannel.dmaflags >> 4) & 0x7]) - 1;
  }
  else
  {
    nuonEnv.overlayChannelLowerLimit = 0;
    nuonEnv.overlayChannelUpperLimit = 0;
  }
}

void VidQueryConfig(MPE &mpe)
{
  VidDisplay * const displayStruct = (VidDisplay *)nuonEnv.GetPointerToBiosParam(mpe, mpe.regs[0], sizeof(VidDisplay));

  displayStruct->dispwidth = structMainDisplay.dispwidth;
  displayStruct->dispheight = structMainDisplay.dispheight;
  displayStruct->bordcolor = structMainDisplay.bordcolor;
  displayStruct->progressive = structMainDisplay.progressive;
  displayStruct->fps = structMainDisplay.fps;
  displayStruct->pixel_aspect_x = structMainDisplay.pixel_aspect_x;
  displayStruct->pixel_aspect_y = structMainDisplay.pixel_aspect_y;
  displayStruct->screen_aspect_x = structMainDisplay.screen_aspect_x;
  displayStruct->screen_aspect_y = structMainDisplay.screen_aspect_y;

  displayStruct->reserved[0] = structMainDisplay.reserved[0]; // not swapped/not needed
  displayStruct->reserved[1] = structMainDisplay.reserved[1];
  displayStruct->reserved[2] = structMainDisplay.reserved[2];

  SwapScalarBytes((uint32 *)&displayStruct->dispwidth);
  SwapScalarBytes((uint32 *)&displayStruct->dispheight);
  SwapScalarBytes((uint32 *)&displayStruct->bordcolor);
  SwapScalarBytes((uint32 *)&displayStruct->progressive);
  SwapScalarBytes((uint32 *)&displayStruct->fps);
  SwapWordBytes((uint16 *)&displayStruct->pixel_aspect_x);
  SwapWordBytes((uint16 *)&displayStruct->pixel_aspect_y);
  SwapWordBytes((uint16 *)&displayStruct->screen_aspect_x);
  SwapWordBytes((uint16 *)&displayStruct->screen_aspect_y);

  mpe.regs[0] = VIDEO_MODE;
}

static bool bPresentation = false;
static VidChannel presentationMainChannel;
static VidChannel presentationOverlayChannel;
static bool bPresentationMainChannelActive;
static bool bPresentationOverlayChannelActive;
static uint32 presentationChannelState;

static void SetChannelsChanged(const bool bLayout)
{
  mainChannelScaleX = structMainChannel.src_width ? (float)((double)structMainChannel.dest_width/(double)structMainChannel.src_width) : 1.0f;
  mainChannelScaleY = structMainChannel.src_height ? (float)((double)structMainChannel.dest_height/(double)structMainChannel.src_height) : 1.0f;
  UpdateBufferLengths();
  if(bLayout || (channelState != channelStatePrev))
  {
    videoTexInfo.bUpdateDisplayList = true;
    videoTexInfo.bUpdateTextureStates = true;
  }
}

void VidShowPresentationFrame(const uint32 base, const uint32 width, const uint32 height, const bool bInterlaced,
                              const uint32 chroma, const uint32 frameHeight, const uint32 top, const uint32 shownHeight,
                              const PresentationColumns& columns)
{
  presentationColumns = columns;
  presentationChroma = chroma;
  presentationFrameHeight = frameHeight;
  presentationTop = top;
  presentationShownHeight = shownHeight;

  if(!bPresentation)
  {
    presentationMainChannel = structMainChannel;
    presentationOverlayChannel = structOverlayChannel;
    bPresentationMainChannelActive = bMainChannelActive;
    bPresentationOverlayChannelActive = bOverlayChannelActive;
    presentationChannelState = channelState;
    bPresentation = true;
  }

  const bool bActive = (base != 0);
  VidChannel channel;
  memset(&channel, 0, sizeof(channel));
  channel.dmaflags = bInterlaced ? 1 : 0;
  channel.base = (int32)base;
  channel.dest_width = structMainDisplay.dispwidth;
  channel.dest_height = structMainDisplay.dispheight;
  channel.src_width = (int32)width;
  channel.src_height = (int32)height;

  const bool bLayout = (bMainChannelActive != bActive) ||
    (bActive && ((channel.dmaflags != structMainChannel.dmaflags) || (memcmp(&channel.dest_xoff, &structMainChannel.dest_xoff, 8*sizeof(int32) + 4*sizeof(uint8)) != 0)));
  if(!bLayout && (!bActive || (channel.base == structMainChannel.base)))
    return;

  if(bActive)
  {
    structMainChannelPrev = structMainChannel;
    structMainChannel = channel;
  }
  bMainChannelActive = bActive;
  channelStatePrev = channelState;
  channelState = (channelState & CHANNELSTATE_OVERLAY_ACTIVE) | (bActive ? CHANNELSTATE_MAIN_ACTIVE : 0);
  SetChannelsChanged(bLayout);
}

void VidShowPresentationOverlay(const uint32 base, const uint32 width, const uint32 height, const uint32 pixType, const uint32* const pixels)
{
  presentationOverlayPixels = (const uint8*)pixels;
  const bool bActive = (base != 0) || pixels;
  VidChannel channel;
  memset(&channel, 0, sizeof(channel));
  channel.dmaflags = (int32)(pixType << 4);
  channel.base = (int32)base;
  channel.dest_width = structMainDisplay.dispwidth;
  channel.dest_height = structMainDisplay.dispheight;
  channel.src_width = (int32)width;
  channel.src_height = (int32)height;

  const bool bLayout = (bOverlayChannelActive != bActive) ||
    (bActive && ((channel.dmaflags != structOverlayChannel.dmaflags) || (memcmp(&channel.dest_xoff, &structOverlayChannel.dest_xoff, 8*sizeof(int32) + 4*sizeof(uint8)) != 0)));
  if(!bLayout && (!bActive || (channel.base == structOverlayChannel.base)))
    return;

  if(bActive)
  {
    structOverlayChannelPrev = structOverlayChannel;
    structOverlayChannel = channel;
  }
  bOverlayChannelActive = bActive;
  channelStatePrev = channelState;
  channelState = (channelState & CHANNELSTATE_MAIN_ACTIVE) | (bActive ? CHANNELSTATE_OVERLAY_ACTIVE : 0);
  SetChannelsChanged(bLayout);
}

void VidEndPresentation()
{
  if(!bPresentation)
    return;
  bPresentation = false;
  presentationOverlayPixels = nullptr;

  structMainChannelPrev = structMainChannel;
  structMainChannel = presentationMainChannel;
  structOverlayChannel = presentationOverlayChannel;
  bMainChannelActive = bPresentationMainChannelActive;
  bOverlayChannelActive = bPresentationOverlayChannelActive;
  channelStatePrev = channelState;
  channelState = presentationChannelState;
  SetChannelsChanged(true);
}

void VidConfig(MPE &mpe)
{
  //the program sets up the display itself: a presentation that drove it has no state to restore
  bPresentation = false;
  presentationOverlayPixels = nullptr;

  const uint32 display_addr = mpe.regs[0];
  const uint32 main = mpe.regs[1];
  const uint32 osd = mpe.regs[2];
  //const uint32 reserved = mpe.regs[3];

  VidDisplay maindisplay;
  if(display_addr)
  {
    const VidDisplay *const pMainDisplay = (VidDisplay *)nuonEnv.GetPointerToBiosParam(mpe, display_addr);
    memcpy(&maindisplay,pMainDisplay,sizeof(VidDisplay));
    SwapScalarBytes((uint32 *)&maindisplay.bordcolor);
  }
  else
  {
    if (!bCanDisplayVideo)
    {
      // bios.pdf says the BIOS always calls VidConfig before program startup,
      // so there is always a valid video mode. If this is the first call,
      // initialize some default video settings.
      maindisplay.bordcolor = 0x10808000; // Black
    }
    else
    {
      // Reuse the last-set state.
      memcpy(&maindisplay, &structMainDisplay, sizeof(VidDisplay));
    }
  }

  // Most of the video configuration is immutable in Nuance, as bios.pdf
  // indicated was the case for "most" (all?) machines.
  maindisplay.dispwidth = VIDEO_WIDTH;
  maindisplay.dispheight = VIDEO_HEIGHT;
  maindisplay.fps = 0;
  maindisplay.progressive = -1;

  channelStatePrev = channelState;
  channelState = 0;

  VidChannel mainchannel;
  if(main)
  {
    const VidChannel * const pMainChannel = (VidChannel *)nuonEnv.GetPointerToBiosParam(mpe, main);
    memcpy(&mainchannel,pMainChannel,sizeof(VidChannel));
    SwapVectorBytes((uint32 *)&mainchannel.dmaflags);
    SwapVectorBytes((uint32 *)&mainchannel.dest_width);
    SwapScalarBytes((uint32 *)&mainchannel.src_width);
    SwapScalarBytes((uint32 *)&mainchannel.src_height);

    if(mainchannel.base == 0)
      mainchannel.base = structMainChannel.base;
  }

  VidChannel osdchannel;
  if(osd)
  {
    const VidChannel * const pOSDChannel = (VidChannel *)nuonEnv.GetPointerToBiosParam(mpe, osd);
    memcpy(&osdchannel,pOSDChannel,sizeof(VidChannel));
    SwapVectorBytes((uint32 *)&osdchannel.dmaflags);
    SwapVectorBytes((uint32 *)&osdchannel.dest_width);
    SwapScalarBytes((uint32 *)&osdchannel.src_width);
    SwapScalarBytes((uint32 *)&osdchannel.src_height);

    if(osdchannel.base == 0)
      osdchannel.base = structOverlayChannel.base;
  }

  bool bUpdateOpenGLData = false;
  VidDisplay structMainDisplayPrev;

  //if(display_addr)
  {
    memcpy(&structMainDisplayPrev,&structMainDisplay,sizeof(VidDisplay));
    memcpy(&structMainDisplay,&maindisplay,sizeof(VidDisplay));

    borderTexture[0] = ((uint32)structMainDisplay.bordcolor >> 24) & 0xFF;
    borderTexture[1] = (structMainDisplay.bordcolor >> 16) & 0xFF;
    borderTexture[2] = (structMainDisplay.bordcolor >> 8) & 0xFF;
    borderTexture[3] = 0;

    videoTexInfo.borderColor[0] = borderTexture[0];
    videoTexInfo.borderColor[1] = borderTexture[1];
    videoTexInfo.borderColor[2] = borderTexture[2];
    videoTexInfo.borderColor[3] = 0.0;

    bUpdateOpenGLData |= (structMainDisplay.bordcolor != structMainDisplayPrev.bordcolor);
  }

  bUpdateOpenGLData |= (bMainChannelActive != (!!main)) || (bOverlayChannelActive != (!!osd));

  bMainChannelActive = !!main;
  bOverlayChannelActive = !!osd;

  uint32 map;
  if(main)
  {
    memcpy(&structMainChannelPrev,&structMainChannel,sizeof(VidChannel));
    memcpy(&structMainChannel,&mainchannel,sizeof(VidChannel));

    map = (structMainChannel.dmaflags >> 4) & 0x0FU;

    //Handle 16_16Z double and triple buffer frame buffers
    if((map >= 9) || (map == 5))
    {
      if(map == 5)
      {
        //16+16Z single buffer: map 0 contains 16-bit color map 1 contains 16 bit Z data
        map = 0;
      }
      else if(map < 13)
      {
        //16+16Z triple buffer: map 0,1 and 2 contain 16-bit color data, map 3 contains 16 bit Z data
        map = map - 9;
      }
      else
      {
        //16+16Z double buffer: map 0,1 contain 16-bit color data, map 2 contains 16 bit Z data
        map = map - 13;
      }
      //The specified base address always points to the start of the first color buffer/map.  The pixel type
      //determines which map is to be displayed.  The proper byte offset from the start of the first map can be
      //computed using (map * src_width * src_height * bytes_per_pixel) where bytes_per_pixel is always two.
      structMainChannel.base = structMainChannel.base + (map * ChannelStride(structMainChannel) * structMainChannel.src_height * 2);
      //change the pixel type to 16-bit, no-Z
      structMainChannel.dmaflags = (structMainChannel.dmaflags & 0xFFFFFF0FU) | (0x02 << 4);

      //It is safe to specify a pixel type of 12 or 15 but this will display Z-data and look really funky.
    }
    
    if(structMainChannel.dest_height == 0)
    {
      //Should the dest height default to the display height, or source height?
      //Is it even valid to leave this at zero?  The SDK docs say nothing about
      //this case, but Decaying Orbit sets dest height and dest width to zero!
      structMainChannel.dest_height = structMainDisplay.dispheight;
    }

    if(structMainChannel.dest_width == 0)
    {
      //Should the dest height default to the display width, or source width?
      //Is it even valid to leave this at zero?  The SDK docs say nothing about
      //this case, but Decaying Orbit sets dest height and dest width to zero!
      structMainChannel.dest_width = structMainDisplay.dispwidth;
    }

    //check for -1 in dest_xoff or dest_yoff: if either is -1, compute proper
    //offset needed to center along x and/or y
    if(structMainChannel.dest_xoff == -1)
      structMainChannel.dest_xoff = (structMainDisplay.dispwidth - structMainChannel.dest_width) >> 1;

    if(structMainChannel.dest_yoff == -1)
      structMainChannel.dest_yoff = (structMainDisplay.dispheight - structMainChannel.dest_height) >> 1;

    mainChannelScaleX = (float)((double)structMainChannel.dest_width/(double)structMainChannel.src_width);
    mainChannelScaleY = (float)((double)structMainChannel.dest_height/(double)structMainChannel.src_height);
    channelState |= CHANNELSTATE_MAIN_ACTIVE;

    bUpdateOpenGLData |= (structMainChannel.dmaflags != structMainChannelPrev.dmaflags);
    bUpdateOpenGLData |= (memcmp(&structMainChannel.dest_xoff, &structMainChannelPrev.dest_xoff, 8*sizeof(int32) + 4*sizeof(uint8)) != 0);
    /*bUpdateOpenGLData |= (structMainChannel.alpha != structMainChannelPrev.alpha);
    bUpdateOpenGLData |= (structMainChannel.clut_select != structMainChannelPrev.clut_select);
    bUpdateOpenGLData |= (structMainChannel.dest_height != structMainChannelPrev.dest_height);
    bUpdateOpenGLData |= (structMainChannel.dest_width != structMainChannelPrev.dest_width);
    bUpdateOpenGLData |= (structMainChannel.dest_xoff != structMainChannelPrev.dest_xoff);
    bUpdateOpenGLData |= (structMainChannel.dest_yoff != structMainChannelPrev.dest_yoff);
    bUpdateOpenGLData |= (structMainChannel.hfilter != structMainChannelPrev.hfilter);
    bUpdateOpenGLData |= (structMainChannel.src_width != structMainChannelPrev.src_width);
    bUpdateOpenGLData |= (structMainChannel.src_height != structMainChannelPrev.src_height);
    bUpdateOpenGLData |= (structMainChannel.src_xoff != structMainChannelPrev.src_xoff);
    bUpdateOpenGLData |= (structMainChannel.src_yoff != structMainChannelPrev.src_yoff);
    bUpdateOpenGLData |= (structMainChannel.vfilter != structMainChannelPrev.vfilter);*/
  }

  if(osd)
  {
    memcpy(&structOverlayChannelPrev,&structOverlayChannel,sizeof(VidChannel));
    memcpy(&structOverlayChannel,&osdchannel,sizeof(VidChannel));

    map = (structOverlayChannel.dmaflags >> 4) & 0x0FU;

    //Handle 16_16Z double and triple buffer frame buffers
    if((map >= 9) || (map == 5))
    {
      if(map == 5)
      {
        //16+16Z single buffer: map 0 contains 16-bit color map 1 contains 16 bit Z data
        map = 0;
      }
      else if(map < 13)
      {
        //16+16Z triple buffer: map 0,1 and 2 contain 16-bit color data, map 3 contains 16 bit Z data
        map = map - 9;
      }
      else
      {
        //16+16Z double buffer: map 0,1 contain 16-bit color data, map 2 contains 16 bit Z data
        map = map - 13;
      }
      //The specified base address always points to the start of the first color buffer/map.  The pixel type
      //determines which map is to be displayed.  The proper byte offset from the start of the first map can be
      //computed using (map * src_width * src_height * bytes_per_pixel) where bytes_per_pixel is always two.
      structOverlayChannel.base = structOverlayChannel.base + (map * ChannelStride(structOverlayChannel) * structOverlayChannel.src_height * 2);
      //change the pixel type to 16-bit, no-Z
      structOverlayChannel.dmaflags = (structOverlayChannel.dmaflags & 0xFFFFFF0FU) | (0x02 << 4);

      //It is safe to specify a pixel type of 12 or 15 but this will display Z-data and look really funky.
    }

    if(structOverlayChannel.dest_height == 0)
    {
      //Should the dest height default to the display height, or source height?
      //Is it even valid to leave this at zero?  The SDK docs say nothing about
      //this case, but Decaying Orbit sets dest height and dest width to zero!
      structOverlayChannel.dest_height = structMainDisplay.dispheight;
    }

    if(structOverlayChannel.dest_width == 0)
    {
      //Should the dest height default to the display width, or source width?
      //Is it even valid to leave this at zero?  The SDK docs say nothing about
      //this case, but Decaying Orbit sets dest height and dest width to zero!
      structOverlayChannel.dest_width = structMainDisplay.dispwidth;
    }

    //check for -1 in dest_xoff or dest_yoff: if either is -1, compute proper
    //offset needed to center along x and/or y
    if(structOverlayChannel.dest_xoff == -1)
      structOverlayChannel.dest_xoff = (structMainDisplay.dispwidth - structOverlayChannel.dest_width) >> 1;

    if(structOverlayChannel.dest_yoff == -1)
      structOverlayChannel.dest_yoff = (structMainDisplay.dispheight - structOverlayChannel.dest_height) >> 1;

    overlayChannelScaleX = (float)((double)structOverlayChannel.dest_width/(double)structOverlayChannel.src_width);
    overlayChannelScaleY = (float)((double)structOverlayChannel.dest_height/(double)structOverlayChannel.src_height);
    channelState |= CHANNELSTATE_OVERLAY_ACTIVE;

    bUpdateOpenGLData |= (structOverlayChannel.dmaflags != structOverlayChannelPrev.dmaflags);
    bUpdateOpenGLData |= (memcmp(&structOverlayChannel.dest_xoff, &structOverlayChannelPrev.dest_xoff, 8*sizeof(int32) + 4*sizeof(uint8)) != 0);
    /*bUpdateOpenGLData |= (structOverlayChannel.alpha != structOverlayChannelPrev.alpha);
    bUpdateOpenGLData |= (structOverlayChannel.clut_select != structOverlayChannelPrev.clut_select);
    bUpdateOpenGLData |= (structOverlayChannel.dest_height != structOverlayChannelPrev.dest_height);
    bUpdateOpenGLData |= (structOverlayChannel.dest_width != structOverlayChannelPrev.dest_width);
    bUpdateOpenGLData |= (structOverlayChannel.dest_xoff != structOverlayChannelPrev.dest_xoff);
    bUpdateOpenGLData |= (structOverlayChannel.dest_yoff != structOverlayChannelPrev.dest_yoff);
    bUpdateOpenGLData |= (structOverlayChannel.hfilter != structOverlayChannelPrev.hfilter);
    bUpdateOpenGLData |= (structOverlayChannel.src_width != structOverlayChannelPrev.src_width);
    bUpdateOpenGLData |= (structOverlayChannel.src_height != structOverlayChannelPrev.src_height);
    bUpdateOpenGLData |= (structOverlayChannel.src_xoff != structOverlayChannelPrev.src_xoff);
    bUpdateOpenGLData |= (structOverlayChannel.src_yoff != structOverlayChannelPrev.src_yoff);
    bUpdateOpenGLData |= (structOverlayChannel.vfilter != structOverlayChannelPrev.vfilter);*/
  }

  //if(nuonEnv.systemBusDRAM)
  {
    //Set the video config field counter to the current video field counter value
    *((uint32 *)&nuonEnv.systemBusDRAM[LAST_VIDEO_CONFIG_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK])
      = *((uint32 *)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]);
  }

  UpdateBufferLengths();

  if(bUpdateOpenGLData || (channelState != channelStatePrev))
  {
    videoTexInfo.bUpdateDisplayList = true;
    videoTexInfo.bUpdateTextureStates = true;
  }

  bCanDisplayVideo = true;

  mpe.regs[0] = 1;
}

void VidSetup(MPE &mpe)
{
  const uint32 mainChannelBase = mpe.regs[0];
  const uint32 dmaFlags = mpe.regs[1];
  const uint32 sourceWidth = mpe.regs[2];
  const uint32 sourceHeight = mpe.regs[3];
  const uint32 filterType = mpe.regs[4];

  structMainDisplay.bordcolor = 0x10808000; //Black
  structMainDisplay.dispwidth = VIDEO_WIDTH;
  structMainDisplay.dispheight = VIDEO_HEIGHT;
  structMainDisplay.fps = 0;
  structMainDisplay.progressive = 0;

  channelStatePrev = channelState;
  channelState = 0;

  memcpy(&structMainChannelPrev, &structMainChannel, sizeof(VidChannel));

  if(mainChannelBase)
  {
    structMainChannel.base = mainChannelBase;
    channelState |= CHANNELSTATE_MAIN_ACTIVE;
  }

  //FreeTextureMemory(false);
  //FreeTextureMemory(true);

  structMainChannel.dmaflags = dmaFlags;
  structMainChannel.dest_width = VIDEO_WIDTH;
  structMainChannel.dest_height = VIDEO_HEIGHT;
  structMainChannel.src_width = sourceWidth;
  structMainChannel.src_height = sourceHeight;
  structMainChannel.clut_select = 0;
  structMainChannel.alpha = 0;
  structMainChannel.vfilter = filterType;

  //DMA Mode bits for Pixel transfers: 
  //[11:11]: Cluster addressing
  //[9:9]: B backwards flag
  //[8:8]: V Transfer Direction (0 = Horizontal, 1 = Vertical)
  //[7:4]: Pixel type
  //[3:1]: Z comparison type
  //[0:0]: A backwards flag
  //B,V,A and Z are ignored for video DMA transfers

  //Get pixel type
  uint32 map = (dmaFlags >> 4) & 0x0FU;

  //For pixel types 0 through 8, map 0 contains color data and map 1 contains Z data.  Because Z data is ignored
  //by the video DMA controller, transfers will always occur from map 0 so the main channel base address does not
  //need to be adjusted

  //Handle 16_16Z double and triple buffer frame buffers
  if((map >= 9) || (map == 5))
  {
    if(map == 5)
    {
      //16+16Z single buffer: map 0 contains 16-bit color map 1 contains 16 bit Z data
      map = 0;
    }
    else if(map < 13)
    {
      //16+16Z triple buffer: map 0,1 and 2 contain 16-bit color data, map 3 contains 16 bit Z data
      map = map - 9;
    }
    else
    {
      //16+16Z double buffer: map 0,1 contain 16-bit color data, map 2 contains 16 bit Z data
      map = map - 13;
    }
    //The specified base address always points to the start of the first color buffer/map.  The pixel type
    //determines which map is to be displayed.  The proper byte offset from the start of the first map can be
    //computed using (map * src_width * src_height * bytes_per_pixel) where bytes_per_pixel is always two.
    structMainChannel.base = structMainChannel.base + (map * ChannelStride(structMainChannel) * structMainChannel.src_height * 2);
    //change the pixel type to 16-bit, no-Z
    structMainChannel.dmaflags = (structMainChannel.dmaflags & 0xFFFFFF0FU) | (0x02U << 4);
     //It is safe to specify a pixel type of 12 or 15 but this will display Z-data and look really funky.
  }

  //Center along X
  structMainChannel.dest_xoff = (structMainDisplay.dispwidth - structMainChannel.dest_width) >> 1;
  //Center along Y
  structMainChannel.dest_yoff = (structMainDisplay.dispheight - structMainChannel.dest_height) >> 1;

  mainChannelScaleX = (float)((double)structMainChannel.dest_width/(double)structMainChannel.src_width);
  mainChannelScaleY = (float)((double)structMainChannel.dest_height/(double)structMainChannel.src_height);

  mpe.regs[0] = 1;

  bool bUpdateOpenGLData = (bMainChannelActive != true) || (bOverlayChannelActive != false);

  bMainChannelActive = true;
  bOverlayChannelActive = false;
  UpdateBufferLengths();

  bUpdateOpenGLData |= (channelState != channelStatePrev);
  bUpdateOpenGLData |= (structMainChannel.dmaflags != structMainChannelPrev.dmaflags);
  bUpdateOpenGLData |= (memcmp(&structMainChannel.dest_xoff, &structMainChannelPrev.dest_xoff, 8*sizeof(int32) + 4*sizeof(uint8)) != 0);
  /*bUpdateOpenGLData |= (structMainChannel.alpha != structMainChannelPrev.alpha);
  bUpdateOpenGLData |= (structMainChannel.clut_select != structMainChannelPrev.clut_select);
  bUpdateOpenGLData |= (structMainChannel.dest_height != structMainChannelPrev.dest_height);
  bUpdateOpenGLData |= (structMainChannel.dest_width != structMainChannelPrev.dest_width);
  bUpdateOpenGLData |= (structMainChannel.dest_xoff != structMainChannelPrev.dest_xoff);
  bUpdateOpenGLData |= (structMainChannel.dest_yoff != structMainChannelPrev.dest_yoff);
  bUpdateOpenGLData |= (structMainChannel.hfilter != structMainChannelPrev.hfilter);
  bUpdateOpenGLData |= (structMainChannel.src_width != structMainChannelPrev.src_width);
  bUpdateOpenGLData |= (structMainChannel.src_height != structMainChannelPrev.src_height);
  bUpdateOpenGLData |= (structMainChannel.src_xoff != structMainChannelPrev.src_xoff);
  bUpdateOpenGLData |= (structMainChannel.src_yoff != structMainChannelPrev.src_yoff);
  bUpdateOpenGLData |= (structMainChannel.vfilter != structMainChannelPrev.vfilter);*/

  if(bUpdateOpenGLData || (channelState != channelStatePrev))
  {
    videoTexInfo.bUpdateDisplayList = true;
    videoTexInfo.bUpdateTextureStates = true;
  }

  //if(nuonEnv.systemBusDRAM)
  {
    //Set the video config field counter to the current video field counter value
    *((uint32 *)&nuonEnv.systemBusDRAM[LAST_VIDEO_CONFIG_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK])
      = *((uint32 *)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]);
  }

  bCanDisplayVideo = true;
}

// How often the game asks for the next field and swaps its display buffer.
// Read and reset by the NUANCE_PERF log in libretro.cpp: the nearest thing to
// the game's own frame rate that the emulator can see.
unsigned perfVidSyncCalls = 0;
unsigned perfVidSyncTotal = 0; // never reset
unsigned perfVidChangeBaseCalls = 0;
unsigned perfVidSyncFields = 0; // fields the game asked to wait for, summed

void VidSync(MPE& mpe) // should wait (as seen by the app) for mpe.regs[0] fields (= mpe.regs[0] * 1/60 or 1/50 second), if 0 or -1 just return internal field counter, -2 is internal only
{
  perfVidSyncCalls++;
  perfVidSyncTotal++;
  if((int)mpe.regs[0] > 0)
    perfVidSyncFields += mpe.regs[0];
  uint32 fieldCounter = SwapBytes(*((uint32*)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]));

  if ((int)mpe.regs[0] > 0)
  {
    fieldCounter += (int)mpe.regs[0];             // fast forward the passed vsyncs to be able to finish up this call here
    MediaAdvanceFields(mpe, mpe.regs[0]);          // the drive keeps reading while the program waits
    nuonEnv.MPE3wait_fieldCounter = fieldCounter; // but actually stall MPE3 emu in the main cycle loop
  }
  else if(nuonEnv.maxGameFps && (mpe.mpeIndex == 3) && ((int)mpe.regs[0] != -2))
  {
    // [MaxFrameRate]: a game that only asks for the field counter once per
    // frame and never waits (Tempest 3000) draws as fast as the MPEs allow,
    // and plays faster when it draws faster. Each frame is given a due time
    // 60/maxGameFps fields after the last one's, and the game is held until
    // the field that reaches it, the same way a requested wait is honoured.
    // The due time keeps its fraction, so 24 a second comes out as frames of
    // three and two fields in turn. A frame that is already late is not held,
    // and the schedule starts again from it.
    static double frameDue = 0.0;
    static uint32 scheduleFps = 0;
    const double interval = 60.0 / (double)nuonEnv.maxGameFps;
    // (The last test is for a field counter that has gone backwards: a new
    // game starts it again from nothing.)
    if(scheduleFps != nuonEnv.maxGameFps || frameDue == 0.0 || (double)fieldCounter > frameDue + interval
       || (double)fieldCounter < frameDue - interval - 1.0)
    {
      scheduleFps = nuonEnv.maxGameFps;
      frameDue = (double)fieldCounter; // first frame, or one that took too long: nothing to wait for
    }
    else
    {
      frameDue += interval;
      const uint32 dueField = (uint32)(frameDue + 0.999);
      if(fieldCounter < dueField)
      {
        fieldCounter = dueField;
        nuonEnv.MPE3wait_fieldCounter = fieldCounter;
      }
      else if(fieldCounter > dueField)
        frameDue = (double)fieldCounter; // late: no credit carried
    }
  }

  mpe.regs[0] = fieldCounter;
}

void VidChangeBase(MPE &mpe)
{
  perfVidChangeBaseCalls++;
  const int32 which = mpe.regs[0];
  const int32 dmaflags = mpe.regs[1] | (1U << 13); // always set read bit
  const int32 base = mpe.regs[2];

  mpe.regs[0] = 1;

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  if(!base)
    MessageBox(NULL,"VidChangeBase was called with a base parameter of 0","Invalid Video Pointer",MB_OK);
#endif

  {
    uint32 map = (dmaflags >> 4) & 0x0FU;

    switch(which)
    {
      case VID_CHANNEL_MAIN:
        //valid channel, set dmaflags and base then return 1
        structMainChannel.dmaflags = dmaflags;
        structMainChannel.base = base;
        //Handle 16_16Z double and triple buffer frame buffers
        if((map >= 9) || map == 5)
        {
          if(map == 5)
          {
            //16+16Z single buffer: map 0 contains 16-bit color map 1 contains 16 bit Z data
            map = 0;
          }
          else if(map < 13)
          {
            //16+16Z triple buffer: map 0,1 and 2 contain 16-bit color data, map 3 contains 16 bit Z data
            map = map - 9;
          }
          else
          {
            //16+16Z double buffer: map 0,1 contain 16-bit color data, map 2 contains 16 bit Z data
            map = map - 13;
          }
          //The specified base address always points to the start of the first color buffer/map.  The pixel type
          //determines which map is to be displayed.  The proper byte offset from the start of the first map can be
          //computed using (map * src_width * src_height * bytes_per_pixel) where bytes_per_pixel is always two.
          structMainChannel.base = structMainChannel.base + (map * ChannelStride(structMainChannel) * structMainChannel.src_height * 2);
          //change the pixel type to 16-bit, no-Z
          structMainChannel.dmaflags = (structMainChannel.dmaflags & 0xFFFFFF0FU) | (0x02U << 4);

          //It is safe to specify a pixel type of 12 or 15 but this will display Z-data and look really funky.
        }
        videoTexInfo.bUpdateTextureStates = true;
        //UpdateBufferLengths();
        break;
      case VID_CHANNEL_OSD:
        //valid channel, set dmaflags and base then return 1
        structOverlayChannel.dmaflags = dmaflags;
        structOverlayChannel.base = base;
        //Handle 16_16Z double and triple buffer frame buffers
        if((map >= 9) || (map == 5))
        {
          if(map == 5)
          {
            //16+16Z single buffer: map 0 contains 16-bit color map 1 contains 16 bit Z data
            map = 0;
          }
          else if(map < 13)
          {
            //16+16Z triple buffer: map 0,1 and 2 contain 16-bit color data, map 3 contains 16 bit Z data
            map = map - 9;
          }
          else
          {
            //16+16Z double buffer: map 0,1 contain 16-bit color data, map 2 contains 16 bit Z data
            map = map - 13;
          }
          //The specified base address always points to the start of the first color buffer/map.  The pixel type
          //determines which map is to be displayed.  The proper byte offset from the start of the first map can be
          //computed using (map * src_width * src_height * bytes_per_pixel) where bytes_per_pixel is always two.
          structOverlayChannel.base = structOverlayChannel.base + (map * ChannelStride(structOverlayChannel) * structOverlayChannel.src_height * 2);
          //change the pixel type to 16-bit, no-Z
          structOverlayChannel.dmaflags = (structOverlayChannel.dmaflags & 0xFFFFFF0FU) | (0x02U << 4);

          //It is safe to specify a pixel type of 12 or 15 but this will display Z-data and look really funky.
        }
        videoTexInfo.bUpdateTextureStates = true;
        //UpdateBufferLengths();
        break;
      default:
        //Invalid channel, return 0
        mpe.regs[0] = 0;
        break;
    }
  }

  //if(nuonEnv.systemBusDRAM)
  {
    //Set the video config field counter to the current video field counter value
    *((uint32 *)&nuonEnv.systemBusDRAM[LAST_VIDEO_CONFIG_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK])
      = *((uint32 *)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]);
  }
}

void VidChangeScroll(MPE &mpe)
{
  const int32 which = mpe.regs[0];
  const int32 xoff = mpe.regs[1];
  const int32 yoff = mpe.regs[2];

  mpe.regs[0] = 1;

  if(((which == VID_CHANNEL_MAIN) && !bMainChannelActive) ||
     ((which == VID_CHANNEL_OSD) && !bOverlayChannelActive))
  {
    //Channel is not active, return 0
    mpe.regs[0] = 0;
  }
  else
  {
    switch(which)
    {
      case VID_CHANNEL_MAIN:
        //valid channel, set offsets and return 1
        structMainChannel.src_xoff = xoff;
        structMainChannel.src_yoff = yoff;
        videoTexInfo.bUpdateDisplayList = true;
        videoTexInfo.bUpdateTextureStates = true;
        break;
      case VID_CHANNEL_OSD:
        //valid channel, set offsets and return 1
        structOverlayChannel.src_xoff = xoff;
        structOverlayChannel.src_yoff = yoff;
        videoTexInfo.bUpdateDisplayList = true;
        videoTexInfo.bUpdateTextureStates = true;
        break;
      default:
        //Invalid channel, return 0
        mpe.regs[0] = 0;
        break;
    }
  }

  //if(nuonEnv.systemBusDRAM)
  {
    //Set the video config field counter to the current video field counter value
    *((uint32 *)&nuonEnv.systemBusDRAM[LAST_VIDEO_CONFIG_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK])
      = *((uint32 *)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]);
  }
}

void VidSetBorderColor(MPE &mpe)
{
  structMainDisplay.bordcolor = mpe.regs[0];
  videoTexInfo.bUpdateDisplayList = true;
  videoTexInfo.bUpdateTextureStates = true;
}

void VidSetCLUTRange(MPE &mpe)
{
  uint32 count = 0;

  const uint32 numColors = mpe.regs[1];
  const uint32 colors = mpe.regs[2];

  if(colors)
  {
    uint32 index = mpe.regs[0];
    const uint32 * const pColors = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, colors);

    for(; (index < 256) && (count < numColors); index++, count++)
    {
      vdgCLUT[index] = pColors[count];
      //SwapScalarBytes(&vdgCLUT[index]);
    }
  }

  //Despite the fact that the BIOS documentation shows a function prototype returning void, a disassembly of the BIOS
  //shows that VidSetCLUTRange returns 1 if all entries were copied and 0 otherwise (e.g. the starting index was out
  //of bounds or there were not enough entries in the video clut to accept all of the colors)
  mpe.regs[0] = (count == numColors) ? 1 : 0;
}

// For a frontend that loads one game after another in the same process: the
// display goes back to how it is before a game has set anything up. Without
// this the new game's first frames were drawn with the last game's video
// settings, over memory that was being cleared and loaded - a flash of
// garbage (magenta, on the tablet it was seen on) before the real picture.
void VideoReset()
{
  bCanDisplayVideo = false;
  bMainChannelActive = false;
  bOverlayChannelActive = false;
}

bool SaveVideoPng(const char *file, const int width, const int height)
{
#if !defined(NUANCE_GLES)
  // GLEW loads the entry points: without framebuffer objects (OpenGL 1.1, such as Windows' own) they are null
  if(!glGenFramebuffers || !glGenRenderbuffers || !glCheckFramebufferStatus)
    return false;
#endif
  GLint oldFramebuffer = 0, oldViewport[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFramebuffer);
  glGetIntegerv(GL_VIEWPORT, oldViewport);

  GLuint fbo = 0, colorBuffer = 0;
  glGenFramebuffers(1, &fbo);
  glGenRenderbuffers(1, &colorBuffer);
  glBindRenderbuffer(GL_RENDERBUFFER, colorBuffer);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colorBuffer);

  bool ok = false;
  if(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
  {
    glViewport(0, 0, width, height);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    RenderVideo(width, height);

    std::vector<uint8> pixels((size_t)width * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    for(size_t i = 3; i < pixels.size(); i += 4)
      pixels[i] = 255; // the picture's alpha is not transparency

    size_t len = 0;
    void * const png = tdefl_write_image_to_png_file_in_memory_ex(pixels.data(), width, height, 4, &len, MZ_DEFAULT_LEVEL, MZ_TRUE); // GL rows are bottom-up
    if(png)
    {
      FILE * const f = fopen(file, "wb");
      ok = f && fwrite(png, 1, len, f) == len;
      if(f)
        fclose(f);
      mz_free(png);
    }
  }

  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)oldFramebuffer);
  glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
  glDeleteFramebuffers(1, &fbo);
  glDeleteRenderbuffers(1, &colorBuffer);
  return ok;
}

void VideoCleanup()
{
  if(bUseSeparateThread) gfx_lock.lock();
#if !defined(NUANCE_GLES)
  for(uint32 i = 0; i < 4; i++)
  {
    if(glIsList(videoTexInfo.displayListName[i]))
    {
      glDeleteLists(videoTexInfo.displayListName[i],1);
    }
  }
#endif
  if(bUseSeparateThread) gfx_lock.unlock();
}
