#include "thumbs.h"

#include <shlwapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "../core/net.h"
#include "../core/util.h"

namespace ea::ui {

using Microsoft::WRL::ComPtr;

static Picture decode(const std::string& data, int w, int h) {
    ComPtr<IWICImagingFactory> f;
    ComPtr<IStream> s;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICBitmapScaler> sc;
    ComPtr<IWICFormatConverter> cv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(f.GetAddressOf())))) return {};
    s.Attach(SHCreateMemStream((const BYTE*)data.data(), (UINT)data.size()));
    if (!s || FAILED(f->CreateDecoderFromStream(s.Get(), nullptr, WICDecodeMetadataCacheOnDemand, dec.GetAddressOf())) ||
        FAILED(dec->GetFrame(0, frame.GetAddressOf())))
        return {};
    UINT sw = 0, sh = 0;
    frame->GetSize(&sw, &sh);
    if (!sw || !sh) return {};
    // Crop to 16:9 (YouTube's 4:3 thumbnails carry black bars).
    WICRect rc{0, 0, (INT)sw, (INT)sh};
    double target = (double)w / h;
    if ((double)sw / sh < target) {
        rc.Height = (INT)(sw / target);
        rc.Y = (INT)(sh - rc.Height) / 2;
    } else {
        rc.Width = (INT)(sh * target);
        rc.X = (INT)(sw - rc.Width) / 2;
    }
    std::vector<BYTE> pixels((size_t)w * h * 4);
    if (FAILED(f->CreateBitmapClipper(clip.GetAddressOf())) || FAILED(clip->Initialize(frame.Get(), &rc)) || FAILED(f->CreateBitmapScaler(sc.GetAddressOf())) ||
        FAILED(sc->Initialize(clip.Get(), w, h, WICBitmapInterpolationModeFant)) || FAILED(f->CreateFormatConverter(cv.GetAddressOf())) ||
        FAILED(cv->Initialize(sc.Get(), GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(cv->CopyPixels(nullptr, w * 4, (UINT)pixels.size(), pixels.data())))
        return {};
    return bitmapFromBgra(pixels.data(), w, h);
}

void Thumbs::start(std::function<void()> onReady) {
    onReady_ = std::move(onReady);
    for (int i = 0; i < 2; i++) threads_.emplace_back(&Thumbs::worker, this);
}

void Thumbs::stop() {
    stop_ = true;
    cv_.notify_all();
    for (auto& t : threads_) t.join();
    threads_.clear();
    cache_.clear();
}

void Thumbs::setSize(int w, int h) {
    std::lock_guard<std::mutex> lk(mu_);
    if (w == w_ && h == h_) return;
    w_ = w;
    h_ = h;
    cache_.clear();
    order_.clear();
}

HBITMAP Thumbs::get(const std::string& url) {
    if (url.empty()) return nullptr;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = cache_.find(url);
    if (it != cache_.end()) return it->second.get();
    if (!pending_[url]) {
        pending_[url] = true;
        todo_.push_front(url);  // newest first: the rows on screen now
        if (todo_.size() > 200) {
            pending_.erase(todo_.back());
            todo_.pop_back();
        }
        cv_.notify_one();
    }
    return nullptr;
}

void Thumbs::worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (!stop_) {
        std::string url;
        int w, h;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return stop_ || !todo_.empty(); });
            if (stop_) break;
            url = todo_.front();
            todo_.pop_front();
            w = w_;
            h = h_;
        }
        std::string body;
        bool loaded = false;
        Picture b;
        if (url.compare(0, 6, "local:") == 0) {
            ComPtr<IShellItemImageFactory> factory;
            HBITMAP image = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(widen(url.substr(6)).c_str(), nullptr, IID_PPV_ARGS(factory.GetAddressOf()))) &&
                SUCCEEDED(factory->GetImage({w, h}, SIIGBF_THUMBNAILONLY, &image)))
                b.reset(image);
        } else {
            auto r = httpGet(widen(url), &body, L"", nullptr, &stop_, 4u << 20);
            if (r.ok) b = decode(body, w, h);
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            pending_.erase(url);
            if (w != w_ || h != h_) {  // the window moved to another scale meanwhile: load it again at the new size
                pending_[url] = true;
                todo_.push_front(url);
                continue;
            }
            loaded = !!b;
            cache_[url] = std::move(b);  // a failed load is cached as empty: no retry storm
            order_.push_back(url);
            while (order_.size() > 400) {
                cache_.erase(order_.front());
                order_.pop_front();
            }
        }
        if (loaded && onReady_) onReady_();
    }
    CoUninitialize();
}

}  // namespace ea::ui
