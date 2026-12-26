#pragma once
#include <windows.h>
#include <string>

bool isElevated();
// Starts an elevated copy that scans `target` right away. False if the user declined.
bool restartElevated(HWND w, const std::wstring& target);
void openItem(HWND w, const std::wstring& path);
void revealItem(HWND w, const std::wstring& path);
void copyText(HWND w, const std::wstring& text);
bool pickFolder(HWND w, std::wstring& out);
// Moves to the Recycle Bin, never deletes permanently. True only if the item is gone.
bool recycleItem(HWND w, const std::wstring& path);
