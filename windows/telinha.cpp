// App do Windows: janela com a interface em HTML (windows/ui.html, embutida
// como recurso e mostrada num WebView2), ícone perto do relógio e o processo
// telinha.exe. A interface manda "comando\targ..." e recebe eventos JSON; o
// telinha.exe recebe comandos pelo stdin e responde com eventos "@..." na saída.
#ifndef UNICODE
#define UNICODE
#endif
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <wrl.h>
#include <WebView2.h>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

// Versão deste build (windows/build-ui.cmd passa a do Cargo.toml).
#ifndef TELINHA_VERSION
#define TELINHA_VERSION "0.0.0"
#endif
static const char* const repoReleases = "/repos/BrunoMano2004/telinha/releases/latest";

enum { ID_OPEN = 101, ID_START, ID_STOP, ID_COPY, ID_EXIT, WM_TRAY = WM_APP + 1, WM_LINE, WM_JSON, WM_INSTALL };
static HWND window;
static HANDLE child, inputPipe, job, wakeEvent;
static std::thread reader;
static std::wstring folder, link, iniPath;
// Jam: a página com as telas dos outros (sem a sua), vinda do evento @jam.
static std::wstring jamWatch;
// Pedido do botão "Compartilhar minha tela" da página (link telinha://),
// esperando a pessoa confirmar na janela: link da jam e id daquele navegador.
static std::wstring pendingJoinLink, pendingJoinViewer;
// Pedidos para entrar na jam já avisados (balão perto do relógio).
static std::set<std::wstring> seenRequests;
// Identifica o WM_COPYDATA que repassa um link telinha:// à janela já aberta.
static const ULONG_PTR copyJoinUrl = 0x544C4E48;
static std::vector<HMONITOR> monitors;
static int primaryMonitor = 0;
static NOTIFYICONDATAW tray = {};
static bool quitting = false;
static std::mutex linesMutex;
static std::vector<std::wstring> lines;
static ComPtr<ICoreWebView2Controller> controller;
static ComPtr<ICoreWebView2> webview;
static HBRUSH background;
// Últimos eventos do telinha, reenviados se a interface recarregar.
static std::wstring lastViewers = L"[]", lastBlocked = L"[]", lastApps = L"[]";
// Log da transmissão atual, reenviado quando a interface é recriada.
static std::vector<std::wstring> logLines;
// A interface (WebView2) só existe com a janela aberta: fechada perto do
// relógio, os processos do WebView2 terminam e a memória volta ao sistema.
static bool webviewStarting = false;
static void CreateWebView();
static void ReleaseWebView();
// Janela da jam (as telas dos outros) dentro do app: o som dela fica fora da
// transmissão (src/audio_policy.rs exclui o app e o que ele abre).
static HWND jamWindow;
static ComPtr<ICoreWebView2Controller> jamController;
static ComPtr<ICoreWebView2> jamView;
static bool jamStarting = false, jamFull = false;
static RECT jamRestore;
static void OpenJamWindow(const std::wstring& url);
static void CloseJamWindow();
static int Scale(int value, HWND hwnd);
// Escolhas de som por app (nome em minúsculas -> entra?), salvas no .ini.
static std::map<std::wstring, bool> appChoices;
// Última qualidade escolhida (para o "Iniciar" pela bandeja).
static int lastKbps = 12000, lastFps = 60;
static bool lastAuto = true;
// Mensagens para a interface vindas de outras threads (atualização).
static std::vector<std::wstring> pendingJson;
// Atualização disponível (preenchida pela verificação em segundo plano).
struct Release { std::wstring version, page, installer, checksum; };
static std::mutex updateMutex;
static Release available;
static bool downloading = false;
static std::wstring installerPath;
static void DownloadUpdate(); // definida na seção de atualização, mais abaixo

// --- Texto
static std::wstring Utf8(const std::string& text) {
    int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), NULL, 0);
    std::wstring result(size, 0);
    if (size) MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), &result[0], size);
    return result;
}
static std::string ToUtf8(const std::wstring& text) {
    int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), NULL, 0, NULL, NULL);
    std::string result(size, 0);
    if (size) WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), &result[0], size, NULL, NULL);
    return result;
}
static std::wstring Lower(std::wstring text) {
    for (auto& ch : text) ch = (wchar_t)towlower(ch);
    return text;
}
static std::vector<std::wstring> Split(const std::wstring& text, wchar_t separator) {
    std::vector<std::wstring> parts;
    size_t start = 0, end;
    while ((end = text.find(separator, start)) != std::wstring::npos) {
        parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    parts.push_back(text.substr(start));
    return parts;
}
static std::wstring JsonText(const std::wstring& text) {
    std::wstring out = L"\"";
    for (wchar_t ch : text) {
        switch (ch) {
        case L'"': out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (ch < 0x20) { wchar_t code[8]; swprintf_s(code, L"\\u%04x", (unsigned)ch); out += code; }
            else out += ch;
        }
    }
    return out + L"\"";
}
// Regras de quoting do CommandLineToArgvW (sem shell).
static std::wstring Quote(const std::wstring& value) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : value) {
        if (ch == L'\\') { ++slashes; continue; }
        if (ch == L'\"') result.append(slashes * 2 + 1, L'\\');
        else result.append(slashes, L'\\');
        slashes = 0;
        result += ch;
    }
    result.append(slashes * 2, L'\\');
    return result + L"\"";
}

// Só links da web abrem no navegador: nada vindo do telinha (ou de quem
// conversa com ele) pode abrir outro tipo de endereço ou programa.
static bool WebLink(const std::wstring& url) {
    std::wstring lower = Lower(url.substr(0, 8));
    return lower.rfind(L"http://", 0) == 0 || lower.rfind(L"https://", 0) == 0;
}

// --- Link telinha://join?link=<link da jam>&viewer=<id do navegador>
static std::wstring PercentDecode(const std::wstring& text, bool& ok) {
    std::string bytes;
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t ch = text[i];
        if (ch == L'%') {
            if (i + 2 >= text.size() || !iswxdigit(text[i + 1]) || !iswxdigit(text[i + 2])) { ok = false; return L""; }
            bytes += (char)wcstol(text.substr(i + 1, 2).c_str(), NULL, 16);
            i += 2;
        } else if (ch < 0x80) bytes += (char)ch;
        else { ok = false; return L""; }
    }
    return Utf8(bytes);
}
// Endereço (host[:porta]) do link, para mostrar na confirmação.
static std::wstring LinkHost(const std::wstring& link) {
    size_t start = link.find(L"://");
    start = start == std::wstring::npos ? 0 : start + 3;
    size_t end = link.find_first_of(L"/?#", start);
    return link.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
}
static bool ParseJoinUrl(std::wstring url, std::wstring& link, std::wstring& viewer) {
    while (!url.empty() && (url.back() == L'"' || iswspace(url.back()))) url.pop_back();
    while (!url.empty() && (url.front() == L'"' || iswspace(url.front()))) url.erase(0, 1);
    if (Lower(url.substr(0, 8)) != L"telinha:") return false;
    std::wstring rest = url.substr(8);
    while (!rest.empty() && rest.front() == L'/') rest.erase(0, 1);
    size_t question = rest.find(L'?');
    std::wstring action = rest.substr(0, question);
    while (!action.empty() && action.back() == L'/') action.pop_back();
    if (Lower(action) != L"join" || question == std::wstring::npos) return false;
    link.clear(); viewer.clear();
    bool ok = true;
    for (const auto& pair : Split(rest.substr(question + 1), L'&')) {
        size_t eq = pair.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = pair.substr(0, eq), value = PercentDecode(pair.substr(eq + 1), ok);
        if (!ok) return false;
        if (key == L"link") link = value;
        else if (key == L"viewer") viewer = value;
    }
    // Só links http(s) da jam, sem espaços nem aspas (vão como argumento do telinha.exe).
    std::wstring lower = Lower(link);
    if ((lower.rfind(L"http://", 0) != 0 && lower.rfind(L"https://", 0) != 0) || link.size() > 2048 || LinkHost(link).empty())
        return false;
    for (wchar_t ch : link) if (iswspace(ch) || iswcntrl(ch) || ch == L'"') return false;
    bool validViewer = !viewer.empty() && viewer.size() <= 64;
    for (wchar_t ch : viewer) if (!(iswalnum(ch) && ch < 0x80) && ch != L'-') validViewer = false;
    if (!validViewer) viewer.clear();
    return true;
}

// --- Preferências em %APPDATA%\Telinha\telinha.ini
static int IniInt(const wchar_t* key, int fallback) {
    return GetPrivateProfileIntW(L"geral", key, fallback, iniPath.c_str());
}
static void IniSet(const wchar_t* section, const std::wstring& key, const std::wstring& value) {
    WritePrivateProfileStringW(section, key.c_str(), value.c_str(), iniPath.c_str());
}
static std::wstring KnownDir(const wchar_t* variable) {
    wchar_t value[MAX_PATH];
    DWORD size = GetEnvironmentVariableW(variable, value, MAX_PATH);
    std::wstring dir = (size && size < MAX_PATH) ? std::wstring(value) + L"\\Telinha" : folder;
    CreateDirectoryW(dir.c_str(), NULL);
    return dir;
}
static void LoadSettings() {
    iniPath = KnownDir(L"APPDATA") + L"\\telinha.ini";
    std::vector<wchar_t> buffer(32768);
    DWORD length = GetPrivateProfileSectionW(L"apps", buffer.data(), (DWORD)buffer.size(), iniPath.c_str());
    for (const wchar_t* entry = buffer.data(); entry < buffer.data() + length && *entry; entry += wcslen(entry) + 1) {
        std::wstring line = entry;
        size_t eq = line.find(L'=');
        if (eq != std::wstring::npos && eq > 0) appChoices[Lower(line.substr(0, eq))] = line.substr(eq + 1) == L"1";
    }
    static const int kbps[] = { 3000, 6000, 12000, 20000 }, fps[] = { 30, 60, 60, 60 };
    int quality = IniInt(L"qualidade", 2);
    if (quality >= 0 && quality < 4) { lastKbps = kbps[quality]; lastFps = fps[quality]; }
    lastAuto = IniInt(L"auto", 1) != 0;
}

// --- Ponte com a interface
static void Post(const std::wstring& json) {
    if (webview) webview->PostWebMessageAsJson(json.c_str());
}
static void PostState() {
    Post(std::wstring(L"{\"type\":\"state\",\"running\":") + (child ? L"true" : L"false") +
        L",\"link\":" + JsonText(link) + L"}");
}
static void PostJoinRequest() {
    if (pendingJoinLink.empty()) return;
    Post(L"{\"type\":\"join-request\",\"link\":" + JsonText(pendingJoinLink) + L",\"host\":" + JsonText(LinkHost(pendingJoinLink)) + L"}");
}
static void PostInit() {
    std::wstring list = L"[";
    for (size_t i = 0; i < monitors.size(); ++i) {
        MONITORINFO info = {}; info.cbSize = sizeof(info);
        GetMonitorInfoW(monitors[i], &info);
        std::wstring label = L"Monitor " + std::to_wstring(i + 1) + L" (" +
            std::to_wstring(info.rcMonitor.right - info.rcMonitor.left) + L" × " +
            std::to_wstring(info.rcMonitor.bottom - info.rcMonitor.top) + L")";
        if (i) list += L",";
        list += L"{\"label\":" + JsonText(label) + L",\"primary\":" + ((int)i == primaryMonitor ? L"true" : L"false") + L"}";
    }
    list += L"]";
    std::wstring apps = L"{";
    for (auto& choice : appChoices) {
        if (apps.size() > 1) apps += L",";
        apps += JsonText(choice.first) + L":" + (choice.second ? L"true" : L"false");
    }
    apps += L"}";
    int monitor = IniInt(L"monitor", primaryMonitor);
    if (monitor < 0 || monitor >= (int)monitors.size()) monitor = primaryMonitor;
    Post(L"{\"type\":\"init\",\"version\":" + JsonText(Utf8(TELINHA_VERSION)) + L",\"monitors\":" + list + L",\"monitor\":" + std::to_wstring(monitor) +
        L",\"quality\":" + std::to_wstring(IniInt(L"qualidade", 2)) +
        L",\"auto\":" + (IniInt(L"auto", 1) ? L"true" : L"false") +
        L",\"audio\":" + (IniInt(L"audio", 1) ? L"true" : L"false") +
        L",\"public\":" + (IniInt(L"publico", 1) ? L"true" : L"false") +
        L",\"approve\":" + (IniInt(L"aprovar", 0) ? L"true" : L"false") +
        L",\"apps\":" + apps + L"}");
    PostState();
    Post(L"{\"type\":\"viewers\",\"data\":" + lastViewers + L"}");
    Post(L"{\"type\":\"blocked\",\"data\":" + lastBlocked + L"}");
    Post(L"{\"type\":\"apps\",\"data\":" + lastApps + L"}");
    for (const auto& line : logLines) Post(L"{\"type\":\"log\",\"text\":" + JsonText(line) + L"}");
    PostJoinRequest();
    std::lock_guard<std::mutex> lock(updateMutex);
    if (!available.version.empty())
        Post(L"{\"type\":\"update\",\"version\":" + JsonText(available.version) + L",\"page\":" + JsonText(available.page) + L"}");
}

static void Status(const std::wstring& text) {
    wcsncpy_s(tray.szTip, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &tray);
}
static void CopyLink() {
    if (link.empty() || !OpenClipboard(window)) return;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (link.size() + 1) * sizeof(wchar_t));
    if (memory) {
        void* data = GlobalLock(memory);
        if (data) {
            memcpy(data, link.c_str(), (link.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(memory);
            EmptyClipboard();
            if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
        } else GlobalFree(memory);
    }
    CloseClipboard();
    Post(L"{\"type\":\"copied\"}");
}
static void Show() {
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window);
    if (!controller && !webviewStarting) CreateWebView();
}
// Fechar a janela só a esconde (o app continua perto do relógio) e libera a interface.
static void Hide() {
    ShowWindow(window, SW_HIDE);
    ReleaseWebView();
}
// Comando para o telinha.exe (uma linha no stdin dele).
static void Send(const std::wstring& command) {
    if (!child || !inputPipe) return;
    std::string data = ToUtf8(command) + "\n";
    DWORD written;
    WriteFile(inputPipe, data.data(), (DWORD)data.size(), &written, NULL);
}

// --- Processo do telinha
static void CloseChild() {
    if (inputPipe) { CloseHandle(inputPipe); inputPipe = NULL; }
    // Mate descendentes antes de aguardar EOF do pipe herdado.
    if (job) { CloseHandle(job); job = NULL; }
    if (reader.joinable()) reader.join();
    if (child) { CloseHandle(child); child = NULL; }
    { std::lock_guard<std::mutex> lock(linesMutex); lines.clear(); }
    link.clear();
    jamWatch.clear();
    seenRequests.clear();
    CloseJamWindow();
    lastViewers = lastBlocked = lastApps = L"[]";
    PostState();
    Status(L"Telinha - parado");
}
static void Stop() {
    if (!child) return;
    Status(L"Telinha - encerrando...");
    Send(L"q");
    if (WaitForSingleObject(child, 4000) == WAIT_TIMEOUT && job) TerminateJobObject(job, 0);
    WaitForSingleObject(child, 2000);
    CloseChild();
}
static std::wstring ChoiceList(bool on) {
    std::wstring list;
    for (auto& choice : appChoices) {
        // Vírgula separaria a lista; aspas não sobrevivem ao quoting do argumento.
        if (choice.second != on || choice.first.find_first_of(L",\"") != std::wstring::npos) continue;
        if (!list.empty()) list += L",";
        list += choice.first;
    }
    return list;
}
// Jam: mode L"jam" cria uma (o link mostra todas as telas); L"join" entra na
// jam de joinLink compartilhando esta tela (sem túnel nem porta aberta).
// viewer: id do navegador que pediu para entrar (link telinha://); a página
// dele esconde esta tela, e nenhuma página nova abre.
static void Start(int monitor, int kbps, int fps, bool audio, bool isPublic, bool autoQuality,
                  const std::wstring& mode = L"", const std::wstring& joinLink = L"", const std::wstring& viewer = L"") {
    if (child || monitors.empty()) return;
    if (monitor < 0 || monitor >= (int)monitors.size()) monitor = primaryMonitor;
    lastKbps = kbps; lastFps = fps;
    std::wstring args = Quote(folder + L"\\telinha.exe") + L" --monitor-handle " +
        std::to_wstring((unsigned long long)(UINT_PTR)monitors[monitor]) +
        (autoQuality ? std::wstring(L" --auto-quality")
            : L" --bitrate " + std::to_wstring(kbps) + L" --fps " + std::to_wstring(fps));
    if (audio) {
        args += L" --audio";
        std::wstring include = ChoiceList(true), exclude = ChoiceList(false);
        if (!include.empty()) args += L" --audio-include " + Quote(include);
        if (!exclude.empty()) args += L" --audio-exclude " + Quote(exclude);
    }
    if (mode == L"join") {
        args += L" --join " + Quote(joinLink);
        if (!viewer.empty()) args += L" --viewer-id " + Quote(viewer);
    }
    else if (isPublic) args += L" --tunnel";
    else args += L" --require-tailscale";
    if (mode == L"jam") args += L" --jam";
    // Na jam que você cria (ou liga depois), cada tela nova espera você aceitar.
    if (mode != L"join" && IniInt(L"aprovar", 0)) args += L" --jam-approve";
    HANDLE outputRead = NULL, outputWrite = NULL, inputRead = NULL;
    SECURITY_ATTRIBUTES security = { sizeof(security), NULL, TRUE };
    bool pipes = CreatePipe(&outputRead, &outputWrite, &security, 0) &&
        CreatePipe(&inputRead, &inputPipe, &security, 0);
    if (outputRead) SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0);
    if (inputPipe) SetHandleInformation(inputPipe, HANDLE_FLAG_INHERIT, 0);
    job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    bool jobReady = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    STARTUPINFOW startup = {}; startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = inputRead; startup.hStdOutput = outputWrite; startup.hStdError = outputWrite;
    PROCESS_INFORMATION process = {};
    bool created = pipes && jobReady && CreateProcessW(NULL, &args[0], NULL, NULL, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, folder.c_str(), &startup, &process);
    // Suspenso até ser colocado no Job: nenhum processo auxiliar escapa.
    bool assigned = created && AssignProcessToJobObject(job, process.hProcess);
    if (outputWrite) CloseHandle(outputWrite);
    if (inputRead) CloseHandle(inputRead);
    if (!assigned) {
        if (created) { TerminateProcess(process.hProcess, 1); CloseHandle(process.hThread); CloseHandle(process.hProcess); }
        if (outputRead) CloseHandle(outputRead);
        CloseChild();
        MessageBoxW(window, L"Não foi possível iniciar o Telinha. Reinstale o aplicativo e tente novamente.", L"Telinha", MB_ICONERROR);
        return;
    }
    child = process.hProcess;
    logLines.clear();
    PostState();
    Status(L"Telinha - preparando transmissão...");
    reader = std::thread([outputRead]() {
        char buffer[4096]; DWORD count; std::string pending;
        while (ReadFile(outputRead, buffer, sizeof(buffer), &count, NULL) && count) {
            pending.append(buffer, count);
            size_t end;
            while ((end = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, end);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                { std::lock_guard<std::mutex> lock(linesMutex); lines.push_back(Utf8(line)); }
                PostMessageW(window, WM_LINE, 0, 0);
                pending.erase(0, end + 1);
            }
            if (pending.size() > 65536) pending.clear();
        }
        CloseHandle(outputRead);
    });
    ResumeThread(process.hThread); CloseHandle(process.hThread);
}
// Texto JSON que começa em `at` (logo depois da aspa de abertura), com os
// escapes resolvidos (\" \\ \n \uXXXX...). Serve para std::string (UTF-8) e
// std::wstring. `end` recebe a posição depois da aspa de fechamento.
template <typename S>
static S JsonString(const S& json, size_t at, size_t* end = nullptr) {
    using C = typename S::value_type;
    S out;
    while (at < json.size()) {
        C ch = json[at++];
        if (ch == C('"')) { if (end) *end = at; return out; }
        if (ch != C('\\') || at >= json.size()) { out += ch; continue; }
        C escaped = json[at++];
        switch (escaped) {
        case C('n'): out += C('\n'); break;
        case C('t'): out += C('\t'); break;
        case C('r'): out += C('\r'); break;
        case C('b'): out += C('\b'); break;
        case C('f'): out += C('\f'); break;
        case C('u'): {
            unsigned code = 0;
            for (int i = 0; i < 4 && at < json.size(); ++i, ++at) {
                C h = json[at];
                code = code * 16 + (h >= C('0') && h <= C('9') ? h - C('0') : (h | 0x20) - C('a') + 10);
            }
            if constexpr (sizeof(C) == 1) {
                // Fora do ASCII vira UTF-8 (pares substitutos ficam de fora: só nomes e links passam aqui).
                if (code < 0x80) out += (C)code;
                else if (code < 0x800) { out += (C)(0xC0 | (code >> 6)); out += (C)(0x80 | (code & 0x3F)); }
                else { out += (C)(0xE0 | (code >> 12)); out += (C)(0x80 | ((code >> 6) & 0x3F)); out += (C)(0x80 | (code & 0x3F)); }
            } else out += (C)code;
            break;
        }
        default: out += escaped; // \" \\ \/
        }
    }
    if (end) *end = std::string::npos;
    return out;
}
// Todos os valores de texto de uma chave (o JSON vem do telinha ou do GitHub).
template <typename S>
static std::vector<S> JsonStrings(const S& json, const S& key) {
    std::vector<S> values;
    S needle = S(1, '"') + key + S(1, '"');
    for (size_t at = json.find(needle); at != S::npos; at = json.find(needle, at + 1)) {
        size_t colon = json.find_first_not_of(S(1, ' '), at + needle.size());
        if (colon == S::npos || json[colon] != ':') continue;
        size_t quote = json.find_first_not_of(S(1, ' '), colon + 1);
        if (quote == S::npos || json[quote] != '"') continue;
        size_t end = 0;
        S value = JsonString(json, quote + 1, &end);
        if (end == S::npos) break;
        values.push_back(value);
        at = end - 1;
    }
    return values;
}
// Primeiro valor de texto de um campo (vazio se não houver).
static std::wstring JsonField(const std::wstring& json, const std::wstring& key) {
    auto values = JsonStrings(json, key);
    return values.empty() ? L"" : values[0];
}
// Uma linha da saída do telinha: evento "@..." vai para a interface; o resto, para o log.
static void HandleLine(const std::wstring& line) {
    auto event = [&](const wchar_t* name, std::wstring& data) {
        std::wstring prefix = std::wstring(L"@") + name + L" ";
        if (line.compare(0, prefix.size(), prefix) != 0) return false;
        data = line.substr(prefix.size());
        return true;
    };
    std::wstring data;
    if (event(L"viewers", data)) {
        lastViewers = data;
        Post(L"{\"type\":\"viewers\",\"data\":" + data + L"}");
        size_t count = 0;
        for (size_t at = data.find(L"\"id\":"); at != std::wstring::npos; at = data.find(L"\"id\":", at + 1)) ++count;
        if (!link.empty())
            Status(count ? L"Telinha - " + std::to_wstring(count) + (count == 1 ? L" pessoa assistindo" : L" pessoas assistindo")
                : L"Telinha - ao vivo, ninguém assistindo");
        return;
    }
    if (event(L"blocked", data)) { lastBlocked = data; Post(L"{\"type\":\"blocked\",\"data\":" + data + L"}"); return; }
    if (event(L"apps", data)) { lastApps = data; Post(L"{\"type\":\"apps\",\"data\":" + data + L"}"); return; }
    if (event(L"quality", data)) { Post(L"{\"type\":\"quality\",\"data\":" + data + L"}"); return; }
    if (event(L"screen", data)) { Post(L"{\"type\":\"screen\",\"state\":" + JsonText(data) + L"}"); return; }
    if (event(L"room", data)) {
        Post(L"{\"type\":\"room\",\"data\":" + data + L"}");
        // Pedido novo para entrar: balão perto do relógio (a janela pode estar fechada).
        size_t start = data.find(L"\"requests\":[");
        size_t end = start == std::wstring::npos ? start : data.find(L']', start);
        std::set<std::wstring> current;
        if (end != std::wstring::npos) {
            std::wstring list = data.substr(start, end - start);
            for (size_t at = list.find(L'{'); at != std::wstring::npos; at = list.find(L'{', at + 1)) {
                std::wstring item = list.substr(at, list.find(L'}', at) - at);
                size_t idAt = item.find(L"\"id\":");
                if (idAt == std::wstring::npos) continue;
                std::wstring id = item.substr(idAt + 5, item.find_first_not_of(L"0123456789", idAt + 5) - (idAt + 5));
                current.insert(id);
                if (!seenRequests.count(id)) {
                    NOTIFYICONDATAW balloon = tray;
                    balloon.uFlags = NIF_INFO;
                    wcscpy_s(balloon.szInfoTitle, L"Pedido para entrar na jam");
                    std::wstring text = JsonField(item, L"name") + L" quer compartilhar a tela. Abra o Telinha para aceitar ou recusar.";
                    wcsncpy_s(balloon.szInfo, text.c_str(), _TRUNCATE);
                    balloon.dwInfoFlags = NIIF_INFO;
                    Shell_NotifyIconW(NIM_MODIFY, &balloon);
                }
            }
        }
        seenRequests = current;
        return;
    }
    if (event(L"jam-waiting", data)) { Post(L"{\"type\":\"jam-waiting\"}"); Status(L"Telinha - esperando o anfitrião aceitar"); return; }
    if (event(L"share", data)) { Post(L"{\"type\":\"share\",\"state\":" + JsonText(data) + L"}"); return; }
    if (event(L"jam-ended", data)) { Post(L"{\"type\":\"jam-ended\",\"data\":" + data + L"}"); return; }
    if (event(L"jam-off", data)) {
        jamWatch.clear();
        CloseJamWindow();
        Post(L"{\"type\":\"jam-off\"}");
        Status(L"Telinha - ao vivo");
        return;
    }
    if (event(L"jam", data)) {
        // Jam no ar: o link (para os outros) é copiado e a página com as telas
        // dos outros abre (sem a sua tela, e começando sem som para não dar eco).
        Post(L"{\"type\":\"jam\",\"data\":" + data + L"}");
        std::wstring jamLink = JsonField(data, L"link"), watch = JsonField(data, L"watch");
        // Liberada durante a transmissão: o link é o mesmo, nada a copiar nem abrir.
        if (data.find(L"\"toggled\":true") != std::wstring::npos) {
            jamWatch = watch;
            Status(L"Telinha - jam liberada");
            return;
        }
        if (child && !jamLink.empty()) {
            link = jamLink;
            PostState();
            CopyLink();
            Status(L"Telinha - na jam (link copiado)");
        }
        if (WebLink(watch)) {
            jamWatch = watch;
            OpenJamWindow(watch);
        }
        return;
    }
    logLines.push_back(line);
    if (logLines.size() > 300) logLines.erase(logLines.begin());
    Post(L"{\"type\":\"log\",\"text\":" + JsonText(line) + L"}");
    const std::wstring prefix = L"Assista em: ";
    if (child && line.compare(0, prefix.size(), prefix) == 0) {
        link = line.substr(prefix.size());
        PostState();
        CopyLink();
        Status(L"Telinha - ao vivo (link copiado)");
    }
}
// Mensagem da interface: "comando\targ\targ...".
static void HandleUi(const std::wstring& message) {
    std::vector<std::wstring> p = Split(message, L'\t');
    const std::wstring& cmd = p[0];
    auto arg = [&](size_t i) { return i < p.size() ? p[i] : std::wstring(); };
    if (cmd == L"ready") PostInit();
    else if (cmd == L"start") {
        IniSet(L"geral", L"monitor", arg(1));
        IniSet(L"geral", L"audio", arg(4));
        IniSet(L"geral", L"publico", arg(5));
        IniSet(L"geral", L"auto", arg(6) == L"1" ? L"1" : L"0");
        // arg(7): "" (transmissão), "jam" (criar) ou "join" (entrar no link arg(8)).
        std::wstring mode = arg(7) == L"jam" || arg(7) == L"join" ? arg(7) : L"";
        if (mode == L"join" && arg(8).compare(0, 4, L"http") != 0) return;
        Start(_wtoi(arg(1).c_str()), _wtoi(arg(2).c_str()), _wtoi(arg(3).c_str()), arg(4) == L"1", arg(5) == L"1", arg(6) == L"1",
              mode, arg(8));
    }
    else if (cmd == L"join-accept" && !pendingJoinLink.empty()) {
        // Confirmado na janela: entra na jam pedida pela página (parando o que estiver no ar).
        std::wstring joinLink = pendingJoinLink, viewer = pendingJoinViewer;
        pendingJoinLink.clear(); pendingJoinViewer.clear();
        IniSet(L"geral", L"monitor", arg(1));
        if (child) Stop();
        Start(_wtoi(arg(1).c_str()), _wtoi(arg(2).c_str()), _wtoi(arg(3).c_str()), arg(4) == L"1", false, arg(5) == L"1",
              L"join", joinLink, viewer);
    }
    else if (cmd == L"join-cancel") { pendingJoinLink.clear(); pendingJoinViewer.clear(); }
    else if (cmd == L"stop") Stop();
    else if (cmd == L"copy") CopyLink();
    else if (cmd == L"open" && WebLink(link)) ShellExecuteW(window, L"open", link.c_str(), NULL, NULL, SW_SHOWNORMAL);
    else if (cmd == L"send") Send(arg(1));
    else if (cmd == L"jam-open" && WebLink(jamWatch)) OpenJamWindow(jamWatch);
    else if (cmd == L"screen") {
        int monitor = _wtoi(arg(1).c_str());
        if (monitor >= 0 && monitor < (int)monitors.size())
            Send(L"screen " + std::to_wstring((unsigned long long)(UINT_PTR)monitors[monitor]));
    }
    else if (cmd == L"app" && !arg(1).empty()) {
        bool on = arg(2) == L"1";
        appChoices[Lower(arg(1))] = on;
        IniSet(L"apps", Lower(arg(1)), on ? L"1" : L"0");
        Send(std::wstring(L"app ") + (on ? L"on " : L"off ") + arg(1));
    }
    else if (cmd == L"update") DownloadUpdate();
    else if (cmd == L"release") {
        std::lock_guard<std::mutex> lock(updateMutex);
        if (WebLink(available.page)) ShellExecuteW(window, L"open", available.page.c_str(), NULL, NULL, SW_SHOWNORMAL);
    }
    else if (cmd == L"save" && (arg(1) == L"monitor" || arg(1) == L"qualidade" || arg(1) == L"audio" || arg(1) == L"publico" || arg(1) == L"auto" || arg(1) == L"aprovar")) {
        IniSet(L"geral", arg(1), arg(2));
        if (arg(1) == L"qualidade" || arg(1) == L"auto") LoadSettings();
    }
}

// --- Atualização pelo GitHub Releases
// Só versões estáveis (releases/latest ignora pré-releases). O instalador é
// conferido pelo SHA-256 publicado junto e roda em modo silencioso.
static void PostFromThread(const std::wstring& json) {
    { std::lock_guard<std::mutex> lock(linesMutex); pendingJson.push_back(json); }
    PostMessageW(window, WM_JSON, 0, 0);
}
// GET https seguindo redirecionamentos; onData recebe os pedaços e o tamanho total (0 se desconhecido).
static bool HttpGet(const std::wstring& url, const wchar_t* accept,
    const std::function<bool(const char*, DWORD, ULONGLONG)>& onData) {
    wchar_t host[256] = {}, path[4096] = {}, extra[4096] = {};
    URL_COMPONENTS parts = {}; parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host; parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path; parts.dwUrlPathLength = 4096;
    parts.lpszExtraInfo = extra; parts.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return false;
    bool ok = false;
    HINTERNET session = WinHttpOpen(L"Telinha-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connection = session ? WinHttpConnect(session, host, parts.nPort, 0) : NULL;
    std::wstring target = std::wstring(path) + extra;
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", target.c_str(), NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : NULL;
    std::wstring headers = std::wstring(L"Accept: ") + accept;
    if (request && WinHttpSendRequest(request, headers.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, NULL)) {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
        wchar_t length[32] = {}; size = sizeof(length);
        ULONGLONG total = WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
            length, &size, WINHTTP_NO_HEADER_INDEX) ? _wcstoui64(length, NULL, 10) : 0;
        if (status == 200) {
            ok = true;
            std::vector<char> buffer(65536);
            DWORD read = 0;
            while (WinHttpReadData(request, buffer.data(), (DWORD)buffer.size(), &read) && read) {
                if (!onData(buffer.data(), read, total)) { ok = false; break; }
            }
            if (read) ok = false;
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    return ok;
}
static bool HttpText(const std::wstring& url, const wchar_t* accept, std::string& text) {
    text.clear();
    return HttpGet(url, accept, [&](const char* data, DWORD size, ULONGLONG) {
        text.append(data, size);
        return text.size() < 4 * 1024 * 1024;
    });
}
static std::vector<std::string> JsonValues(const std::string& json, const std::string& key) {
    return JsonStrings(json, key);
}
// "v1.2.3" > "1.2.0"? Partes numéricas; um sufixo "-algo" é ignorado.
static bool Newer(const std::string& candidate, const std::string& current) {
    auto parse = [](std::string v) {
        if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
        v = v.substr(0, v.find('-'));
        std::vector<int> parts;
        for (auto& part : Split(Utf8(v), L'.')) parts.push_back(_wtoi(part.c_str()));
        while (parts.size() < 3) parts.push_back(0);
        return parts;
    };
    return parse(candidate) > parse(current);
}
static void CheckForUpdate() {
    std::string json;
    if (!HttpText(L"https://api.github.com" + Utf8(repoReleases), L"application/vnd.github+json", json)) return;
    auto tags = JsonValues(json, "tag_name");
    if (tags.empty() || !Newer(tags[0], TELINHA_VERSION)) return;
    Release release;
    release.version = Utf8(tags[0][0] == 'v' ? tags[0].substr(1) : tags[0]);
    // A página da release sai da versão (o JSON tem vários "html_url": do autor, dos arquivos...).
    release.page = L"https://github.com/BrunoMano2004/telinha/releases/tag/" + Utf8(tags[0]);
    for (auto& url : JsonValues(json, "browser_download_url")) {
        auto ends = [&](const char* suffix) {
            std::string s = suffix;
            return url.size() >= s.size() && url.compare(url.size() - s.size(), s.size(), s) == 0;
        };
        if (ends("-windows-x64.exe")) release.installer = Utf8(url);
        if (ends("-windows-x64.exe.sha256")) release.checksum = Utf8(url);
    }
    if (release.installer.empty() || release.checksum.empty()) return;
    bool isNew;
    {
        std::lock_guard<std::mutex> lock(updateMutex);
        isNew = available.version != release.version;
        available = release;
    }
    PostFromThread(L"{\"type\":\"update\",\"version\":" + JsonText(release.version) + L",\"page\":" + JsonText(release.page) + L"}");
    if (isNew) {
        NOTIFYICONDATAW balloon = tray;
        balloon.uFlags = NIF_INFO;
        wcscpy_s(balloon.szInfoTitle, L"Nova versão do Telinha");
        std::wstring text = L"A versão " + release.version + L" está disponível. Abra o Telinha para atualizar.";
        wcsncpy_s(balloon.szInfo, text.c_str(), _TRUNCATE);
        balloon.dwInfoFlags = NIIF_INFO;
        Shell_NotifyIconW(NIM_MODIFY, &balloon);
    }
}
static void UpdateError(const std::wstring& text) {
    { std::lock_guard<std::mutex> lock(updateMutex); downloading = false; }
    PostFromThread(L"{\"type\":\"update-error\",\"text\":" + JsonText(text) + L"}");
}
// Baixa o instalador para %TEMP%, confere o SHA-256 e pede para a janela instalar.
static void DownloadUpdate() {
    Release release;
    {
        std::lock_guard<std::mutex> lock(updateMutex);
        if (downloading || available.installer.empty()) return;
        downloading = true;
        release = available;
    }
    std::thread([release]() {
        std::string checksum;
        if (!HttpText(release.checksum, L"application/octet-stream", checksum) || checksum.size() < 64)
            return UpdateError(L"Não foi possível baixar o checksum da nova versão.");
        std::string expected = checksum.substr(0, 64);
        for (auto& ch : expected) ch = (char)tolower((unsigned char)ch);

        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        std::wstring path = std::wstring(temp) + L"Telinha-Setup-" + release.version + L".exe";
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) return UpdateError(L"Não foi possível salvar o instalador.");
        BCRYPT_ALG_HANDLE algorithm = NULL;
        BCRYPT_HASH_HANDLE hash = NULL;
        bool hashing = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0)) &&
            BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, NULL, 0, NULL, 0, 0));
        ULONGLONG received = 0;
        int lastPercent = -1;
        bool ok = hashing && HttpGet(release.installer, L"application/octet-stream",
            [&](const char* data, DWORD size, ULONGLONG total) {
                DWORD written = 0;
                if (!WriteFile(file, data, size, &written, NULL) || written != size) return false;
                BCryptHashData(hash, (PUCHAR)data, size, 0);
                received += size;
                int percent = total ? (int)(received * 100 / total) : -1;
                if (percent != lastPercent) {
                    lastPercent = percent;
                    PostFromThread(L"{\"type\":\"update-progress\",\"percent\":" + std::to_wstring(percent) + L"}");
                }
                return true;
            });
        CloseHandle(file);
        unsigned char digest[32] = {};
        if (hashing) BCryptFinishHash(hash, digest, sizeof(digest), 0);
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        if (!ok) { DeleteFileW(path.c_str()); return UpdateError(L"O download da nova versão falhou. Tente de novo."); }
        char hex[65] = {};
        for (int i = 0; i < 32; ++i) sprintf_s(hex + i * 2, 3, "%02x", digest[i]);
        if (expected != hex) {
            DeleteFileW(path.c_str());
            return UpdateError(L"O instalador baixado não confere com o checksum publicado. Nada foi instalado.");
        }
        { std::lock_guard<std::mutex> lock(updateMutex); installerPath = path; }
        PostMessageW(window, WM_INSTALL, 0, 0);
    }).detach();
}
// Verifica 5 s depois de abrir e depois a cada 6 horas.
static void StartUpdateChecks() {
    std::thread([]() {
        Sleep(5000);
        for (;;) {
            CheckForUpdate();
            Sleep(6 * 60 * 60 * 1000);
        }
    }).detach();
}

// --- Janela e tema
static bool DarkMode() {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    return light == 0;
}
// Barra de título e fundo da mesma cor da interface (#1b1b1f / #f3f3f7).
static void ApplyTheme() {
    bool dark = DarkMode();
    BOOL useDark = dark;
    DwmSetWindowAttribute(window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &useDark, sizeof(useDark));
    COLORREF caption = dark ? RGB(0x1b, 0x1b, 0x1f) : RGB(0xf3, 0xf3, 0xf7);
    DwmSetWindowAttribute(window, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    if (background) DeleteObject(background);
    background = CreateSolidBrush(caption);
    SetClassLongPtrW(window, GCLP_HBRBACKGROUND, (LONG_PTR)background);
    ComPtr<ICoreWebView2Controller2> controller2;
    if (controller && SUCCEEDED(controller.As(&controller2))) {
        COREWEBVIEW2_COLOR color = { 255, GetRValue(caption), GetGValue(caption), GetBValue(caption) };
        controller2->put_DefaultBackgroundColor(color);
    }
    InvalidateRect(window, NULL, TRUE);
}
static void Resize() {
    if (!controller) return;
    RECT bounds; GetClientRect(window, &bounds);
    controller->put_Bounds(bounds);
}
static std::wstring LoadUi() {
    HRSRC resource = FindResourceW(NULL, MAKEINTRESOURCEW(2), RT_RCDATA);
    HGLOBAL data = resource ? LoadResource(NULL, resource) : NULL;
    if (!data) return L"<p>Interface ausente. Reinstale o Telinha.</p>";
    return Utf8(std::string((const char*)LockResource(data), SizeofResource(NULL, resource)));
}
static void ReleaseWebView() {
    if (controller) controller->Close();
    controller = nullptr;
    webview = nullptr;
}
static void WebViewFailed(HRESULT result) {
    webviewStarting = false;
    wchar_t text[400];
    swprintf_s(text, L"A interface do Telinha precisa do Microsoft Edge WebView2 Runtime (erro 0x%08lX).\n\n"
        L"Abrir a página de download agora?", (unsigned long)result);
    if (MessageBoxW(window, text, L"Telinha", MB_ICONWARNING | MB_YESNO) == IDYES)
        ShellExecuteW(window, L"open", L"https://go.microsoft.com/fwlink/p/?LinkId=2124703", NULL, NULL, SW_SHOWNORMAL);
}
static bool LocalUri(ICoreWebView2* sender, LPWSTR uri) {
    (void)sender;
    std::wstring value = uri ? uri : L"";
    return value == L"about:blank" || value.rfind(L"data:", 0) == 0;
}
static void CreateWebView() {
    webviewStarting = true;
    std::wstring dataDir = KnownDir(L"LOCALAPPDATA") + L"\\WebView2";
    // A interface é simples e não precisa de GPU: sem o processo de GPU do
    // WebView2 (que numa máquina sem placa emula uma em software) sobra memória.
    SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", L"--disable-gpu --disable-gpu-compositing");
    HRESULT started = CreateCoreWebView2EnvironmentWithOptions(NULL, dataDir.c_str(), NULL,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
                if (FAILED(result) || !environment) { WebViewFailed(result); return S_OK; }
                return environment->CreateCoreWebView2Controller(window,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [](HRESULT result, ICoreWebView2Controller* created) -> HRESULT {
                            if (FAILED(result) || !created) { WebViewFailed(result); return S_OK; }
                            webviewStarting = false;
                            // Fechada enquanto a interface carregava: libera na hora.
                            if (!IsWindowVisible(window)) { created->Close(); return S_OK; }
                            controller = created;
                            controller->get_CoreWebView2(&webview);
                            ApplyTheme();
                            ComPtr<ICoreWebView2Settings> settings;
                            webview->get_Settings(&settings);
                            settings->put_AreDevToolsEnabled(FALSE);
                            settings->put_AreDefaultContextMenusEnabled(FALSE);
                            settings->put_IsStatusBarEnabled(FALSE);
                            settings->put_IsZoomControlEnabled(FALSE);
                            ComPtr<ICoreWebView2Settings3> settings3;
                            if (SUCCEEDED(settings.As(&settings3))) settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
                            EventRegistrationToken token;
                            webview->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                    LPWSTR message = NULL;
                                    if (SUCCEEDED(args->TryGetWebMessageAsString(&message)) && message) {
                                        HandleUi(message);
                                        CoTaskMemFree(message);
                                    }
                                    return S_OK;
                                }).Get(), &token);
                            // A interface é local: qualquer outro endereço abre no navegador.
                            webview->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                                [](ICoreWebView2* sender, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                    LPWSTR uri = NULL;
                                    args->get_Uri(&uri);
                                    if (!LocalUri(sender, uri)) {
                                        args->put_Cancel(TRUE);
                                        if (uri && WebLink(uri)) ShellExecuteW(window, L"open", uri, NULL, NULL, SW_SHOWNORMAL);
                                    }
                                    if (uri) CoTaskMemFree(uri);
                                    return S_OK;
                                }).Get(), &token);
                            webview->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                    LPWSTR uri = NULL;
                                    args->get_Uri(&uri);
                                    args->put_Handled(TRUE);
                                    if (uri) { if (WebLink(uri)) ShellExecuteW(window, L"open", uri, NULL, NULL, SW_SHOWNORMAL); CoTaskMemFree(uri); }
                                    return S_OK;
                                }).Get(), &token);
                            Resize();
                            webview->NavigateToString(LoadUi().c_str());
                            return S_OK;
                        }).Get());
            }).Get());
    if (FAILED(started)) WebViewFailed(started);
}
// --- Janela da jam
// Origem (esquema://host:porta) de um link, para manter a janela na página da jam.
static std::wstring Origin(const std::wstring& url) {
    size_t scheme = url.find(L"://");
    if (scheme == std::wstring::npos) return L"";
    size_t end = url.find_first_of(L"/?#", scheme + 3);
    return Lower(url.substr(0, end));
}
static void ResizeJam() {
    if (!jamController || !jamWindow) return;
    RECT bounds; GetClientRect(jamWindow, &bounds);
    jamController->put_Bounds(bounds);
}
// Tela cheia da página (F ou duplo clique): a janela ocupa o monitor inteiro.
static void SetJamFullScreen(bool on) {
    if (!jamWindow || on == jamFull) return;
    jamFull = on;
    if (on) {
        GetWindowRect(jamWindow, &jamRestore);
        MONITORINFO info = {}; info.cbSize = sizeof(info);
        GetMonitorInfoW(MonitorFromWindow(jamWindow, MONITOR_DEFAULTTONEAREST), &info);
        SetWindowLongPtrW(jamWindow, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(jamWindow, HWND_TOP, info.rcMonitor.left, info.rcMonitor.top, info.rcMonitor.right - info.rcMonitor.left,
            info.rcMonitor.bottom - info.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(jamWindow, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(jamWindow, NULL, jamRestore.left, jamRestore.top, jamRestore.right - jamRestore.left,
            jamRestore.bottom - jamRestore.top, SWP_FRAMECHANGED | SWP_NOZORDER);
    }
}
static void CloseJamWindow() {
    if (jamWindow) DestroyWindow(jamWindow);
}
// Sem WebView2 para a jam: abre no navegador (o link sem "app", que começa sem som).
static void JamInBrowser(const std::wstring& url) {
    CloseJamWindow();
    if (WebLink(url)) ShellExecuteW(window, L"open", url.c_str(), NULL, NULL, SW_SHOWNORMAL);
}
static LRESULT CALLBACK JamProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_SIZE:
        ResizeJam();
        if (jamController) jamController->put_IsVisible(wp != SIZE_MINIMIZED);
        return 0;
    case WM_DESTROY:
        if (jamController) jamController->Close();
        jamController = nullptr; jamView = nullptr;
        jamWindow = NULL; jamFull = false;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}
static void OpenJamWindow(const std::wstring& url) {
    if (!WebLink(url)) return;
    // "app=1": a página sabe que o som dela não volta para a transmissão.
    std::wstring target = url.find(L'?') != std::wstring::npos ? url + L"&app=1"
        : url + (!url.empty() && url.back() == L'/' ? L"?app=1" : L"/?app=1");
    if (jamWindow) {
        if (jamView) jamView->Navigate(target.c_str());
        ShowWindow(jamWindow, IsIconic(jamWindow) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(jamWindow);
        return;
    }
    if (jamStarting) return;
    jamWindow = CreateWindowExW(0, L"TelinhaJam", L"Telinha - Jam", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 760, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!jamWindow) return JamInBrowser(url);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(jamWindow, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    SetWindowPos(jamWindow, NULL, 0, 0, Scale(1280, jamWindow), Scale(760, jamWindow), SWP_NOMOVE | SWP_NOZORDER);
    ShowWindow(jamWindow, SW_SHOWNORMAL);
    jamStarting = true;
    // Pasta e opções próprias: a interface roda sem GPU, e a jam precisa dela
    // para decodificar o vídeo.
    std::wstring dataDir = KnownDir(L"LOCALAPPDATA") + L"\\WebView2Jam";
    SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", NULL);
    std::wstring origin = Origin(url);
    HRESULT started = CreateCoreWebView2EnvironmentWithOptions(NULL, dataDir.c_str(), NULL,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [url, target, origin](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
                if (FAILED(result) || !environment || !jamWindow) { jamStarting = false; JamInBrowser(url); return S_OK; }
                return environment->CreateCoreWebView2Controller(jamWindow,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [url, target, origin](HRESULT result, ICoreWebView2Controller* created) -> HRESULT {
                            jamStarting = false;
                            if (FAILED(result) || !created) { JamInBrowser(url); return S_OK; }
                            if (!jamWindow) { created->Close(); return S_OK; }
                            jamController = created;
                            jamController->get_CoreWebView2(&jamView);
                            ComPtr<ICoreWebView2Settings> settings;
                            jamView->get_Settings(&settings);
                            settings->put_AreDevToolsEnabled(FALSE);
                            settings->put_IsStatusBarEnabled(FALSE);
                            EventRegistrationToken token;
                            // Só a página da jam fica aqui; qualquer outro link vai para o navegador.
                            jamView->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                                [origin](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                    LPWSTR uri = NULL;
                                    args->get_Uri(&uri);
                                    std::wstring value = uri ? uri : L"";
                                    if (uri) CoTaskMemFree(uri);
                                    if (Origin(value) != origin) {
                                        args->put_Cancel(TRUE);
                                        if (WebLink(value)) ShellExecuteW(window, L"open", value.c_str(), NULL, NULL, SW_SHOWNORMAL);
                                    }
                                    return S_OK;
                                }).Get(), &token);
                            jamView->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                    LPWSTR uri = NULL;
                                    args->get_Uri(&uri);
                                    args->put_Handled(TRUE);
                                    if (uri) { if (WebLink(uri)) ShellExecuteW(window, L"open", uri, NULL, NULL, SW_SHOWNORMAL); CoTaskMemFree(uri); }
                                    return S_OK;
                                }).Get(), &token);
                            jamView->add_ContainsFullScreenElementChanged(Callback<ICoreWebView2ContainsFullScreenElementChangedEventHandler>(
                                [](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                                    BOOL full = FALSE;
                                    sender->get_ContainsFullScreenElement(&full);
                                    SetJamFullScreen(full != FALSE);
                                    return S_OK;
                                }).Get(), &token);
                            ResizeJam();
                            jamView->Navigate(target.c_str());
                            return S_OK;
                        }).Get());
            }).Get());
    if (FAILED(started)) { jamStarting = false; JamInBrowser(url); }
}

// Link telinha:// (da linha de comando ou repassado por outra instância):
// nada é compartilhado antes de a pessoa confirmar na janela.
static void HandleJoinUrl(const std::wstring& url) {
    std::wstring joinLink, viewer;
    if (!ParseJoinUrl(url, joinLink, viewer)) return;
    pendingJoinLink = joinLink;
    pendingJoinViewer = viewer;
    Show();
    PostJoinRequest();
}
static BOOL CALLBACK AddMonitor(HMONITOR handle, HDC, LPRECT, LPARAM) {
    MONITORINFO info = {}; info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(handle, &info)) return TRUE;
    if (info.dwFlags & MONITORINFOF_PRIMARY) primaryMonitor = (int)monitors.size();
    monitors.push_back(handle);
    return TRUE;
}
static int Scale(int value, HWND hwnd) { return MulDiv(value, (int)GetDpiForWindow(hwnd), 96); }

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_OPEN: Show(); break;
        case ID_START: {
            int monitor = IniInt(L"monitor", primaryMonitor);
            Start(monitor, lastKbps, lastFps, IniInt(L"audio", 1) != 0, IniInt(L"publico", 1) != 0, lastAuto);
            break;
        }
        case ID_STOP: Stop(); break;
        case ID_COPY: CopyLink(); break;
        case ID_EXIT: quitting = true; Stop(); DestroyWindow(window); break;
        }
        return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONUP) Show();
        if (lp == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, ID_OPEN, L"Abrir Telinha");
            AppendMenuW(menu, MF_STRING | (child ? MF_GRAYED : 0), ID_START, L"Iniciar transmissão");
            AppendMenuW(menu, MF_STRING | (child ? 0 : MF_GRAYED), ID_STOP, L"Parar transmissão");
            AppendMenuW(menu, MF_STRING | (link.empty() ? MF_GRAYED : 0), ID_COPY, L"Copiar link");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL); AppendMenuW(menu, MF_STRING, ID_EXIT, L"Sair");
            POINT point; GetCursorPos(&point); SetForegroundWindow(hwnd);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd, NULL); DestroyMenu(menu);
        }
        return 0;
    case WM_LINE: {
        std::vector<std::wstring> pending;
        { std::lock_guard<std::mutex> lock(linesMutex); pending.swap(lines); }
        for (const auto& line : pending) HandleLine(line);
        return 0;
    }
    case WM_JSON: {
        std::vector<std::wstring> pending;
        { std::lock_guard<std::mutex> lock(linesMutex); pending.swap(pendingJson); }
        for (const auto& json : pending) Post(json);
        return 0;
    }
    case WM_INSTALL: {
        // O instalador fecha esta janela e a reabre no fim (installer.iss).
        std::wstring path;
        { std::lock_guard<std::mutex> lock(updateMutex); path = installerPath; }
        quitting = true;
        Stop();
        if ((INT_PTR)ShellExecuteW(NULL, L"open", path.c_str(), L"/SILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS",
                NULL, SW_SHOWNORMAL) <= 32) {
            quitting = false;
            UpdateError(L"Não foi possível abrir o instalador.");
            return 0;
        }
        DestroyWindow(window);
        return 0;
    }
    case WM_COPYDATA: {
        const COPYDATASTRUCT* copy = (const COPYDATASTRUCT*)lp;
        if (copy && copy->dwData == copyJoinUrl && copy->lpData && copy->cbData < 16384)
            HandleJoinUrl(std::wstring((const wchar_t*)copy->lpData, wcsnlen((const wchar_t*)copy->lpData, copy->cbData / sizeof(wchar_t))));
        return TRUE;
    }
    case WM_TIMER:
        if (WaitForSingleObject(wakeEvent, 0) == WAIT_OBJECT_0) Show();
        if (child && WaitForSingleObject(child, 0) == WAIT_OBJECT_0) {
            DWORD code = 0; GetExitCodeProcess(child, &code); CloseChild();
            if (code) {
                Show();
                MessageBoxW(window, L"A transmissão parou. Veja os detalhes técnicos no fim da janela.", L"Telinha", MB_ICONERROR);
            }
        }
        return 0;
    case WM_SIZE:
        Resize();
        if (controller) controller->put_IsVisible(wp != SIZE_MINIMIZED);
        return 0;
    case WM_DPICHANGED: {
        RECT* suggested = (RECT*)lp;
        SetWindowPos(hwnd, NULL, suggested->left, suggested->top, suggested->right - suggested->left,
            suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO* info = (MINMAXINFO*)lp;
        info->ptMinTrackSize.x = Scale(560, hwnd);
        info->ptMinTrackSize.y = Scale(520, hwnd);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && wcscmp((const wchar_t*)lp, L"ImmersiveColorSet") == 0) ApplyTheme();
        return 0;
    case WM_CLOSE:
        if (!quitting) { Hide(); return 0; }
        break;
    case WM_QUERYENDSESSION: Stop(); return TRUE;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &tray);
        controller = nullptr; webview = nullptr;
        PostQuitMessage(0);
        return 0;
    default:
        if (message == RegisterWindowMessageW(L"TaskbarCreated")) Shell_NotifyIconW(NIM_ADD, &tray);
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command, int) {
    // DPI por monitor vem do manifesto (windows/telinha.manifest).
    HANDLE singleton = CreateMutexW(NULL, FALSE, L"Local\\TelinhaDesktop");
    bool alreadyOpen = GetLastError() == ERROR_ALREADY_EXISTS;
    wakeEvent = CreateEventW(NULL, FALSE, FALSE, L"Local\\TelinhaShow");
    // Aberto pelo link telinha:// (installer.iss registra o protocolo).
    std::wstring joinUrl, commandLine = command ? command : L"";
    size_t at = Lower(commandLine).find(L"telinha:");
    if (at != std::wstring::npos) joinUrl = commandLine.substr(at);
    if (alreadyOpen) {
        HWND other = joinUrl.empty() ? NULL : FindWindowW(L"TelinhaDesktop", NULL);
        if (other) {
            // A janela aberta mostra o pedido; ela pode vir para a frente.
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            COPYDATASTRUCT copy = { copyJoinUrl, (DWORD)((joinUrl.size() + 1) * sizeof(wchar_t)), (PVOID)joinUrl.c_str() };
            SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&copy, SMTO_ABORTIFHUNG, 5000, NULL);
        } else SetEvent(wakeEvent);
        CloseHandle(wakeEvent); CloseHandle(singleton); return 0;
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wchar_t path[32768]; GetModuleFileNameW(NULL, path, 32768);
    folder = path; folder.resize(folder.find_last_of(L"\\/"));
    LoadSettings();
    EnumDisplayMonitors(NULL, NULL, AddMonitor, 0);
    // Ambiente privado do app: não altera o PATH nem o GStreamer do sistema.
    DWORD pathSize = GetEnvironmentVariableW(L"PATH", NULL, 0);
    std::wstring oldPath(pathSize, 0);
    if (pathSize) { GetEnvironmentVariableW(L"PATH", &oldPath[0], pathSize); oldPath.resize(pathSize - 1); }
    std::wstring appPath = folder + L";" + folder + L"\\gstreamer\\bin;" + oldPath;
    SetEnvironmentVariableW(L"PATH", appPath.c_str());
    SetEnvironmentVariableW(L"GST_PLUGIN_PATH_1_0", (folder + L"\\gstreamer\\lib\\gstreamer-1.0").c_str());
    SetEnvironmentVariableW(L"GST_PLUGIN_SYSTEM_PATH_1_0", (folder + L"\\gstreamer\\lib\\gstreamer-1.0").c_str());
    SetEnvironmentVariableW(L"GST_PLUGIN_SCANNER_1_0", (folder + L"\\gstreamer\\libexec\\gstreamer-1.0\\gst-plugin-scanner.exe").c_str());

    // Ícone do recurso 1 (windows/telinha.rc), na janela e perto do relógio.
    HICON bigIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    HICON smallIcon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    if (!bigIcon) bigIcon = LoadIcon(NULL, IDI_APPLICATION);
    if (!smallIcon) smallIcon = bigIcon;
    WNDCLASSEXW cls = {}; cls.cbSize = sizeof(cls); cls.lpfnWndProc = WindowProc; cls.hInstance = instance;
    cls.lpszClassName = L"TelinhaDesktop"; cls.hCursor = LoadCursor(NULL, IDC_ARROW);
    cls.hIcon = bigIcon; cls.hIconSm = smallIcon;
    RegisterClassExW(&cls);
    WNDCLASSEXW jamClass = cls;
    jamClass.lpfnWndProc = JamProc;
    jamClass.lpszClassName = L"TelinhaJam";
    jamClass.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassExW(&jamClass);
    window = CreateWindowExW(0, cls.lpszClassName, L"Telinha", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1000, 760, NULL, NULL, instance, NULL);
    // Tamanho inicial em pixels lógicos, convertido para a escala do monitor.
    SetWindowPos(window, NULL, 0, 0, Scale(1000, window), Scale(760, window), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    ApplyTheme();

    tray.cbSize = sizeof(tray); tray.hWnd = window; tray.uID = 1;
    tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; tray.uCallbackMessage = WM_TRAY;
    tray.hIcon = smallIcon; wcscpy_s(tray.szTip, L"Telinha - parado");
    Shell_NotifyIconW(NIM_ADD, &tray);
    SetTimer(window, 1, 250, NULL);
    StartUpdateChecks();
    if (!joinUrl.empty()) HandleJoinUrl(joinUrl);
    // Com um pedido válido a janela já abriu; sem ele, abre (fora do --tray).
    if (pendingJoinLink.empty() && std::wstring(command).find(L"--tray") == std::wstring::npos) Show();
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    Stop();
    if (background) DeleteObject(background);
    CloseHandle(wakeEvent); CloseHandle(singleton);
    CoUninitialize();
    return 0;
}
