#pragma once
#include <string>

namespace mt {

void hostPostToWeb(const std::string& jsonStr);
bool hostIsLoading();
void hostMinimizeWindow();
void hostRestoreWindow(bool focus);
void hostShowWindow();
void hostQuitNow();
int  hostGetDisplayWidth();
int  hostGetDisplayHeight();
int  hostGetWorkAreaHeight();
bool hostIsFullscreenMode();

} // namespace mt
