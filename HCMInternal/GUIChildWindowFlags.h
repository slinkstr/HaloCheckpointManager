#pragma once
#include "imgui.h"

// ImGui child windows never inherit their parent's NoMouseInputs, so HCMInternalGUI publishes its main window's input blocking here for every child window rendered inside it.
inline ImGuiWindowFlags GUIChildWindowFlags = ImGuiWindowFlags_None;
