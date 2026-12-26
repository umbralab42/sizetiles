#include "shellops.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

bool isElevated() {
    HANDLE tok;
    TOKEN_ELEVATION e{};
    DWORD n;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    GetTokenInformation(tok, TokenElevation, &e, sizeof e, &n);
    CloseHandle(tok);
    return e.TokenIsElevated != 0;
}

// "D:\" inside quotes would end with an escaped quote, so double the final backslash.
static std::wstring quoted(const std::wstring& s) {
    return L"\"" + s + (!s.empty() && s.back() == L'\\' ? L"\\\"" : L"\"");
}

bool restartElevated(HWND w, const std::wstring& target) {
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    std::wstring args = target.empty() ? L"" : quoted(target);
    return (INT_PTR)ShellExecuteW(w, L"runas", exe, args.c_str(), nullptr, SW_SHOWNORMAL) > 32;
}

void openItem(HWND w, const std::wstring& path) {
    // Impossible in a normal name, but a crafted disk could use it to inject arguments.
    if (path.find(L'"') != std::wstring::npos) return;
    // Going through Explorer keeps the opened program from inheriting administrator rights.
    wchar_t explorer[MAX_PATH + 16];
    UINT n = GetWindowsDirectoryW(explorer, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    wcscat_s(explorer, L"\\explorer.exe");
    if (isElevated()) ShellExecuteW(w, nullptr, explorer, quoted(path).c_str(), nullptr, SW_SHOWNORMAL);
    else ShellExecuteW(w, nullptr, path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void revealItem(HWND, const std::wstring& path) {
    PIDLIST_ABSOLUTE id = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &id, 0, nullptr))) return;
    SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
    CoTaskMemFree(id);
}

void copyText(HWND w, const std::wstring& s) {
    if (!OpenClipboard(w)) return;
    EmptyClipboard();
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        memcpy(GlobalLock(g), s.c_str(), bytes);
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

bool pickFolder(HWND w, std::wstring& out) {
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    bool ok = false;
    IShellItem* it = nullptr;
    if (SUCCEEDED(d->Show(w)) && SUCCEEDED(d->GetResult(&it))) {
        PWSTR p = nullptr;
        if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
            out = p;
            CoTaskMemFree(p);
            ok = true;
        }
        it->Release();
    }
    d->Release();
    return ok;
}

namespace {
// Vetoes the operation whenever the shell is not going to use the Recycle Bin.
struct RecycleOnly : IFileOperationProgressSink {
    HRESULT __stdcall QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == IID_IFileOperationProgressSink) {
            *p = this;
            return S_OK;
        }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    // Lives on the stack for the duration of one operation.
    ULONG __stdcall AddRef() override { return 1; }
    ULONG __stdcall Release() override { return 1; }
    HRESULT __stdcall PreDeleteItem(DWORD flags, IShellItem*) override { return flags & TSF_DELETE_RECYCLE_IF_POSSIBLE ? S_OK : E_ABORT; }
    HRESULT __stdcall PostDeleteItem(DWORD, IShellItem*, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall StartOperations() override { return S_OK; }
    HRESULT __stdcall FinishOperations(HRESULT) override { return S_OK; }
    HRESULT __stdcall PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT __stdcall ResetTimer() override { return S_OK; }
    HRESULT __stdcall PauseTimer() override { return S_OK; }
    HRESULT __stdcall ResumeTimer() override { return S_OK; }
};
}

bool recycleItem(HWND w, const std::wstring& path) {
    IFileOperation* op = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return false;
    RecycleOnly sink;
    IShellItem* it = nullptr;
    op->SetOwnerWindow(w);
    // WANTNUKEWARNING: if an item turns out not to fit the bin, Windows asks instead of erasing it.
    HRESULT hr = op->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING);
    if (SUCCEEDED(hr)) hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&it));
    if (SUCCEEDED(hr)) hr = op->DeleteItem(it, &sink);
    if (SUCCEEDED(hr)) hr = op->PerformOperations();
    if (it) it->Release();
    op->Release();
    return SUCCEEDED(hr) && GetFileAttributesW((L"\\\\?\\" + path).c_str()) == INVALID_FILE_ATTRIBUTES;
}
