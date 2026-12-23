// The browser process: Chromium (CEF) off screen, painting every mod's page into textures the game can read.
//
// This is x3cef-browser.dll. x3cef-browser.exe is CEF's own bootstrap.exe under that name: it sets up Chromium's
// sandbox and then calls RunWinMain here, in the browser process and in each of its helpers. x3CEF.dll starts it:
// x3cef-browser.exe --game=<process> --luid=<high>,<low> --in=<pipe> --out=<pipe> [--devtools]
//
// There is one browser with one page of ours (kHost), which holds an iframe for each mod's page. What a page may
// load is decided in one place, Client::GetResourceRequestHandler:
//   x3cef://<mod>/<file>, https://x3cef-<mod>/<file>     the mod's own files, for any page
//   nui://<mod>/<file>, https://cfx-nui-<mod>/<file>     the same, by FiveM's names
//   https://<mod>/<name>                                                         the mod's callback, for its own page
//   anything else                                                                only pages with X3CEF_NETWORK
#include "shared.hpp"

#include <windows.h>

#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#include "include/base/cef_bind.h"
#include "include/base/cef_callback.h"
#include "include/cef_app.h"
#include "include/cef_client.h"
#include "include/cef_parser.h"
#include "include/cef_request_context.h"
#include "include/cef_sandbox_win.h"
#include "include/wrapper/cef_closure_task.h"
#include "include/wrapper/cef_helpers.h"

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

unsigned long g_game = 0;
Shared* g_shared = nullptr;
std::string g_log_path;
bool g_tools = false;
// The mods whose pages may use the network, each between line ends: written by the browser, read in the pages' processes.
constexpr std::size_t kOnlineSize = 16384;
char* g_online = nullptr;

const char kHostAddress[] = "https://x3cef/";
const char kHost[] = R"(<!doctype html><meta charset="utf-8"><title>x3CEF</title>
<style>body{margin:0;overflow:hidden}iframe{position:fixed;inset:0;width:100vw;height:100vh;border:0;background:none;pointer-events:none}iframe.focused{pointer-events:auto}</style>
<script>
'use strict';
const pages = new Map();
let focused = '';
const order = (mod, p) => { p.frame.style.zIndex = mod === focused ? 2147483647 : p.z; };
const x3 = {
  page(mod, url, z, name) {
    x3.remove(mod);
    const frame = document.createElement('iframe');
    const p = {frame, z, origin: '*', ready: false, waiting: []};
    // nui: has no origin that URL knows of; the frame only ever shows the mod's own page or what it may load
    try { const o = new URL(url).origin; if (o !== 'null') p.origin = o; } catch {}
    frame.name = name;
    frame.allow = 'autoplay; clipboard-write; fullscreen; gamepad; local-network-access; local-network; loopback-network';
    frame.onload = () => { p.ready = true; for (const m of p.waiting.splice(0)) frame.contentWindow.postMessage(m, p.origin); if (mod === focused) frame.focus(); };
    frame.src = url;
    pages.set(mod, p);
    order(mod, p);
    frame.classList.toggle('focused', mod === focused);
    document.body.append(frame);
  },
  remove(mod) { pages.get(mod)?.frame.remove(); pages.delete(mod); },
  order(mod, z) { const p = pages.get(mod); if (p) { p.z = z; order(mod, p); } },
  send(mod, data) { const p = pages.get(mod); if (!p) return; if (p.ready) p.frame.contentWindow.postMessage(data, p.origin); else p.waiting.push(data); },
  focus(mod, n) { focused = mod; for (const [name, p] of pages) { p.frame.classList.toggle('focused', name === mod); order(name, p); } if (mod) pages.get(mod)?.frame.focus(); else document.activeElement?.blur(); document.title = n; },
  reload(mod) { for (const [name, p] of pages) if (!mod || name === mod) { p.ready = false; p.frame.src = p.frame.src; } },
};
</script><body></body>)";

void say(const char* format, ...)
{
    FILE* file = nullptr;
    if (fopen_s(&file, g_log_path.c_str(), "a") || !file)
        return;
    SYSTEMTIME now;
    GetLocalTime(&now);
    std::fprintf(file, "%02d:%02d:%02d.%03d browser: ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    va_list arguments;
    va_start(arguments, format);
    std::vfprintf(file, format, arguments);
    va_end(arguments);
    std::fputc('\n', file);
    std::fclose(file);
}

// The textures the game reads, and the copying into them. Used on CEF's UI thread only.
class Pictures {
public:
    bool start(LUID luid)
    {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        HRESULT result = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
        if (SUCCEEDED(result))
            result = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter));
        if (SUCCEEDED(result))
            result = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
        if (SUCCEEDED(result))
            result = device.As(&device_);
        if (SUCCEEDED(result))
            result = context.As(&context_);
        if (SUCCEEDED(result))
            result = device_->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence_));
        if (SUCCEEDED(result)) // the handle stays open: it is what keeps the name alive
            result = fence_->CreateSharedHandle(nullptr, GENERIC_ALL, shared_name(g_game, L"fence").c_str(), &fence_handle_);
        if (FAILED(result))
            say("Direct3D 11 did not start: 0x%08lX", result);
        return SUCCEEDED(result);
    }

    // Copies the page's picture to a free slot and makes it the newest. False when no slot was free.
    // A <select>'s open list is a picture of its own (`list`), kept and put on top of the page's.
    bool take(HANDLE handle, bool list)
    {
        ComPtr<ID3D11Texture2D> from;
        const HRESULT result = device_->OpenSharedResource1(handle, IID_PPV_ARGS(&from));
        if (FAILED(result)) {
            if (!complained_++)
                say("the page's texture could not be opened: 0x%08lX (is the browser on another graphics card?)", result);
            return true; // trying again would not help
        }
        D3D11_TEXTURE2D_DESC shape;
        from->GetDesc(&shape);
        if (list_open_) { // both are needed again when only one of them changes
            keep(list ? list_ : page_, from.Get(), shape);
            if (list) {
                if (!page_)
                    return true;
                from = page_;
                from->GetDesc(&shape);
            }
        } else if (list) {
            return true; // closed meanwhile
        }
        if ((!slots_[0] || shape.Width != shape_.Width || shape.Height != shape_.Height || shape.Format != shape_.Format) && !make(shape))
            return true;

        const std::uint32_t latest = g_shared->latest, held = g_shared->held;
        int slot = 0;
        while (slot < kSlots && ((latest >> 8 == generation_ && (latest & 0xFF) == static_cast<std::uint32_t>(slot)) || (held >> slot & 1)))
            ++slot;
        if (slot == kSlots) {
            ++g_shared->dropped;
            return false;
        }
        context_->CopyResource(slots_[slot].Get(), from.Get());
        if (list_open_ && list_ && list_at_.x >= 0 && list_at_.y >= 0) {
            D3D11_TEXTURE2D_DESC part;
            list_->GetDesc(&part);
            if (list_at_.x < static_cast<int>(shape.Width) && list_at_.y < static_cast<int>(shape.Height)) {
                const D3D11_BOX box{0, 0, 0, std::min(part.Width, shape.Width - list_at_.x), std::min(part.Height, shape.Height - list_at_.y), 1};
                context_->CopySubresourceRegion(slots_[slot].Get(), 0, list_at_.x, list_at_.y, 0, list_.Get(), 0, &box);
            }
        }
        context_->Signal(fence_.Get(), ++value_);
        context_->Flush();
        g_shared->ready[slot] = value_;
        g_shared->latest = generation_ << 8 | static_cast<std::uint32_t>(slot);
        ++g_shared->paints;
        return true;
    }

    void list_open(bool open)
    {
        list_open_ = open;
        list_.Reset();
        page_.Reset();
    }
    void list_place(const CefRect& at) { list_at_ = at; }

private:
    void keep(ComPtr<ID3D11Texture2D>& kept, ID3D11Texture2D* from, const D3D11_TEXTURE2D_DESC& like)
    {
        D3D11_TEXTURE2D_DESC now{};
        if (kept)
            kept->GetDesc(&now);
        if (now.Width != like.Width || now.Height != like.Height || now.Format != like.Format) {
            const D3D11_TEXTURE2D_DESC shape{like.Width, like.Height, 1, 1, like.Format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
            kept.Reset();
            if (FAILED(device_->CreateTexture2D(&shape, nullptr, &kept)))
                return;
        }
        context_->CopyResource(kept.Get(), from);
    }

    bool make(const D3D11_TEXTURE2D_DESC& like)
    {
        for (int i = 0; i < kSlots; ++i) {
            slots_[i].Reset();
            if (handles_[i])
                CloseHandle(handles_[i]);
            handles_[i] = nullptr;
        }
        ++generation_;
        shape_ = like;
        D3D11_TEXTURE2D_DESC shape{like.Width, like.Height, 1, 1, like.Format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
                                   D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
        for (int i = 0; i < kSlots; ++i) {
            ComPtr<IDXGIResource1> resource;
            HRESULT result = device_->CreateTexture2D(&shape, nullptr, &slots_[i]);
            if (SUCCEEDED(result))
                result = slots_[i].As(&resource);
            if (SUCCEEDED(result))
                result = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, shared_name(g_game, L"picture", generation_, i).c_str(), &handles_[i]);
            if (FAILED(result)) {
                say("a shared texture could not be made: 0x%08lX", result);
                slots_[0].Reset();
                return false;
            }
        }
        say("pictures of %ux%u, format %d (generation %u)", like.Width, like.Height, static_cast<int>(like.Format), generation_);
        return true;
    }

    ComPtr<ID3D11Device5> device_;
    ComPtr<ID3D11DeviceContext4> context_;
    ComPtr<ID3D11Fence> fence_;
    HANDLE fence_handle_ = nullptr;
    ComPtr<ID3D11Texture2D> slots_[kSlots];
    HANDLE handles_[kSlots]{};
    D3D11_TEXTURE2D_DESC shape_{};
    unsigned generation_ = 0;
    std::uint64_t value_ = 0;
    int complained_ = 0;
    bool list_open_ = false;
    CefRect list_at_;
    ComPtr<ID3D11Texture2D> list_, page_;
};

struct Page {
    fs::path folder; // empty for a page by address
    std::string file, origin;
    int flags = 0;
    std::string secret; // in its iframe's name, which a page can change: it cannot take another mod's
};
std::mutex g_lock; // for the pages, which are read on Chromium's network threads
std::map<std::string, Page> g_pages;

Page page_of(const std::string& mod)
{
    std::lock_guard held(g_lock);
    const auto found = g_pages.find(mod);
    return found == g_pages.end() ? Page{} : found->second;
}

HANDLE g_to_game = nullptr;
void to_game(const std::string& message)
{
    static std::mutex lock;
    std::lock_guard held(lock);
    DWORD written = 0;
    WriteFile(g_to_game, message.data(), static_cast<DWORD>(message.size()), &written, nullptr);
}

struct Address {
    enum { host, file, call, outside } what = outside;
    std::string mod, path; // the path without its first /, decoded
};

Address read_address(const std::string& url)
{
    CefURLParts parts;
    if (!CefParseURL(url, parts))
        return {};
    const std::string scheme = CefString(&parts.scheme).ToString(), host = CefString(&parts.host).ToString();
    std::string path = CefURIDecode(CefString(&parts.path), true,
                                    static_cast<cef_uri_unescape_rule_t>(UU_SPACES | UU_PATH_SEPARATORS | UU_URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS)).ToString();
    path.erase(0, path.find_first_not_of('/'));
    if (scheme == "x3cef" || scheme == "nui")
        return {Address::file, host, path};
    if (scheme != "https" || host.find('.') != host.npos || !CefString(&parts.port).empty())
        return {};
    if (host == "x3cef")
        return {Address::host, "", path};
    for (const std::string_view prefix : {"x3cef-", "cfx-nui-"})
        if (host.starts_with(prefix))
            return {Address::file, host.substr(prefix.size()), path};
    return good_name(host) ? Address{Address::call, host, path} : Address{};
}

// The mod whose page an origin or address belongs to, "" for none.
std::string mod_of(const std::string& origin)
{
    if (const Address at = read_address(origin); at.what == Address::file)
        return at.mod;
    std::lock_guard held(g_lock);
    for (const auto& [name, page] : g_pages)
        if (!page.origin.empty() && page.origin == origin)
            return name;
    return "";
}

// An iframe's name, x3cef:<mod>:<secret>, as those two; empty for any other name.
std::pair<std::string, std::string> read_name(const std::string& name)
{
    const std::size_t end = name.find(':', 6);
    return name.starts_with("x3cef:") && end != name.npos ? std::pair{name.substr(6, end - 6), name.substr(end + 1)} : std::pair<std::string, std::string>{};
}

// The mod whose iframe a frame is, or is inside of.
std::string mod_of(CefRefPtr<CefFrame> frame)
{
    for (; frame && frame->IsValid() && !frame->IsMain(); frame = frame->GetParent())
        if (const auto [mod, secret] = read_name(frame->GetName()); !secret.empty() && page_of(mod).secret == secret)
            return mod;
    return "";
}

// An answer to one request: from memory, from a file, or later, when the mod has replied.
class Answer : public CefResourceHandler {
public:
    int status = 200;
    std::string mime = "text/plain", body, allow_origin = "*";
    fs::path file; // instead of the body
    std::string reach; // what its page or worker may connect to; empty for a mod with the network
    bool refused = false; // fails, as a server that cannot be reached
    std::string mod, call; // instead of both: the mod's callback

    static void reply(long long id, int status, const std::string& json)
    {
        CefRefPtr<Answer> to;
        {
            std::lock_guard held(waiting_lock_);
            if (const auto found = waiting_.find(id); found != waiting_.end()) {
                to = found->second;
                waiting_.erase(found);
            }
        }
        if (!to)
            return; // the page is gone, or it was answered before
        to->status = status;
        to->body = json;
        to->go_on_->Continue();
    }

    bool Open(CefRefPtr<CefRequest> request, bool& now, CefRefPtr<CefCallback> go_on) override
    {
        now = true;
        if (refused)
            return false;
        if (!mod.empty()) {
            mime = "application/json";
            if (request->GetMethod() == "OPTIONS") // the question before a POST of JSON
                return true;
            std::string sent;
            if (const CefRefPtr<CefPostData> post = request->GetPostData()) {
                CefPostData::ElementVector parts;
                post->GetElements(parts);
                for (const auto& part : parts) {
                    const std::size_t at = sent.size();
                    sent.resize(at + part->GetBytesCount());
                    part->GetBytes(part->GetBytesCount(), sent.data() + at);
                }
            }
            if (sent.size() > (kLongest >> 1)) {
                status = 413;
                return true;
            }
            go_on_ = go_on;
            {
                std::lock_guard held(waiting_lock_);
                id_ = ++last_;
                waiting_[id_] = this;
            }
            now = false;
            to_game(wire(Kind::call, mod, call, id_, sent));
            return true;
        }
        if (!file.empty()) {
            in_ = _wfsopen(file.c_str(), L"rb", _SH_DENYNO);
            std::error_code error;
            left_ = whole_ = static_cast<long long>(fs::file_size(file, error));
            if (!in_ || error) {
                file.clear();
                status = 404;
                return true;
            }
            const std::string range = request->GetHeaderByName("Range"); // sound and video ask for parts
            long long from = 0, till = whole_ - 1;
            const int read = std::sscanf(range.c_str(), "bytes=%lld-%lld", &from, &till);
            if (read >= 1 && range.find(',') == range.npos) {
                if (from < 0) { // the last so many
                    from = std::max(0LL, whole_ + from);
                    till = whole_ - 1;
                }
                till = std::min(till, whole_ - 1);
                if (from > till) {
                    status = 416;
                    left_ = 0;
                } else {
                    status = 206;
                    from_ = from;
                    left_ = till - from + 1;
                    _fseeki64(in_, from, SEEK_SET);
                }
            }
        }
        return true;
    }

    void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& length, CefString&) override
    {
        response->SetStatus(status);
        response->SetMimeType(mime);
        if (mime.starts_with("text/") || mime.ends_with("json") || mime.ends_with("javascript"))
            response->SetCharset("utf-8");
        response->SetHeaderByName("Cache-Control", "no-store", true); // an edited file shows at the next load
        response->SetHeaderByName("Access-Control-Allow-Origin", allow_origin, true);
        response->SetHeaderByName("Access-Control-Allow-Headers", "*, Content-Type", true);
        response->SetHeaderByName("Access-Control-Allow-Methods", "GET, POST, PUT, OPTIONS", true);
        response->SetHeaderByName("X-Content-Type-Options", "nosniff", true);
        if (!reach.empty()) // web sockets do not come past GetResourceRequestHandler; workers and pictures have a policy of their own
            response->SetHeaderByName("Content-Security-Policy", "connect-src " + reach, true);
        if (!file.empty()) {
            response->SetHeaderByName("Accept-Ranges", "bytes", true);
            if (status == 206)
                response->SetHeaderByName("Content-Range", "bytes " + std::to_string(from_) + "-" + std::to_string(from_ + left_ - 1) + "/" + std::to_string(whole_), true);
            length = left_;
        } else {
            length = static_cast<int64_t>(body.size());
        }
    }

    bool Skip(int64_t count, int64_t& skipped, CefRefPtr<CefResourceSkipCallback>) override
    {
        skipped = count; // CEF's way to a range's start; Open has gone there already
        return true;
    }

    bool Read(void* to, int most, int& got, CefRefPtr<CefResourceReadCallback>) override
    {
        if (in_) {
            got = static_cast<int>(std::fread(to, 1, static_cast<std::size_t>(std::min<long long>(most, left_)), in_));
            left_ -= got;
        } else {
            got = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(most), body.size() - at_));
            std::memcpy(to, body.data() + at_, static_cast<std::size_t>(got));
            at_ += static_cast<std::size_t>(got);
        }
        return got > 0;
    }

    void Cancel() override
    {
        std::lock_guard held(waiting_lock_);
        waiting_.erase(id_);
    }
    ~Answer() override
    {
        if (in_)
            std::fclose(in_);
    }

private:
    FILE* in_ = nullptr;
    long long from_ = 0, left_ = 0, whole_ = 0, id_ = 0;
    std::size_t at_ = 0;
    CefRefPtr<CefCallback> go_on_;
    static inline std::mutex waiting_lock_;
    static inline std::map<long long, CefRefPtr<Answer>> waiting_;
    static inline long long last_ = 0;
    IMPLEMENT_REFCOUNTING(Answer);
};

// The file an address names inside the mod's folder; status 404 when there is none, or it leads outside.
void find_file(const std::string& mod, std::string path, Answer& answer)
{
    const Page page = page_of(mod);
    if (!(page.flags & kNetwork)) {
        answer.reach = "'self' x3cef: nui: data: blob: https://" + mod;
        std::lock_guard held(g_lock);
        for (const auto& [name, other] : g_pages) // not https: as such, which WebTransport takes past every handler
            answer.reach += " https://x3cef-" + name + " https://cfx-nui-" + name;
    }
    answer.status = 404;
    answer.body = "not found";
    if (page.folder.empty() || path.find_first_of("\\:") != path.npos || path.find('\0') != path.npos)
        return;
    if (path.empty() || path.back() == '/')
        path += path.empty() ? page.file : "index.html";
    std::error_code error;
    const fs::path root = fs::canonical(page.folder, error);
    if (error)
        return;
    fs::path file = fs::canonical(root / fs::path(std::u8string(path.begin(), path.end())), error);
    // An address without a file is a page's own route (/settings): the page is given and finds its way.
    if (error && path.find('.', path.find_last_of('/') == path.npos ? 0 : path.find_last_of('/')) == path.npos)
        file = fs::canonical(root / fs::path(std::u8string(page.file.begin(), page.file.end())), error);
    if (error || !fs::is_regular_file(file, error))
        return;
    const auto [end, rest] = std::mismatch(root.begin(), root.end(), file.begin(), file.end()); // links and .. are resolved by now
    if (end != root.end())
        return;
    (void)rest;
    std::string kind = file.extension().string();
    std::transform(kind.begin(), kind.end(), kind.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    kind.erase(0, 1);
    const std::string mime = kind == "js" || kind == "mjs" ? "text/javascript" : kind == "wasm" ? "application/wasm" : CefGetMimeType(kind).ToString();
    answer.status = 200;
    answer.mime = mime.empty() ? "application/octet-stream" : mime;
    answer.file = file;
}

// What a request is answered with; null when it may go out to the network.
// `screen`: the page on a screen in the world that asks, which is no iframe.
CefRefPtr<CefResourceHandler> answer(CefRefPtr<CefFrame> frame, const std::string& url, const std::string& initiator, const std::string& screen)
{
    if (url.starts_with("devtools:") || url.starts_with("chrome:") || url.starts_with("data:") || url.starts_with("blob:") || url.starts_with("about:"))
        return nullptr;
    const Address at = read_address(url);
    const CefRefPtr<Answer> out(new Answer);
    const std::string from = mod_of(initiator);
    if (at.what == Address::host) {
        out->status = at.path.empty() ? 200 : 404;
        out->mime = "text/html";
        out->body = at.path.empty() ? kHost : "";
    } else if (at.what == Address::file) {
        find_file(at.mod, at.path, *out);
        if (from.empty() && !initiator.empty())
            out->allow_origin = "https://x3cef"; // a web site inside a mod's page may not read mods' files
        if (out->status == 404)
            say("[%s] not found: %s", at.mod.c_str(), url.c_str());
    } else if (at.what == Address::call && !page_of(at.mod).file.empty()) {
        if (from == at.mod) {
            out->mod = at.mod;
            out->call = at.path;
            out->allow_origin = initiator;
        } else {
            out->status = 403;
            say("[%s] refused: a page may only call its own mod, not %s", from.empty() ? initiator.c_str() : from.c_str(), url.c_str());
        }
    } else {
        const std::string who = !from.empty() ? from : !screen.empty() ? screen : mod_of(frame); // the frame, for a web site or a sandbox inside a mod's page
        if (page_of(who).flags & kNetwork)
            return nullptr;
        out->refused = true;
        say("[%s] refused: the page may not use the network (X3CEF_NETWORK): %s", who.c_str(), url.c_str());
    }
    return out;
}

class Router : public CefResourceRequestHandler {
public:
    Router(std::string initiator, std::string screen) : initiator_(std::move(initiator)), screen_(std::move(screen)) {}
    CefRefPtr<CefResourceHandler> GetResourceHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request) override
    {
        return answer(frame, request->GetURL(), initiator_, screen_);
    }

private:
    const std::string initiator_, screen_;
    IMPLEMENT_REFCOUNTING(Router);
};

bool g_network = true; // whether Chromium has a way out now

// What holds for every page, over the game or on a screen in it: no windows, dialogs, downloads or devices.
class Guest : public CefClient,
              public CefLifeSpanHandler,
              public CefRenderHandler,
              public CefLoadHandler,
              public CefDisplayHandler,
              public CefRequestHandler,
              public CefContextMenuHandler,
              public CefDialogHandler,
              public CefDownloadHandler,
              public CefJSDialogHandler,
              public CefPermissionHandler {
public:
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
    CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
    CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
    CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
    CefRefPtr<CefDialogHandler> GetDialogHandler() override { return this; }
    CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
    CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
    CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }

    bool OnConsoleMessage(CefRefPtr<CefBrowser>, cef_log_severity_t level, const CefString& message, const CefString& source, int line) override
    {
        const std::string from = mod_of(source.ToString());
        say("[%s] %s%s (%s:%d)", from.c_str(), level >= LOGSEVERITY_ERROR ? "error: " : level == LOGSEVERITY_WARNING ? "warning: " : "", message.ToString().c_str(),
            source.ToString().c_str(), line);
        return true;
    }
    void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode error, const CefString& text, const CefString& url) override
    {
        if (error != ERR_ABORTED)
            say("[%s] not loaded: %s: %s", mod_of(frame).c_str(), url.ToString().c_str(), text.ToString().c_str());
    }
    bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString&, const CefString&, cef_window_open_disposition_t, bool, const CefPopupFeatures&, CefWindowInfo&,
                       CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override
    {
        return true; // no windows
    }
    void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams>, CefRefPtr<CefMenuModel> menu) override { menu->Clear(); }
    bool OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode, const CefString&, const CefString&, const std::vector<CefString>&, const std::vector<CefString>&,
                      const std::vector<CefString>&, CefRefPtr<CefFileDialogCallback> callback) override
    {
        callback->Cancel();
        return true;
    }
    bool CanDownload(CefRefPtr<CefBrowser>, const CefString&, const CefString&) override { return false; }
    bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString&, JSDialogType, const CefString& text, const CefString&, CefRefPtr<CefJSDialogCallback>, bool& suppress) override
    {
        say("alert, confirm and prompt show nothing in the game: %s", text.ToString().c_str());
        suppress = true;
        return false;
    }
    bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString&, uint32_t, CefRefPtr<CefMediaAccessCallback> callback) override
    {
        callback->Cancel(); // no camera, microphone or screen
        return true;
    }
    bool OnShowPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t, const CefString&, uint32_t asked, CefRefPtr<CefPermissionPromptCallback> callback) override
    {
        // Chromium asks before a page reaches this PC or the home network, in the host page's name for all of
        // them. Which mods' pages may is settled per request, in answer().
        constexpr std::uint32_t kNear = CEF_PERMISSION_TYPE_LOCAL_NETWORK | CEF_PERMISSION_TYPE_LOOPBACK_NETWORK;
        callback->Continue(g_network && !(asked & ~kNear) ? CEF_PERMISSION_RESULT_ACCEPT : CEF_PERMISSION_RESULT_DENY);
        return true;
    }
};

// A page on a screen in the world: a browser of its own, painted into memory that the game's side copies into a texture.
class Screen : public Guest {
public:
    Screen(std::string name, int number, int width, int height) : name_(std::move(name)), width_(width), height_(height)
    {
        section_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, shared_name(g_game, L"screen", static_cast<unsigned>(number)).c_str());
        block_ = section_ ? static_cast<ScreenBlock*>(MapViewOfFile(section_, FILE_MAP_ALL_ACCESS, 0, 0, screen_block_bytes(width, height))) : nullptr;
    }
    ~Screen() override
    {
        if (block_)
            UnmapViewOfFile(block_);
        if (section_)
            CloseHandle(section_);
    }
    void open(const std::string& url)
    {
        if (!block_) {
            say("[%s] the screen's memory is not there", name_.c_str());
            return;
        }
        origin_ = origin_of(url);
        CefWindowInfo window;
        window.SetAsWindowless(nullptr);
        CefBrowserSettings settings;
        settings.windowless_frame_rate = 30;
        settings.background_color = CefColorSetARGB(255, 0, 0, 0);
        const CefRefPtr<CefDictionaryValue> extra = CefDictionaryValue::Create();
        extra->SetString("mod", name_);
        CefBrowserHost::CreateBrowser(window, this, url, settings, extra, nullptr);
    }
    void close()
    {
        closed_ = true;
        if (browser_)
            browser_->GetHost()->CloseBrowser(true);
    }
    void send(const std::string& json)
    {
        if (closed_)
            return;
        if (!loaded_ || !browser_) {
            waiting_.push_back(json);
            return;
        }
        // Only for the mod's own page: a screen with the network may have gone to a web site.
        const CefRefPtr<CefFrame> frame = browser_->GetMainFrame();
        if (!frame || origin_.empty() || origin_of(frame->GetURL()) != origin_)
            say("[%s] a message was dropped: the screen shows another site", name_.c_str());
        else
            frame->ExecuteJavaScript("window.postMessage(" + json + ",'" + origin_ + "')", "", 0);
    }
    void reload()
    {
        loaded_ = false;
        if (browser_)
            browser_->ReloadIgnoreCache();
    }
    void focus(bool on)
    {
        focused_ = on;
        if (!browser_)
            return;
        browser_->GetHost()->SetFocus(on);
        if (!on)
            browser_->GetHost()->SendMouseMoveEvent(CefMouseEvent(), true);
    }
    void mute(bool on)
    {
        muted_ = on;
        if (browser_)
            browser_->GetHost()->SetAudioMuted(on);
    }
    CefRefPtr<CefBrowserHost> host() const { return browser_ ? browser_->GetHost() : nullptr; }

    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override
    {
        browser_ = browser;
        if (closed_)
            return close();
        if (focused_)
            focus(true);
        if (muted_)
            mute(true);
    }
    // There is no room for a second window: what the player opens in one comes here.
    bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int, const CefString& url, const CefString&, cef_window_open_disposition_t, bool clicked, const CefPopupFeatures&,
                       CefWindowInfo&, CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override
    {
        const Address to = read_address(url);
        if (clicked && frame->IsMain() && to.what == Address::outside && page_of(name_).flags & kNetwork)
            frame->LoadURL(url);
        return true;
    }
    void OnBeforeClose(CefRefPtr<CefBrowser>) override
    {
        browser_ = nullptr;
        closed_ = true;
        loaded_ = false;
        waiting_.clear();
    }
    void OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int status) override
    {
        if (!frame->IsMain())
            return;
        say("[%s] loaded: %s (%d)", name_.c_str(), frame->GetURL().ToString().c_str(), status);
        loaded_ = true;
        for (const std::string& json : std::exchange(waiting_, {}))
            send(json);
    }
    void OnRenderProcessTerminated(CefRefPtr<CefBrowser>, TerminationStatus status, int code, const CefString&) override
    {
        say("[%s] the page's process ended (status %d, code %d)", name_.c_str(), static_cast<int>(status), code);
        if (++ended_ <= 3)
            reload();
    }
    CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>, bool, bool, const CefString& initiator, bool&) override
    {
        return new Router(initiator.ToString(), name_);
    }
    bool OnBeforeBrowse(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool, bool) override
    {
        if (!frame->IsMain())
            return false;
        const Address to = read_address(request->GetURL()); // its own files, or the web for a page that may use it: never another mod's page
        return !(to.what == Address::file && to.mod == name_) && !(to.what == Address::outside && page_of(name_).flags & kNetwork);
    }

    void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override { rect = {0, 0, width_, height_}; }
    // shortcut: a <select>'s open list is not drawn; put it in as Pictures does when a mod needs one.
    void OnPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList&, const void* buffer, int width, int height) override
    {
        if (type != PET_VIEW || width != width_ || height != height_)
            return;
        const std::uint32_t latest = block_->latest, held = block_->held;
        std::uint32_t picture = 0;
        while ((latest && picture == (latest & 3)) || picture + 1 == held)
            ++picture;
        auto* const to = reinterpret_cast<std::uint32_t*>(screen_picture(block_, width, height, picture));
        const auto* const from = static_cast<const std::uint32_t*>(buffer);
        for (int i = 0; i < width * height; ++i)
            to[i] = 0xFF000000 | (from[i] & 0xFF00) | (from[i] >> 16 & 0xFF) | (from[i] & 0xFF) << 16; // red first
        block_->latest = ++painted_ << 2 | picture;
    }

private:
    static std::string origin_of(const CefString& url)
    {
        CefURLParts parts;
        return CefParseURL(url, parts) ? CefString(&parts.origin).ToString() : "";
    }

    const std::string name_;
    std::string origin_; // of the page the mod gave
    const int width_, height_;
    HANDLE section_ = nullptr;
    ScreenBlock* block_ = nullptr;
    CefRefPtr<CefBrowser> browser_;
    std::vector<std::string> waiting_;
    std::uint32_t painted_ = GetTickCount() & 0xFFFFFF; // not a count an earlier browser has left there
    int ended_ = 0;
    bool loaded_ = false, closed_ = false, focused_ = false, muted_ = false;
    IMPLEMENT_REFCOUNTING(Screen);
};

class Client : public Guest {
public:
    explicit Client(LUID luid) { ok_ = pictures_.start(luid); }
    bool ok() const { return ok_; }

    // One message from the game, on the UI thread.
    void take(const Message& m)
    {
        if (!browser_ || !host_ready_) {
            early_.push_back(m);
            return;
        }
        if (moving_ && (m.kind == Kind::key || m.kind == Kind::click || m.kind == Kind::move || m.kind == Kind::wheel)) {
            held_.push_back(m);
            return;
        }
        const CefRefPtr<CefBrowserHost> host = browser_->GetHost();
        auto quoted = [](const std::string& text) {
            const CefRefPtr<CefValue> value = CefValue::Create();
            value->SetString(text);
            return CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString();
        };
        auto run = [&](const std::string& script) { browser_->GetMainFrame()->ExecuteJavaScript(script, kHostAddress, 0); };
        auto at = [&](std::size_t modifiers) {
            CefMouseEvent event;
            event.x = static_cast<int>(m.number(0));
            event.y = static_cast<int>(m.number(1));
            event.modifiers = static_cast<std::uint32_t>(m.number(modifiers));
            return event;
        };
        const std::string& mod = m.text(0);
        const auto typed = screens_.find(on_screen_);
        const CefRefPtr<CefBrowserHost> into = on_screen_.empty() ? host : typed == screens_.end() ? nullptr : typed->second->host(); // where keys and the mouse go
        switch (m.kind) {
        case Kind::page: {
            Page page;
            const std::string& folder = m.text(1);
            page.folder = fs::path(std::u8string(folder.begin(), folder.end()));
            page.file = m.text(2);
            page.flags = static_cast<int>(m.number(3));
            std::string url = page.file;
            if (!folder.empty()) {
                url = "https://x3cef-" + mod + "/" + CefURIEncode(page.file, false).ToString();
            } else {
                const std::size_t slash = url.find('/', url.find("//") + 2);
                page.origin = url.substr(0, slash);
            }
            std::random_device random; // the system's, for secrets
            page.secret = std::to_string(random()) + std::to_string(random()) + std::to_string(random()) + std::to_string(random());
            {
                std::lock_guard held(g_lock);
                g_pages[mod] = page;
            }
            network_as_needed();
            seen_.erase(mod);
            close_screen(mod);
            if (const int number = static_cast<int>(m.number(5))) {
                run("x3.remove(" + quoted(mod) + ")");
                screens_[mod] = new Screen(mod, number, static_cast<int>(m.number(6)), static_cast<int>(m.number(7)));
                screens_[mod]->open(url);
                break;
            }
            run("x3.page(" + quoted(mod) + "," + quoted(url) + "," + std::to_string(m.number(4)) + "," + quoted("x3cef:" + mod + ":" + page.secret) + ")");
            break;
        }
        case Kind::remove: {
            {
                std::lock_guard held(g_lock);
                g_pages.erase(mod);
            }
            network_as_needed();
            close_screen(mod);
            run("x3.remove(" + quoted(mod) + ")");
            break;
        }
        case Kind::order: run("x3.order(" + quoted(mod) + "," + std::to_string(m.number(1)) + ")"); break;
        case Kind::mute:
            if (const auto found = screens_.find(mod); found != screens_.end())
                found->second->mute(m.number(1) != 0);
            break;
        case Kind::message: {
            // Read and written again: only a JSON value ever becomes part of a script.
            const CefRefPtr<CefValue> value = CefParseJSON(m.text(1), JSON_PARSER_RFC);
            const std::string json = value ? CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString() : "";
            if (json.empty())
                say("[%s] x3cef_send: not JSON: %.200s", mod.c_str(), m.text(1).c_str());
            else if (const auto screen = screens_.find(mod); screen != screens_.end())
                screen->second->send(json);
            else
                run("x3.send(" + quoted(mod) + "," + json + ")");
            break;
        }
        case Kind::answer: Answer::reply(m.number(0), static_cast<int>(m.number(1)), m.text(2)); break;
        case Kind::focus: {
            if (const auto before = screens_.find(on_screen_); before != screens_.end() && on_screen_ != mod)
                before->second->focus(false);
            const auto screen = screens_.find(mod);
            on_screen_ = screen == screens_.end() ? "" : mod;
            if (screen != screens_.end())
                screen->second->focus(true);
            const std::string page = on_screen_.empty() ? mod : ""; // the iframe that has it
            host->SetFocus(!page.empty());
            // Focus crosses processes, and what is typed meanwhile would be lost. The host page sets its title once
            // it has moved the focus; input waits for that, or for half a second if it never comes.
            moving_ = ++focus_;
            run("x3.focus(" + quoted(page) + "," + std::to_string(focus_) + ")");
            CefPostDelayedTask(TID_UI, base::BindOnce(&Client::moved, this, focus_), 500);
            break;
        }
        case Kind::key: {
            CefKeyEvent key;
            key.type = static_cast<cef_key_event_type_t>(m.number(0));
            key.windows_key_code = static_cast<int>(m.number(1));
            key.native_key_code = static_cast<int>(m.number(2));
            key.modifiers = static_cast<std::uint32_t>(m.number(3));
            key.character = key.unmodified_character = static_cast<char16_t>(m.number(4));
            if (into)
                into->SendKeyEvent(key);
            break;
        }
        case Kind::move: if (into) into->SendMouseMoveEvent(at(2), false); break;
        case Kind::leave: if (into) into->SendMouseMoveEvent(CefMouseEvent(), true); break;
        case Kind::click: if (into) into->SendMouseClickEvent(at(2), static_cast<cef_mouse_button_type_t>(m.number(3)), m.number(4) != 0, static_cast<int>(m.number(5))); break;
        case Kind::wheel: if (into) into->SendMouseWheelEvent(at(2), static_cast<int>(m.number(3)), static_cast<int>(m.number(4))); break;
        case Kind::devtools: {
            CefWindowInfo window;
            window.SetAsPopup(nullptr, "x3CEF developer tools");
            host->ShowDevTools(window, nullptr, CefBrowserSettings(), CefPoint());
            break;
        }
        case Kind::reload:
            for (const auto& [name, screen] : screens_)
                if (mod.empty() || name == mod)
                    screen->reload();
            run("x3.reload(" + quoted(mod) + ")"); break;
        default: break;
        }
    }

    void OnTitleChange(CefRefPtr<CefBrowser>, const CefString& title) override { moved(std::atoi(title.ToString().c_str())); }
    void moved(int focus)
    {
        if (!moving_ || focus != moving_)
            return;
        moving_ = 0;
        for (const Message& m : std::exchange(held_, {}))
            take(m);
    }

    // Chromium's way out: nowhere, until a page that may use the network comes.
    void network(bool on)
    {
        if (on == g_network)
            return;
        g_network = on;
        set(CefRequestContext::GetGlobalContext(), "proxy", way_out(on));
    }

    void network_as_needed()
    {
        std::string mods = "\n";
        {
            std::lock_guard held(g_lock);
            for (const auto& [mod, page] : g_pages)
                if (page.flags & kNetwork)
                    mods += mod + "\n";
        }
        if (g_online && mods.size() < kOnlineSize)
            std::memcpy(g_online, mods.c_str(), mods.size() + 1);
        network(mods.size() > 1);
    }

    // What Chromium itself would send, for no page: these stay off with X3CEF_NETWORK too.
    void no_calls_home()
    {
        const CefRefPtr<CefPreferenceManager> own = CefPreferenceManager::GetGlobalPreferenceManager(), pages = CefRequestContext::GetGlobalContext();
        set(own, "proxy", way_out(false)); // its own connections (updates) do not take the pages' way
        const CefRefPtr<CefValue> off = CefValue::Create(), never = CefValue::Create();
        off->SetBool(false);
        never->SetInt(2);
        set(pages, "net.network_prediction_options", never); // no looking up or connecting ahead (<link rel=preconnect>), which no handler sees
        set(own, "component_updates.component_updates_enabled", off);
        for (const char* name : {"autofill.profile_enabled", "autofill.credit_card_enabled", "credentials_enable_service", "search.suggest_enabled", "safebrowsing.enabled"})
            set(pages, name, off);
    }

    // Drawing
    void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override { rect = {0, 0, static_cast<int>(width_), static_cast<int>(height_)}; }
    void OnPaint(CefRefPtr<CefBrowser>, PaintElementType, const RectList&, const void*, int, int) override
    {
        if (!painted_by_cpu_++)
            say("Chromium gives no shared textures here (it paints without the graphics card): nothing will be shown");
    }
    void OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList&, const CefAcceleratedPaintInfo& info) override
    {
        if (!pictures_.take(info.shared_texture_handle, type == PET_POPUP))
            CefPostDelayedTask(TID_UI, base::BindOnce([](CefRefPtr<CefBrowser> b) { b->GetHost()->Invalidate(PET_VIEW); }, browser), 8); // or a still page would stay old
    }
    void OnPopupShow(CefRefPtr<CefBrowser> browser, bool show) override
    {
        pictures_.list_open(show);
        browser->GetHost()->Invalidate(PET_VIEW);
    }
    void OnPopupSize(CefRefPtr<CefBrowser>, const CefRect& rect) override { pictures_.list_place(rect); }
    bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo&) override
    {
        Shape shape = Shape::arrow;
        switch (type) {
        case CT_HAND: case CT_GRAB: case CT_GRABBING: shape = Shape::hand; break;
        case CT_IBEAM: case CT_VERTICALTEXT: shape = Shape::text; break;
        case CT_CROSS: case CT_CELL: shape = Shape::cross; break;
        case CT_WAIT: case CT_PROGRESS: shape = Shape::wait; break;
        case CT_HELP: shape = Shape::help; break;
        case CT_EASTRESIZE: case CT_WESTRESIZE: case CT_EASTWESTRESIZE: case CT_COLUMNRESIZE: shape = Shape::across; break;
        case CT_NORTHRESIZE: case CT_SOUTHRESIZE: case CT_NORTHSOUTHRESIZE: case CT_ROWRESIZE: shape = Shape::down; break;
        case CT_NORTHWESTRESIZE: case CT_SOUTHEASTRESIZE: case CT_NORTHWESTSOUTHEASTRESIZE: shape = Shape::fall; break;
        case CT_NORTHEASTRESIZE: case CT_SOUTHWESTRESIZE: case CT_NORTHEASTSOUTHWESTRESIZE: shape = Shape::rise; break;
        case CT_MOVE: shape = Shape::move; break;
        case CT_NOTALLOWED: case CT_NODROP: shape = Shape::no; break;
        case CT_NONE: shape = Shape::none; break;
        default: break; // shortcut: a page's own cursor picture (cursor: url(...)) shows as the arrow
        }
        to_game(wire(Kind::cursor, static_cast<int>(shape)));
        return true;
    }

    // Loading
    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override
    {
        if (browser_)
            return;
        browser_ = browser;
        watch();
    }
    void OnBeforeClose(CefRefPtr<CefBrowser> browser) override
    {
        if (!browser_ || !browser->IsSame(browser_))
            return;
        browser_ = nullptr;
        CefQuitMessageLoop();
    }
    void OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int status) override
    {
        if (!frame->IsMain()) {
            say("[%s] loaded: %s (%d)", mod_of(frame).c_str(), frame->GetURL().ToString().c_str(), status);
            return;
        }
        host_ready_ = true;
        for (const Message& m : std::exchange(early_, {}))
            take(m);
    }
    void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int code, const CefString&) override
    {
        // The host page or one mod's process; which is not said. Ending here has x3CEF.dll start afresh and register every page again.
        say("a page's process ended (status %d, code %d)", static_cast<int>(status), code);
        browser->GetHost()->CloseBrowser(true);
    }

    // What pages may do
    CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>, bool, bool, const CefString& initiator, bool&) override
    {
        return new Router(initiator.ToString(), "");
    }
    bool OnBeforeBrowse(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool, bool) override
    {
        return frame->IsMain() && request->GetURL() != kHostAddress; // no page takes the others' place
    }
    // Ten times a second: ends with the game, follows its size and, with the developer tools on, edited files.
    void watch()
    {
        CEF_REQUIRE_UI_THREAD();
        if (!browser_)
            return;
        if (WaitForSingleObject(game_, 0) != WAIT_TIMEOUT) {
            browser_->GetHost()->CloseBrowser(true);
            return;
        }
        const std::uint32_t width = g_shared->width, height = g_shared->height;
        if (width && height && (width != width_ || height != height_)) {
            width_ = width;
            height_ = height;
            browser_->GetHost()->WasResized();
        }
        if (g_tools && ++ticks_ % 5 == 0)
            look_for_edits();
        CefPostDelayedTask(TID_UI, base::BindOnce(&Client::watch, this), 100);
    }

private:
    void close_screen(const std::string& mod)
    {
        if (const auto found = screens_.find(mod); found != screens_.end()) {
            found->second->close();
            screens_.erase(found);
        }
    }
    static CefRefPtr<CefValue> way_out(bool on)
    {
        const CefRefPtr<CefDictionaryValue> proxy = CefDictionaryValue::Create();
        proxy->SetString("mode", on ? "system" : "fixed_servers");
        if (!on) {
            proxy->SetString("server", "127.0.0.1:9"); // the port that by custom discards
            proxy->SetString("bypass_list", "<-loopback>");
        }
        const CefRefPtr<CefValue> value = CefValue::Create();
        value->SetDictionary(proxy);
        return value;
    }
    static void set(CefRefPtr<CefPreferenceManager> of, const char* name, CefRefPtr<CefValue> value)
    {
        CefString error;
        if (!of->SetPreference(name, value, error))
            say("Chromium's setting %s could not be made: %s", name, error.ToString().c_str());
    }

    void look_for_edits()
    {
        std::map<std::string, Page> pages;
        {
            std::lock_guard held(g_lock);
            pages = g_pages;
        }
        for (const auto& [mod, page] : pages) {
            if (page.folder.empty())
                continue;
            long long sum = 0; // of every file's time and size: changes with any edit, new file or deletion
            std::error_code error;
            for (fs::recursive_directory_iterator it(page.folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
                if (it->path().filename() == L"node_modules") {
                    it.disable_recursion_pending();
                    continue;
                }
                std::error_code gone;
                if (it->is_regular_file(gone))
                    sum = sum * 31 + it->last_write_time(gone).time_since_epoch().count() + static_cast<long long>(it->file_size(gone));
            }
            const auto [seen, first] = seen_.try_emplace(mod, sum);
            if (!first && seen->second != sum) {
                seen->second = sum;
                say("[%s] its files changed; loading it again", mod.c_str());
                Message again;
                again.kind = Kind::reload;
                again.fields = {mod};
                take(again);
            }
        }
    }

    Pictures pictures_;
    std::map<std::string, CefRefPtr<Screen>> screens_;
    std::string on_screen_; // the one that has the keyboard and the mouse
    CefRefPtr<CefBrowser> browser_;
    std::vector<Message> early_; // came before the host page was there
    std::vector<Message> held_;  // input that came while the focus was moving
    int focus_ = 0, moving_ = 0;
    std::map<std::string, long long> seen_;
    HANDLE game_ = OpenProcess(SYNCHRONIZE, FALSE, g_game);
    std::uint32_t width_ = g_shared->width, height_ = g_shared->height;
    int painted_by_cpu_ = 0, ticks_ = 0;
    bool ok_ = false, host_ready_ = false;
    IMPLEMENT_REFCOUNTING(Client);
};

// GetParentResourceName(), as in FiveM: the name of the mod whose page this is.
class NameOf : public CefV8Handler {
public:
    explicit NameOf(std::string mod) : mod_(std::move(mod)) {}
    bool Execute(const CefString&, CefRefPtr<CefV8Value>, const CefV8ValueList&, CefRefPtr<CefV8Value>& result, CefString&) override
    {
        result = CefV8Value::CreateString(mod_);
        return true;
    }

private:
    const std::string mod_;
    IMPLEMENT_REFCOUNTING(NameOf);
};

class App : public CefApp, public CefBrowserProcessHandler, public CefRenderProcessHandler, public CefRequestContextHandler {
public:
    std::function<void()> ready;

    CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
    CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override { return this; }

    void OnBeforeCommandLineProcessing(const CefString& type, CefRefPtr<CefCommandLine> line) override
    {
        if (!type.empty())
            return;
        // The browser must draw on the game's graphics card, or its textures cannot be opened there.
        line->AppendSwitchWithValue("use-adapter-luid", line->GetSwitchValue("luid"));
        // Not a browser for surfing: none of the extensions the player's Chrome has registered, and no calls home.
        for (const char* off : {"disable-extensions", "disable-background-networking", "disable-component-update", "disable-sync", "no-first-run"})
            line->AppendSwitch(off);
        line->AppendSwitchWithValue("disable-features", "AutofillServerCommunication"); // it sends pages' forms to Google
        line->AppendSwitchWithValue("force-webrtc-ip-handling-policy", "disable_non_proxied_udp");
        line->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required"); // sounds, as in FiveM
        line->AppendSwitchWithValue("remote-allow-origins", "http://localhost:13172,http://127.0.0.1:13172");
    }
    void OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) override
    {
        for (const char* scheme : {"x3cef", "nui"})
            registrar->AddCustomScheme(scheme, CEF_SCHEME_OPTION_STANDARD | CEF_SCHEME_OPTION_SECURE | CEF_SCHEME_OPTION_CORS_ENABLED | CEF_SCHEME_OPTION_FETCH_ENABLED);
    }
    void OnBeforeChildProcessLaunch(CefRefPtr<CefCommandLine> line) override { line->AppendSwitchWithValue("game", std::to_string(g_game)); }
    void OnContextInitialized() override { ready(); }
    void OnBrowserCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDictionaryValue> extra) override
    {
        if (extra && extra->HasKey("mod"))
            screens_[browser->GetIdentifier()] = extra->GetString("mod");
    }
    void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefV8Context> context) override
    {
        std::string mod;
        if (const Address at = read_address(frame->GetURL()); at.what == Address::file)
            mod = at.mod;
        else
            mod = read_name(frame->GetName()).first;
        if (const auto screen = screens_.find(browser->GetIdentifier()); mod.empty() && frame->IsMain() && screen != screens_.end())
            mod = screen->second;
        // Calls (WebRTC) reach the network past every handler and policy, so only pages that may use it have them.
        if (!may_call(frame))
            for (const char* name : {"RTCPeerConnection", "webkitRTCPeerConnection"})
                context->GetGlobal()->DeleteValue(name);
        if (!mod.empty())
            context->GetGlobal()->SetValue("GetParentResourceName", CefV8Value::CreateFunction("GetParentResourceName", new NameOf(mod)), V8_PROPERTY_ATTRIBUTE_NONE);
    }

private:
    // By the nearest address around the frame: an empty or made-up one (about:, data:, blob:) is its parent's doing.
    static bool may_call(CefRefPtr<CefFrame> frame)
    {
        for (; frame; frame = frame->GetParent()) {
            const std::string url = frame->GetURL();
            if (const Address at = read_address(url); at.what == Address::file)
                return g_online && std::strstr(g_online, ("\n" + at.mod + "\n").c_str());
            if (url.starts_with("http"))
                return read_address(url).what == Address::outside; // a web site: only a mod with the network can have loaded it
        }
        return false;
    }
    std::map<int, std::string> screens_; // in a page's process: the browsers that are screens in the world
    IMPLEMENT_REFCOUNTING(App);
};

std::wstring own_folder()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return std::wstring(path).substr(0, std::wstring(path).find_last_of(L'\\') + 1);
}

} // namespace

CEF_BOOTSTRAP_EXPORT int RunWinMain(HINSTANCE self, LPWSTR, int, void* sandbox, cef_version_info_t*)
{
    const CefMainArgs arguments(self);
    const CefRefPtr<App> app(new App);
    const CefRefPtr<CefCommandLine> line = CefCommandLine::CreateCommandLine();
    line->InitFromString(GetCommandLineW());
    auto number = [&](const char* name) { return std::strtoull(line->GetSwitchValue(name).ToString().c_str(), nullptr, 10); };
    g_game = static_cast<unsigned long>(number("game"));
    if (line->GetSwitchValue("type") == "renderer") // now: the sandbox closes in CefExecuteProcess
        if (const HANDLE online = OpenFileMappingW(FILE_MAP_READ, FALSE, shared_name(g_game, L"online").c_str()))
            g_online = static_cast<char*>(MapViewOfFile(online, FILE_MAP_READ, 0, 0, kOnlineSize));
    const int code = CefExecuteProcess(arguments, app, sandbox); // Chromium's helper processes come this way too
    if (code >= 0)
        return code;

    const std::wstring folder = own_folder();
    g_log_path = CefString(folder + L"browser.log").ToString();
    DeleteFileW((folder + L"browser.log").c_str());
    LUID luid{};
    if (std::sscanf(line->GetSwitchValue("luid").ToString().c_str(), "%ld,%lu", &luid.HighPart, &luid.LowPart) != 2) {
        say("x3CEF.dll starts this program; it does nothing alone");
        return 1;
    }
    const HANDLE block = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, shared_name(g_game, L"block").c_str());
    g_shared = block ? static_cast<Shared*>(MapViewOfFile(block, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared))) : nullptr;
    if (!g_shared || g_shared->magic != kMagic) {
        say("the game's block is missing or of another x3CEF version");
        return 1;
    }
    if (const HANDLE online = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kOnlineSize, shared_name(g_game, L"online").c_str()))
        g_online = static_cast<char*>(MapViewOfFile(online, FILE_MAP_WRITE, 0, 0, kOnlineSize));
    const HANDLE from_game = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(number("in")));
    g_to_game = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(number("out")));
    SetHandleInformation(from_game, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(g_to_game, HANDLE_FLAG_INHERIT, 0);
    g_tools = line->HasSwitch("devtools");

    CefSettings settings;
    settings.windowless_rendering_enabled = true;
    settings.no_sandbox = sandbox == nullptr;
    if (settings.no_sandbox)
        say("Chromium's sandbox is off: x3cef-browser.exe is not CEF's bootstrap.exe");
    if (g_tools)
        settings.remote_debugging_port = 13172; // FiveM's; on this PC only
    CefString(&settings.root_cache_path) = folder + L"cache";
    CefString(&settings.log_file) = folder + L"chromium.log";
    settings.log_severity = LOGSEVERITY_ERROR;

    CefRefPtr<Client> client;
    app->ready = [&] {
        client = new Client(luid);
        if (!client->ok()) {
            CefQuitMessageLoop();
            return;
        }
        client->network(false);
        client->no_calls_home();
        CefWindowInfo window;
        window.SetAsWindowless(nullptr);
        window.shared_texture_enabled = true;
        CefBrowserSettings browser;
        browser.windowless_frame_rate = 60;
        CefBrowserHost::CreateBrowser(window, client, kHostAddress, browser, nullptr, nullptr);
        std::thread([client, from_game] {
            auto read = [from_game](void* to, std::uint32_t size) {
                for (DWORD got = 0; size; size -= got, to = static_cast<char*>(to) + got)
                    if (!ReadFile(from_game, to, size, &got, nullptr) || !got)
                        return false;
                return true;
            };
            for (Message m; next_message(read, m);)
                CefPostTask(TID_UI, base::BindOnce(&Client::take, client, m));
        }).detach(); // it ends with the pipe, which is the game's end
    };
    if (!CefInitialize(arguments, settings, app, sandbox)) {
        say("Chromium did not start (code %d)", CefGetExitCode());
        return 1;
    }
    CefRunMessageLoop();
    const bool worked = client && client->ok();
    // Not CefShutdown: the reader still holds the client, and there is nothing left to save or tidy.
    TerminateProcess(GetCurrentProcess(), worked ? 0 : 1);
    return 0;
}
