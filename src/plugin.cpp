```cpp
#define NOMINMAX

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>
#include <cwctype>
#include <system_error>

#include "PluginInterface.h"

namespace fs = std::filesystem;

namespace
{
    constexpr UINT HOTKEY_ID = 0x4653;
    constexpr UINT WM_SEARCH_RESULTS = WM_APP + 41;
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
            [](wchar_t c) {
                return static_cast<wchar_t>(std::towlower(c));
            });
        return value;
    }

    std::wstring GetUserProfile()
    {
        PWSTR value = nullptr;
        std::wstring result;

        if (SUCCEEDED(SHGetKnownFolderPath(
            FOLDERID_Profile, 0, nullptr, &value)) && value)
        {
            result = value;
            CoTaskMemFree(value);
        }

        if (result.empty())
        {
            wchar_t buffer[MAX_PATH]{};
            DWORD length = GetEnvironmentVariableW(
                L"USERPROFILE", buffer, MAX_PATH);

            if (length && length < MAX_PATH)
                result = buffer;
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

            if (start < text.size() &&
                text[end] == L'\r' &&
                text[start] == L'\n')
            {
                ++start;
            }
        }

        return roots;
    }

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
        ~FileSearchPlugin()
        {
            StopSearchWorker();

            if (m_searchWindow && IsWindow(m_searchWindow))
                DestroyWindow(m_searchWindow);

            if (m_mainWindow)
            {
                UnregisterHotKey(m_mainWindow, HOTKEY_ID);

                RemoveWindowSubclass(
                    m_mainWindow,
                    MainSubclassProc,
                    reinterpret_cast<UINT_PTR>(this));
            }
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
                return L"1.0.0";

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
            m_app = app;
            LoadSettings();

            m_mainWindow = app
                ? static_cast<HWND>(app->GetMainWindowHwnd())
                : nullptr;

            if (!m_mainWindow)
                return;

            SetWindowSubclass(
                m_mainWindow,
                MainSubclassProc,
                reinterpret_cast<UINT_PTR>(this),
                reinterpret_cast<DWORD_PTR>(this));

            if (!RegisterHotKey(
                m_mainWindow,
                HOTKEY_ID,
                MOD_CONTROL | MOD_NOREPEAT,
                VK_SPACE))
            {
                if (m_app)
                {
                    m_app->ShowNotifyMessage(
                        L"File Search: Ctrl+Space is already in use.");
                }
            }
        }

        void OpenSearchWindow()
        {
            if (!m_mainWindow)
                return;

            if (m_searchWindow && IsWindow(m_searchWindow))
            {
                ShowWindow(m_searchWindow, SW_SHOW);
                SetForegroundWindow(m_searchWindow);
                SetFocus(m_searchEdit);
                return;
            }

            HINSTANCE instance = GetModuleHandleW(nullptr);

            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = SearchWndProc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground =
                reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
            wc.lpszClassName = L"TM_FileSearch_Window";

            RegisterClassExW(&wc);

            m_searchWindow = CreateWindowExW(
                WS_EX_TOOLWINDOW,
                wc.lpszClassName,
                L"File Search",
                WS_OVERLAPPEDWINDOW,
                CW_USEDEFAULT,
                CW_USEDEFAULT,
                720,
                470,
                m_mainWindow,
                nullptr,
                instance,
                this);

            if (m_searchWindow)
            {
                ShowWindow(m_searchWindow, SW_SHOW);
                SetForegroundWindow(m_searchWindow);
                SetFocus(m_searchEdit);
            }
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
                    SendMessageW(
                        m_resultsList,
                        LB_RESETCONTENT,
                        0,
                        0);

                return;
            }

            HWND target = m_searchWindow;
            auto roots = m_roots;

            auto cancel =
                std::make_shared<std::atomic_bool>(false);

            m_cancel = cancel;

            std::wstring needle = ToLower(query);

            m_worker = std::thread(
                [target, roots, needle, cancel]()
                {
                    auto* results =
                        new std::vector<std::wstring>();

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
                                std::wstring filename =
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

                    if (!cancel->load())
                    {
                        if (PostMessageW(
                            target,
                            WM_SEARCH_RESULTS,
                            0,
                            reinterpret_cast<LPARAM>(results)))
                        {
                            results = nullptr;
                        }
                    }

                    delete results;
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
            HINSTANCE instance = GetModuleHandleW(nullptr);

            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = SettingsWndProc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground =
                reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
            wc.lpszClassName = L"TM_FileSearch_Settings";

            RegisterClassExW(&wc);

            HWND window = CreateWindowExW(
                WS_EX_DLGMODALFRAME,
                wc.lpszClassName,
                L"File Search Settings",
                WS_CAPTION | WS_SYSMENU,
                CW_USEDEFAULT,
                CW_USEDEFAULT,
                570,
                360,
                parent,
                nullptr,
                instance,
                this);

            if (!window)
                return false;

            m_settingsChanged = false;

            if (parent)
                EnableWindow(parent, FALSE);

            ShowWindow(window, SW_SHOW);
            UpdateWindow(window);

            MSG msg{};

            while (IsWindow(window) &&
                GetMessageW(&msg, nullptr, 0, 0) > 0)
            {
                if (!IsDialogMessageW(window, &msg))
                {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }

            if (parent && IsWindow(parent))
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
                std::wstring profile = GetUserProfile();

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

                self->m_mainWindow = nullptr;
            }

            return DefSubclassProc(
                hwnd, message, wParam, lParam);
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

                SetWindowLongPtrW(
                    hwnd,
                    GWLP_USERDATA,
                    reinterpret_cast<LONG_PTR>(self));
            }

            switch (message)
            {
            case WM_CREATE:
            {
                HWND edit = CreateWindowExW(
                    WS_EX_CLIENTEDGE,
                    L"EDIT",
                    L"",
                    WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                    12, 12, 680, 30,
                    hwnd,
                    reinterpret_cast<HMENU>(ID_SEARCH_EDIT),
                    GetModuleHandleW(nullptr),
                    nullptr);

                HWND list = CreateWindowExW(
                    WS_EX_CLIENTEDGE,
                    L"LISTBOX",
                    L"",
                    WS_CHILD | WS_VISIBLE |
                    WS_VSCROLL |
                    LBS_NOTIFY |
                    LBS_NOINTEGRALHEIGHT,
                    12, 52, 680, 350,
                    hwnd,
                    reinterpret_cast<HMENU>(ID_RESULTS_LIST),
                    GetModuleHandleW(nullptr),
                    nullptr);

                self->SetSearchControls(hwnd, edit, list);

                SendMessageW(edit, EM_SETLIMITTEXT, 512, 0);

                SetTimer(hwnd, SEARCH_TIMER, 300, nullptr);

                return 0;
            }

            case WM_SIZE:
            {
                int width = LOWORD(lParam);
                int height = HIWORD(lParam);

                if (self->SearchEdit())
                {
                    MoveWindow(
                        self->SearchEdit(),
                        12, 12,
                        width - 24, 30,
                        TRUE);
                }

                if (self->ResultsList())
                {
                    MoveWindow(
                        self->ResultsList(),
                        12, 52,
                        width - 24,
                        height - 64,
                        TRUE);
                }

                return 0;
            }

            case WM_COMMAND:
            {
                if (LOWORD(wParam) == ID_SEARCH_EDIT &&
                    HIWORD(wParam) == EN_CHANGE)
                {
                    KillTimer(hwnd, SEARCH_TIMER);
                    SetTimer(hwnd, SEARCH_TIMER, 300, nullptr);
                    return 0;
                }

                if (LOWORD(wParam) == ID_RESULTS_LIST &&
                    HIWORD(wParam) == LBN_DBLCLK)
                {
                    LRESULT index = SendMessageW(
                        self->ResultsList(),
                        LB_GETCURSEL,
                        0,
                        0);

                    if (index != LB_ERR)
                    {
                        LRESULT length = SendMessageW(
                            self->ResultsList(),
                            LB_GETTEXTLEN,
                            index,
                            0);

                        std::wstring path(
                            static_cast<size_t>(length) + 1,
                            L'\0');

                        SendMessageW(
                            self->ResultsList(),
                            LB_GETTEXT,
                            index,
                            reinterpret_cast<LPARAM>(path.data()));

                        path.resize(static_cast<size_t>(length));

                        ShellExecuteW(
                            hwnd,
                            L"open",
                            path.c_str(),
                            nullptr,
                            nullptr,
                            SW_SHOWNORMAL);
                    }

                    return 0;
                }

                break;
            }

            case WM_TIMER:
            {
                if (wParam == SEARCH_TIMER && self)
                {
                    wchar_t query[513]{};

                    GetWindowTextW(
                        self->SearchEdit(),
                        query,
                        513);

                    self->StartSearch(query);
                    return 0;
                }

                break;
            }

            case WM_SEARCH_RESULTS:
            {
                std::unique_ptr<std::vector<std::wstring>> results(
                    reinterpret_cast<std::vector<std::wstring>*>(lParam));

                if (self && self->ResultsList())
                {
                    SendMessageW(
                        self->ResultsList(),
                        LB_RESETCONTENT,
                        0,
                        0);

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
                if (self)
                {
                    KillTimer(hwnd, SEARCH_TIMER);
                    self->StopSearchWorker();
                    self->SetSearchControls(nullptr, nullptr, nullptr);
                }

                return 0;
            }

            return DefWindowProcW(
                hwnd, message, wParam, lParam);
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

                SetWindowLongPtrW(
                    hwnd,
                    GWLP_USERDATA,
                    reinterpret_cast<LONG_PTR>(self));
            }

            switch (message)
            {
            case WM_CREATE:
            {
                CreateWindowExW(
                    0,
                    L"STATIC",
                    L"Search folders (one folder per line):",
                    WS_CHILD | WS_VISIBLE,
                    14, 14, 520, 22,
                    hwnd,
                    nullptr,
                    GetModuleHandleW(nullptr),
                    nullptr);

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
                    GetModuleHandleW(nullptr),
                    nullptr);

                SendMessageW(edit, EM_SETLIMITTEXT, 32767, 0);

                CreateWindowExW(
                    0,
                    L"BUTTON",
                    L"Save",
                    WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                    350, 270, 88, 30,
                    hwnd,
                    reinterpret_cast<HMENU>(ID_SETTINGS_SAVE),
                    GetModuleHandleW(nullptr),
                    nullptr);

                CreateWindowExW(
                    0,
                    L"BUTTON",
                    L"Cancel",
                    WS_CHILD | WS_VISIBLE,
                    451, 270, 88, 30,
                    hwnd,
                    reinterpret_cast<HMENU>(ID_SETTINGS_CANCEL),
                    GetModuleHandleW(nullptr),
                    nullptr);

                return 0;
            }

            case WM_COMMAND:
            {
                if (LOWORD(wParam) == ID_SETTINGS_SAVE)
                {
                    wchar_t buffer[32768]{};

                    GetDlgItemTextW(
                        hwnd,
                        ID_SETTINGS_ROOTS,
                        buffer,
                        32768);

                    self->SaveSettings(buffer);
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
            }

            case WM_CLOSE:
                self->m_settingsChanged = false;
                DestroyWindow(hwnd);
                return 0;
            }

            return DefWindowProcW(
                hwnd, message, wParam, lParam);
        }

    private:
        void LoadSettings()
        {
            m_roots.clear();

            if (m_app)
            {
                const wchar_t* dir =
                    m_app->GetPluginConfigDir();

                if (dir && *dir)
                {
                    m_configFile = dir;

                    if (m_configFile.back() != L'\\')
                        m_configFile += L'\\';

                    CreateDirectoryW(
                        m_configFile.c_str(),
                        nullptr);

                    m_configFile += L"FileSearch.ini";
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
                    32768,
                    m_configFile.c_str());
            }

            m_roots = SplitRoots(buffer);

            if (m_roots.empty())
            {
                std::wstring profile = GetUserProfile();

                if (!profile.empty())
                    m_roots.push_back(profile);
            }

            m_settingsChanged = false;
        }

        SearchItem m_item;

        ITrafficMonitor* m_app{};

        HWND m_mainWindow{};
        HWND m_searchWindow{};
        HWND m_searchEdit{};
        HWND m_resultsList{};

        std::wstring m_configFile;
        std::vector<std::wstring> m_roots;

        std::thread m_worker;
        std::shared_ptr<std::atomic_bool> m_cancel;

        bool m_settingsChanged{ false };

        friend class SearchItem;
    };

    // Singleton instance
    FileSearchPlugin g_plugin;

    int SearchItem::OnMouseEvent(
        MouseEventType type,
        int,
        int,
        void*,
        int)
    {
        if (type == MT_LCLICKED || type == MT_DBCLICKED)
        {
            g_plugin.OpenSearchWindow();
            return 1;
        }

        return 0;
    }
}

// TrafficMonitor plugin entry point
extern "C" __declspec(dllexport)
ITMPlugin* TMPluginGetInstance()
{
    return &g_plugin;
}
```
