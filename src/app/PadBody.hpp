#pragma once

// The scrolling part of a dialog, for a pad or the keys. ImGui either treats such a child as one
// item to be opened with a press, or (flattened) lets every move cross its edges, and then down from
// the last setting in sight jumps to the footer's buttons rather than scrolling on. Here moves stay
// inside while there is somewhere to go; a press at the edge leaves it, and coming to it goes
// straight to the item it was left on.

#include <initializer_list>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

namespace app {

// Puts the pad on the first item of the window begun last (before its items are drawn).
inline void StartPadBody() {
    ImGuiWindow* body = ImGui::GetCurrentWindow();
    ImGui::FocusWindow(body);
    ImGui::NavInitWindow(body, true);
    ImGui::SetNavCursorVisibleAfterMove();
}

// first: the pad starts in it when the dialog opens, not on the footer's first button.
inline bool BeginPadBody(const char* id, ImVec2 size, ImGuiChildFlags flags = ImGuiChildFlags_None, ImGuiWindowFlags windowFlags = ImGuiWindowFlags_None, bool first = false) {
    const bool open = ImGui::BeginChild(id, size, flags, windowFlags);
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* body = ImGui::GetCurrentWindow();
    if (first && ImGui::IsWindowAppearing() && ImGui::GetIO().NavVisible) StartPadBody();
    if (std::exchange(*ImGui::GetStateStorage()->GetBoolRef(ImGui::GetID("##lost"), false), false) && g.NavWindow == body) StartPadBody();
    // The pad came onto the child itself. (Not in the frame a move leaves it from there.)
    if (!std::exchange(*ImGui::GetStateStorage()->GetBoolRef(ImGui::GetID("##leaving"), false), false) && g.NavWindow == body->ParentWindow && g.NavId == body->ChildId && !g.NavMoveSubmitted) {
        if (body->NavLastIds[0] == 0) {
            StartPadBody();
        } else {
            ImGui::FocusWindow(body);
            ImGui::NavInitWindow(body, false);
            ImGui::SetNavCursorVisibleAfterMove();
            ImGui::ScrollToRectEx(body, ImGui::WindowRectRelToAbs(body, body->NavRectRel[0]));  // it may have been scrolled away since
        }
    }
    return open;
}

inline void EndPadBody() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* body = ImGui::GetCurrentWindow();
    auto* storage = ImGui::GetStateStorage();
    int* pressed = storage->GetIntRef(ImGui::GetID("##pressed"), ImGuiDir_None);
    const ImGuiID pressedOn = static_cast<ImGuiID>(storage->GetInt(ImGui::GetID("##pressed-on")));
    const bool inside = g.NavWindow != nullptr && g.NavWindow->RootWindowForNav == body->RootWindowForNav && body->ParentWindow != nullptr;
    const ImGuiID now = inside ? g.NavId : 0;  // 0 inside too, when ImGui let go of an item partly out of sight as it moved
    const auto direction = static_cast<ImGuiDir>(std::exchange(*pressed, ImGuiDir_None));
    if (direction != ImGuiDir_None && inside && now == pressedOn && g.ActiveId == 0 && !g.NavMoveForwardToNextFrame) {
        // The press in the last frame found nothing here: the same move again, from the child as a whole.
        ImGuiWindow* parent = body->ParentWindow;
        const ImRect whole = ImGui::WindowRectAbsToRel(parent, body->Rect());
        ImGui::FocusWindow(parent);
        const ImGuiID last = body->NavLastIds[0];
        ImGui::SetNavID(body->ChildId, ImGuiNavLayer_Main, parent->NavRootFocusScopeId, whole);
        body->NavLastIds[0] = last;
        ImGui::NavMoveRequestForward(direction, direction, ImGuiNavMoveFlags_None, ImGuiScrollFlags_None);
        storage->SetBool(ImGui::GetID("##leaving"), true);
    } else if (inside && g.ActiveId == 0 && ImGui::GetIO().NavVisible) {
        const auto look = [&](ImGuiDir to, std::initializer_list<ImGuiKey> keys) {
            for (const ImGuiKey key : keys) {
                // One press, not a key held down: running along a list stops at its end. (A slider keeps left and right.)
                if (ImGui::IsKeyPressed(key, ImGuiInputFlags_None, ImGuiKeyOwner_NoOwner)) *pressed = to;
            }
        };
        look(ImGuiDir_Up, {ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp});
        look(ImGuiDir_Down, {ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown});
        look(ImGuiDir_Left, {ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft});
        look(ImGuiDir_Right, {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight});
        storage->SetInt(ImGui::GetID("##pressed-on"), static_cast<int>(now));
    }
    // The item the pad was on is gone (another page of the dialog, a deleted entry): start over.
    if (g.NavWindow == body && g.NavId != 0 && !g.NavIdIsAlive && !g.NavMoveSubmitted && ImGui::GetIO().NavVisible) storage->SetBool(ImGui::GetID("##lost"), true);
    ImGui::EndChild();
}

}  // namespace app
