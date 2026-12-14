// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <windows.h>
namespace pulse {
struct AppState;
namespace ui { struct WindowViewModel; struct HitTestResult; }
void BeginColumnResize(AppState& state, const ui::WindowViewModel& vm, const ui::HitTestResult& hit, float x);
void MoveColumnResize(AppState& state, float x);
void EndColumnResize(AppState& state);
void AutoFitColumn(AppState& state, const ui::WindowViewModel& vm, const ui::HitTestResult& hit);
void ShowDetailsColumnsMenu(AppState& state, POINT point, int pane_index);
}
