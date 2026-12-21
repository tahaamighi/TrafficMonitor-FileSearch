#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>
#include <cwctype>

#include "PluginInterface.h"

namespace fs = std::filesystem;

namespace
{
    constexpr UINT HOTKEY_ID = 0x4653;
    constexpr UINT WM_SEARCH_RESULTS = WM_APP + 41;
    constexpr UINT WM_OPEN_SEARCH = WM_APP + 42;
    constexpr int ID_SEARCH_EDIT = 1001;
    constexpr int ID_RESULTS_LIST = 1002;
    constexpr int ID_SETTINGS_ROOTS = 1101;
    constexpr int ID_SETTINGS_SAVE = 1102;
    constexpr int ID_SETTINGS_CANCEL = 1103;
    constexpr UINT_PTR SEARCH_TIMER = 1;
    constexpr size_t MAX_RESULTS = 500;

    class FileSearchPlugin;

    std::wstring ToLower(std::wstring value)
    {
        std::transform(value.begin(), value.end(), value.begin(),
            [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        return value;
    }

    std::wstring GetUserProfile()
    {
        PWSTR value = nullptr;
        std::wstring result;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &value)) && value)
        {
            result = value;



                FileSearchPlugin g_plugin;

    int SearchItem::OnMouseEvent(MouseEventType type, int, int, void*, int)
    {
        if (type == MT_LCLICKED || type == MT_DBCLICKED)
        {
            g_plugin.OpenSearchWindow();
            return 1;
        }
        return 0;
    }
}

extern "C" __declspec(dllexport) ITMPlugin* TMPluginGetInstance()
{
    return &g_plugin;
}
