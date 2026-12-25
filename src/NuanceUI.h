#ifndef NUANCE_UI_H
#define NUANCE_UI_H

void NuanceUI_Init(void* display, unsigned long window);
void NuanceUI_Shutdown();
// How large to draw the UI on this display (a Display*): 1.0 is ImGui's 13 pixel font
float NuanceUI_AutoScale(void* display);
bool NuanceUI_ProcessEvent(void* event);
void NuanceUI_Render();
bool NuanceUI_IsVisible();
void NuanceUI_SetVisible(bool v);
void NuanceUI_TogglePause();
void NuanceUI_UpdateTitle(int kcs, int fps);

#endif
