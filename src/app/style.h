// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
// What the app's windows have in common.
#pragma once
#include "app/canvas.h"
#include "core/policy.h"

namespace ae {

// Blue is the colour of the "wear ear protection" sign, orange that of foam
// earplugs. Orange only ever means that something is being turned down.
struct Theme {
    Color back, raised, line, text, quiet, guard, onGuard, loud, track;
    static Theme current();
};
bool appsUseLightTheme();

const wchar_t* modeLabel(Mode mode);
const wchar_t* profileLabel(Profile profile);

void drawSwitch(Canvas& canvas, const Theme& theme, Rect r, bool on);
void drawButton(Canvas& canvas, const Theme& theme, Rect r, std::wstring_view label, bool hovered, bool main = false);

}  // namespace ae
