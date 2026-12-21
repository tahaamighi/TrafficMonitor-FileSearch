
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <system_error>

#include "PluginInterface.h"

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Ole32.lib")

namespace fs = std::filesystem;

namespace
{
constexpr UINT HOTKEY_ID = 0x4653;
constexpr UINT WM_SEARCH_RESULTS = WM_APP + 41;
constexpr UINT SEARCH_TIMER = 1;

constexpr int ID_SEARCH_EDIT = 1001;
constexpr int ID_RESULTS_LIST = 1002;
constexpr int ID_SETTINGS_ROOTS = 1101;
constexpr int ID_SETTINGS_SAVE = 1102;
constexpr int ID_SETTINGS_CANCEL = 1103;

constexpr size_t MAX_RESULTS = 500;

constexpr wchar_t SEARCH_CLASS[] = L"TM_FileSearch_Window";
constexpr wchar_t SETTINGS_CLASS[] = L"TM_FileSearch_Settings";

HINSTANCE GetPluginModule()
{
    HMODULE module = nullptr;

    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&GetPluginModule),
        &module);

    return module;
}

std::wstring ToLower(std::wstring value)
{
    std::transform(
        value.begin(),
        value.end(),
        value.begin(),
        [](wchar_t c)
        {
            return static_cast<wchar_t>(std::towlower(c));
        });

    return value;
}

std::wstring GetUserProfile()
{
    PWSTR value = nullptr;
    std::wstring result;

    if (SUCCEEDED(SHGetKnownFolderPath(
        FOLDERID_Profile,
        0,
        nullptr,
        &value)) && value)
    {
        result = value;
        CoTaskMemFree(value);
    }

    return result;
}

std::vector<std::wstring> SplitRoots(const std::wstring& text)
{
    std::vector<std::wstring> roots;
    size_t start = 0;

    while (start < text.size())
    {
        size_t end = text.find_first_of(L"\r\n", start);

        std::wstring line = text.substr(
            start,
            end == std::wstring::npos
                ? std::wstring::npos
                : end - start);

        size_t first = line.find_first_not_of(L" \t");
        size_t last = line.find_last_not_of(L" \t");

        if (first != std::wstring::npos)
            roots.push_back(line.substr(first, last - first + 1));

        if (end == std::wstring::npos)
            break;

        start = end + 1;

        if (text[end] == L'\r' &&
            start < text.size() &&
            text[start] == L'\n')
        {
            ++start;
        }
    }

    return roots;
}

class FileSearchPlugin;

class SearchItem final : public IPluginItem
{
public:
    const wchar_t* GetItemName() const override
    {
        return L"File Search";
    }

    const wchar_t* GetItemId() const override
    {
        return L"FileSearchItem";
    }

    const wchar_t* GetItemLableText() const override
    {
        return L"Search";
    }

    const wchar_t* GetItemValueText() const override
    {
        return L"Ctrl+Space";
    }

    const wchar_t* GetItemValueSampleText() const override
    {
        return L"Ctrl+Space";
    }

    int OnMouseEvent(
        MouseEventType type,
        int,
        int,
        void*,
        int) override;
};

class FileSearchPlugin final : public ITMPlugin
{
public:
    FileSearchPlugin() = default;

    ~FileSearchPlugin() override
    {
        StopSearchWorker();

        if (m_searchWindow && IsWindow(m_searchWindow))
            DestroyWindow(m_searchWindow);

        if (m_mainWindow && IsWindow(m_mainWindow))
        {
            UnregisterHotKey(m_mainWindow, HOTKEY_ID);

            if (m_subclassInstalled)
            {
                RemoveWindowSubclass(
                    m_mainWindow,
                    MainSubclassProc,
                    reinterpret_cast<UINT_PTR>(this));
            }
        }

        if (m_searchClassRegistered)
            UnregisterClassW(SEARCH_CLASS, GetPluginModule());

        if (m_settingsClassRegistered)
            UnregisterClassW(SETTINGS_CLASS, GetPluginModule());
    }

    IPluginItem* GetItem(int index) override
    {
        return index == 0 ? &m_item : nullptr;
    }

    void DataRequired() override
    {
    }

    OptionReturn ShowOptionsDialog(void* parent) override
    {
        return ShowSettings(static_cast<HWND>(parent))
            ? OR_OPTION_CHANGED
            : OR_OPTION_UNCHANGED;
    }

    const wchar_t* GetInfo(PluginInfoIndex index) override
    {
        switch (index)
        {
        case TMI_NAME:
            return L"File Search";

        case TMI_DESCRIPTION:
            return L"Direct file search without an index";

        case TMI_AUTHOR:
            return L"TrafficMonitor File Search";

        case TMI_COPYRIGHT:
            return L"Open source";

        case TMI_VERSION:
            return L"1.1.0";

        case TMI_URL:
            return L"https://github.com/tahaamighi/TrafficMonitor-FileSearch";

        default:
            return L"";
        }
    }

    int GetCommandCount() override
    {
        return 2;
    }

    const wchar_t* GetCommandName(int index) override
    {
        if (index == 0)
            return L"Open File Search";

        if (index == 1)
            return L"Settings...";

        return nullptr;
    }

    void OnPluginCommand(int index, void*, void*) override
    {
        if (index == 0)
            OpenSearchWindow();
        else if (index == 1)
            ShowSettings(m_mainWindow);
    }

    void OnInitialize(ITrafficMonitor* app) override
    {
        // Keep startup initialization minimal.
        m_app = app;

        if (!m_app)
            return;

        m_mainWindow =
            static_cast<HWND>(m_app->GetMainWindowHwnd());

        if (!m_mainWindow || !IsWindow(m_mainWindow))
            return;

        INITCOMMONCONTROLSEX controls{};
        controls.dwSize = sizeof(controls);
        controls.dwICC = ICC_WIN95_CLASSES;

        InitCommonControlsEx(&controls);

        m_subclassInstalled = SetWindowSubclass(
            m_mainWindow,
            MainSubclassProc,
            reinterpret_cast<UINT_PTR>(this),
            reinterpret_cast<DWORD_PTR>(this)) != FALSE;

        if (!m_subclassInstalled)
        {
            m_mainWindow = nullptr;
            return;
        }

        if (!RegisterHotKey(
            m_mainWindow,
            HOTKEY_ID,
            MOD_CONTROL | MOD_NOREPEAT,
            VK_SPACE))
        {
            m_app->ShowNotifyMessage(
                L"File Search: Ctrl+Space could not be registered.");
        }
    }

    void OpenSearchWindow()
    {
        if (!m_mainWindow || !IsWindow(m_mainWindow))
            return;

        if (m_searchWindow && IsWindow(m_searchWindow))
        {
            ShowWindow(m_searchWindow, SW_RESTORE);
            SetForegroundWindow(m_searchWindow);

            if (m_searchEdit)
                SetFocus(m_searchEdit);

            return;
        }

        LoadSettings();

        if (!RegisterSearchClass())
            return;

        HINSTANCE instance = GetPluginModule();

        HWND window = CreateWindowExW(
            WS_EX_APPWINDOW,
            SEARCH_CLASS,
            L"File Search",
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            740,
            500,
            m_mainWindow,
            nullptr,
            instance,
            this);

        if (!window)
            return;

        m_searchWindow = window;

        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
        SetForegroundWindow(window);

        if (m_searchEdit)
            SetFocus(m_searchEdit);
    }

    void SetSearchControls(HWND window, HWND edit, HWND list)
    {
        m_searchWindow = window;
        m_searchEdit = edit;
        m_resultsList = list;
    }

    HWND SearchEdit() const
    {
        return m_searchEdit;
    }

    HWND ResultsList() const
    {
        return m_resultsList;
    }

    void StartSearch(const std::wstring& query)
    {
        StopSearchWorker();

        if (query.empty() || !m_searchWindow)
        {
            if (m_resultsList)
                SendMessageW(m_resultsList, LB_RESETCONTENT, 0, 0);

            return;
        }

        const HWND target = m_searchWindow;
        const auto roots = m_roots;
        const auto cancel =
            std::make_shared<std::atomic_bool>(false);

        m_cancel = cancel;

        const std::wstring needle = ToLower(query);

        m_worker = std::thread(
            [target, roots, needle, cancel]()
            {
                auto results =
                    std::make_unique<std::vector<std::wstring>>();

                for (const auto& root : roots)
                {
                    if (cancel->load())
                        break;

                    std::error_code ec;

                    fs::recursive_directory_iterator it(
                        fs::path(root),
                        fs::directory_options::skip_permission_denied,
                        ec);

                    fs::recursive_directory_iterator end;

                    while (it != end && !cancel->load())
                    {
                        std::error_code itemError;

                        if (it->is_regular_file(itemError))
                        {
                            const std::wstring filename =
                                it->path().filename().wstring();

                            if (ToLower(filename).find(needle)
                                != std::wstring::npos)
                            {
                                results->push_back(
                                    it->path().wstring());

                                if (results->size() >= MAX_RESULTS)
                                    break;
                            }
                        }

                        it.increment(ec);

                        if (ec)
                            ec.clear();
                    }

                    if (results->size() >= MAX_RESULTS)
                        break;
                }

                if (cancel->load())
                    return;

                auto* payload = results.release();

                if (!PostMessageW(
                    target,
                    WM_SEARCH_RESULTS,
                    0,
                    reinterpret_cast<LPARAM>(payload)))
                {
                    delete payload;
                }
            });
    }

    void StopSearchWorker()
    {
        if (m_cancel)
            m_cancel->store(true);

        if (m_worker.joinable())
            m_worker.join();

        m_cancel.reset();
    }

    bool ShowSettings(HWND parent)
    {
        LoadSettings();

        if (!RegisterSettingsClass())
            return false;

        HWND window = CreateWindowExW(
            WS_EX_DLGMODALFRAME,
            SETTINGS_CLASS,
            L"File Search Settings",
            WS_CAPTION | WS_SYSMENU,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            570,
            360,
            parent,
            nullptr,
            GetPluginModule(),
            this);

        if (!window)
            return false;

        m_settingsChanged = false;

        const bool parentWasEnabled =
            parent && IsWindow(parent) &&
            IsWindowEnabled(parent);

        if (parentWasEnabled)
            EnableWindow(parent, FALSE);

        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);

        MSG msg{};

        while (IsWindow(window))
        {
            const BOOL result =
                GetMessageW(&msg, nullptr, 0, 0);

            if (result <= 0)
                break;

            if (!IsDialogMessageW(window, &msg))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        if (parentWasEnabled && IsWindow(parent))
        {
            EnableWindow(parent, TRUE);
            SetForegroundWindow(parent);
        }

        return m_settingsChanged;
    }

    void SaveSettings(const std::wstring& rootsText)
    {
        m_roots = SplitRoots(rootsText);

        if (m_roots.empty())
        {
            const std::wstring profile = GetUserProfile();

            if (!profile.empty())
                m_roots.push_back(profile);
        }

        if (!m_configFile.empty())
        {
            WritePrivateProfileStringW(
                L"Search",
                L"Roots",
                rootsText.c_str(),
                m_configFile.c_str());
        }

        m_settingsChanged = true;
    }

    std::wstring RootsText() const
    {
        std::wstring result;

        for (const auto& root : m_roots)
        {
            result += root;
            result += L"\r\n";
        }

        return result;
    }

    static LRESULT CALLBACK MainSubclassProc(
        HWND hwnd,
        UINT message,
        WPARAM wParam,
        LPARAM lParam,
        UINT_PTR,
        DWORD_PTR refData)
    {
        auto* self =
            reinterpret_cast<FileSearchPlugin*>(refData);

        if (!self)
            return DefSubclassProc(hwnd, message, wParam, lParam);

        if (message == WM_HOTKEY && wParam == HOTKEY_ID)
        {
            self->OpenSearchWindow();
            return 0;
        }

        if (message == WM_NCDESTROY)
        {
            UnregisterHotKey(hwnd, HOTKEY_ID);

            RemoveWindowSubclass(
                hwnd,
                MainSubclassProc,
                reinterpret_cast<UINT_PTR>(self));

            self->m_subclassInstalled = false;
            self->m_mainWindow = nullptr;
        }

        return DefSubclassProc(hwnd, message, wParam, lParam);
    }

    static LRESULT CALLBACK SearchWndProc(
        HWND hwnd,
        UINT message,
        WPARAM wParam,
        LPARAM lParam)
    {
        auto* self =
            reinterpret_cast<FileSearchPlugin*>(
                GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        if (message == WM_NCCREATE)
        {
            auto* cs =
                reinterpret_cast<CREATESTRUCTW*>(lParam);

            self = static_cast<FileSearchPlugin*>(
                cs->lpCreateParams);

            if (!self)
                return FALSE;

            SetWindowLongPtrW(
                hwnd,
                GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(self));
        }

        if (!self)
            return DefWindowProcW(hwnd, message, wParam, lParam);

        switch (message)
        {
        case WM_CREATE:
        {
            HINSTANCE instance = GetPluginModule();

            HWND edit = CreateWindowExW(
                WS_EX_CLIENTEDGE,
                L"EDIT",
                L"",
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                12, 12, 700, 30,
                hwnd,
                reinterpret_cast<HMENU>(ID_SEARCH_EDIT),
                instance,
                nullptr);

            HWND list = CreateWindowExW(
                WS_EX_CLIENTEDGE,
                L"LISTBOX",
                L"",
                WS_CHILD | WS_VISIBLE |
                WS_VSCROLL |
                LBS_NOTIFY |
                LBS_NOINTEGRALHEIGHT,
                12, 52, 700, 390,
                hwnd,
                reinterpret_cast<HMENU>(ID_RESULTS_LIST),
                instance,
                nullptr);

            if (!edit || !list)
                return -1;

            self->SetSearchControls(hwnd, edit, list);

            SendMessageW(edit, EM_SETLIMITTEXT, 512, 0);

            return 0;
        }

        case WM_SIZE:
        {
            const int width = LOWORD(lParam);
            const int height = HIWORD(lParam);

            if (self->SearchEdit())
                MoveWindow(self->SearchEdit(), 12, 12,
                    width - 24, 30, TRUE);

            if (self->ResultsList())
                MoveWindow(self->ResultsList(), 12, 52,
                    width - 24, height - 64, TRUE);

            return 0;
        }

        case WM_COMMAND:
        {
            if (LOWORD(wParam) == ID_SEARCH_EDIT &&
                HIWORD(wParam) == EN_CHANGE)
            {
                KillTimer(hwnd, SEARCH_TIMER);
                SetTimer(hwnd, SEARCH_TIMER, 350, nullptr);
                return 0;
            }

            if (LOWORD(wParam) == ID_RESULTS_LIST &&
                HIWORD(wParam) == LBN_DBLCLK)
            {
                const LRESULT index = SendMessageW(
                    self->ResultsList(), LB_GETCURSEL, 0, 0);

                if (index != LB_ERR)
                {
                    const LRESULT length = SendMessageW(
                        self->ResultsList(), LB_GETTEXTLEN,
                        index, 0);

                    if (length != LB_ERR && length >= 0)
                    {
                        std::wstring path(
                            static_cast<size_t>(length) + 1, L'\0');

                        SendMessageW(
                            self->ResultsList(),
                            LB_GETTEXT,
                            index,
                            reinterpret_cast<LPARAM>(path.data()));

                        path.resize(static_cast<size_t>(length));

                        ShellExecuteW(
                            hwnd, L"open", path.c_str(),
                            nullptr, nullptr, SW_SHOWNORMAL);
                    }
                }

                return 0;
            }

            break;
        }

        case WM_TIMER:
        {
            if (wParam == SEARCH_TIMER)
            {
                KillTimer(hwnd, SEARCH_TIMER);

                wchar_t query[513]{};

                GetWindowTextW(
                    self->SearchEdit(), query, 513);

                self->StartSearch(query);
                return 0;
            }

            break;
        }

        case WM_SEARCH_RESULTS:
        {
            std::unique_ptr<std::vector<std::wstring>> results(
                reinterpret_cast<std::vector<std::wstring>*>(lParam));

            if (results && self->ResultsList())
            {
                SendMessageW(
                    self->ResultsList(), LB_RESETCONTENT, 0, 0);

                for (const auto& path : *results)
                {
                    SendMessageW(
                        self->ResultsList(),
                        LB_ADDSTRING,
                        0,
                        reinterpret_cast<LPARAM>(path.c_str()));
                }
            }

            return 0;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd, SEARCH_TIMER);
            self->StopSearchWorker();
            self->SetSearchControls(nullptr, nullptr, nullptr);
            return 0;

        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (self->m_searchWindow == hwnd)
                self->m_searchWindow = nullptr;
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }

        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    static LRESULT CALLBACK SettingsWndProc(
        HWND hwnd,
        UINT message,
        WPARAM wParam,
        LPARAM lParam)
    {
        auto* self =
            reinterpret_cast<FileSearchPlugin*>(
                GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        if (message == WM_NCCREATE)
        {
            auto* cs =
                reinterpret_cast<CREATESTRUCTW*>(lParam);

            self = static_cast<FileSearchPlugin*>(
                cs->lpCreateParams);

            if (!self)
                return FALSE;

            SetWindowLongPtrW(
                hwnd,
                GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(self));
        }

        if (!self)
            return DefWindowProcW(hwnd, message, wParam, lParam);

        switch (message)
        {
        case WM_CREATE:
        {
            HINSTANCE instance = GetPluginModule();

            CreateWindowExW(
                0, L"STATIC",
                L"Search folders (one folder per line):",
                WS_CHILD | WS_VISIBLE,
                14, 14, 520, 22,
                hwnd, nullptr, instance, nullptr);

            HWND edit = CreateWindowExW(
                WS_EX_CLIENTEDGE,
                L"EDIT",
                self->RootsText().c_str(),
                WS_CHILD | WS_VISIBLE |
                WS_VSCROLL |
                ES_MULTILINE |
                ES_AUTOVSCROLL,
                14, 42, 525, 210,
                hwnd,
                reinterpret_cast<HMENU>(ID_SETTINGS_ROOTS),
                instance,
                nullptr);

            if (!edit)
                return -1;

            SendMessageW(edit, EM_SETLIMITTEXT, 32767, 0);

            CreateWindowExW(
                0, L"BUTTON", L"Save",
                WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                350, 270, 88, 30,
                hwnd,
                reinterpret_cast<HMENU>(ID_SETTINGS_SAVE),
                instance,
                nullptr);

            CreateWindowExW(
                0, L"BUTTON", L"Cancel",
                WS_CHILD | WS_VISIBLE,
                451, 270, 88, 30,
                hwnd,
                reinterpret_cast<HMENU>(ID_SETTINGS_CANCEL),
                instance,
                nullptr);

            return 0;
        }

        case WM_COMMAND:
            if (LOWORD(wParam) == ID_SETTINGS_SAVE)
            {
                std::vector<wchar_t> buffer(32768, L'\0');

                GetDlgItemTextW(
                    hwnd,
                    ID_SETTINGS_ROOTS,
                    buffer.data(),
                    static_cast<int>(buffer.size()));

                self->SaveSettings(buffer.data());
                DestroyWindow(hwnd);
                return 0;
            }

            if (LOWORD(wParam) == ID_SETTINGS_CANCEL)
            {
                self->m_settingsChanged = false;
                DestroyWindow(hwnd);
                return 0;
            }

            break;

        case WM_CLOSE:
            self->m_settingsChanged = false;
            DestroyWindow(hwnd);
            return 0;

        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }

        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

private:
    bool RegisterSearchClass()
    {
        if (m_searchClassRegistered)
            return true;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SearchWndProc;
        wc.hInstance = GetPluginModule();
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground =
            reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = SEARCH_CLASS;

        if (!RegisterClassExW(&wc))
        {
            if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                return false;
        }

        m_searchClassRegistered = true;
        return true;
    }

    bool RegisterSettingsClass()
    {
        if (m_settingsClassRegistered)
            return true;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProc;
        wc.hInstance = GetPluginModule();
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground =
            reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = SETTINGS_CLASS;

        if (!RegisterClassExW(&wc))
        {
            if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                return false;
        }

        m_settingsClassRegistered = true;
        return true;
    }

    void LoadSettings()
    {
        if (m_settingsLoaded)
            return;

        m_settingsLoaded = true;
        m_roots.clear();

        if (m_app)
        {
            const wchar_t* dir = m_app->GetPluginConfigDir();

            if (dir && *dir)
            {
                std::error_code ec;
                fs::path directory(dir);

                fs::create_directories(directory, ec);

                m_configFile =
                    (directory / L"FileSearch.ini").wstring();
            }
        }

        wchar_t buffer[32768]{};

        if (!m_configFile.empty())
        {
            GetPrivateProfileStringW(
                L"Search",
                L"Roots",
                L"",
                buffer,
                static_cast<DWORD>(32768),
                m_configFile.c_str());
        }

        m_roots = SplitRoots(buffer);

        if (m_roots.empty())
        {
            const std::wstring profile = GetUserProfile();

            if (!profile.empty())
                m_roots.push_back(profile);
        }
    }

    SearchItem m_item;

    ITrafficMonitor* m_app = nullptr;

    HWND m_mainWindow = nullptr;
    HWND m_searchWindow = nullptr;
    HWND m_searchEdit = nullptr;
    HWND m_resultsList = nullptr;

    std::wstring m_configFile;
    std::vector<std::wstring> m_roots;

    std::thread m_worker;
    std::shared_ptr<std::atomic_bool> m_cancel;

    bool m_settingsChanged = false;
    bool m_settingsLoaded = false;
    bool m_subclassInstalled = false;
    bool m_searchClassRegistered = false;
    bool m_settingsClassRegistered = false;

    friend class SearchItem;
};

FileSearchPlugin g_plugin;

int SearchItem::OnMouseEvent(
    MouseEventType type,
    int,
    int,
    void*,
    int)
{
    if (type == MT_LCLICKED)
    {
        g_plugin.OpenSearchWindow();
        return 1;
    }

    if (type == MT_DBCLICKED)
        return 1;

    return 0;
}

} // namespace

extern "C" __declspec(dllexport)
ITMPlugin* TMPluginGetInstance()
{
    return &g_plugin;
}
