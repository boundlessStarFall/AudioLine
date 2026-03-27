/**
 * AudioLevelMeter - 音频电平可视化工具
 * 技术栈: Win32 API + WASAPI + Direct2D
 */

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <commctrl.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <vector>
#include <cmath>
#include <string>
#include <atomic>
#include <thread>
#include <mutex>
#include <complex>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include"resource.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "comctl32.lib")

HINSTANCE g_hInst;

 // 音频捕获类前置声明
class AudioCapture;
// (debug helper removed)

// ==================== 全局状态 ====================

struct AppState {
    HWND hwnd = nullptr;
    ID2D1Factory* d2dFactory = nullptr;
    ID2D1DCRenderTarget* renderTarget = nullptr;
    IDWriteFactory* writeFactory = nullptr;
    IDWriteTextFormat* textFormat = nullptr;

    // 窗口变换状态
    bool isDragging = false;
    bool isResizing = false;
    bool isRotating = false;
    POINT dragStart{};
    RECT windowStart{};
    float rotationAngle = 0.0f;  // 旋转角度（度）
    float scale = 1.0f;

    // 功能开关
    bool alwaysOnTop = false;
    bool showSettings = false;
    bool showDbScale = false; // 对数刻度与 dB 刻度/标签开关（可在设置中关闭）
    bool isPlaying = false;

    // 音频数据
    std::vector<float> audioLevels;  // 各频段电平 (0.0 - 1.0)
    std::mutex audioMutex;
    std::vector<float> displayLevels; // 用于渲染的平滑显示值

    // 设置
    int barCount = 2;           // 电平条数量（默认左右声道）
    float barGap = 2.0f;         // 条间距
    int refreshRate = 60;        // 刷新率

    // 颜色
    D2D1_COLOR_F colorLow = { 0.0f, 1.0f, 0.0f, 1.0f };    // 绿色
    D2D1_COLOR_F colorMid = { 1.0f, 1.0f, 0.0f, 1.0f };    // 黄色
    D2D1_COLOR_F colorHigh = { 1.0f, 0.0f, 0.0f, 1.0f };   // 红色
    // 电平条整体透明度（0.0 - 1.0） 可通过设置窗口调整
    float barAlpha = 1.0f;
    // 离屏分层窗口相关 GDI 资源
    HBITMAP hLayerBitmap = nullptr;
    HDC hMemDC = nullptr;
    HGDIOBJ hOldBitmap = nullptr;
    SIZE layerSize = {0,0};
    // 缓存 Direct2D 画刷（由 CreateRenderTarget 创建/释放）
    ID2D1SolidColorBrush* barBrush = nullptr;
    ID2D1SolidColorBrush* fadeBrush = nullptr;
};


static AppState g_app;

// Settings file helpers
static std::wstring GetSettingsPath() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path);
    size_t pos = p.find_last_of(L'.');
    if (pos != std::wstring::npos) p = p.substr(0, pos);
    p += L".ini";
    return p;
}

static void LoadSettings(int &outX, int &outY, int &outW, int &outH) {
    std::wstring ini = GetSettingsPath();
    const wchar_t* section = L"Settings";
    // defaults
    outX = CW_USEDEFAULT; outY = CW_USEDEFAULT; outW = 100; outH = 400;

    // read ints
    outW = GetPrivateProfileIntW(section, L"Width", outW, ini.c_str());
    outH = GetPrivateProfileIntW(section, L"Height", outH, ini.c_str());
    outX = GetPrivateProfileIntW(section, L"Left", outX, ini.c_str());
    outY = GetPrivateProfileIntW(section, L"Top", outY, ini.c_str());
    g_app.barCount = GetPrivateProfileIntW(section, L"BarCount", g_app.barCount, ini.c_str());
    g_app.showDbScale = GetPrivateProfileIntW(section, L"ShowDbScale", g_app.showDbScale ? 1 : 0, ini.c_str()) != 0;
    // floats as string
    wchar_t buf[64];
    GetPrivateProfileStringW(section, L"BarAlpha", L"100", buf, (int)_countof(buf), ini.c_str());
    float alpha = (float)_wtof(buf);
    if (alpha < 0.0f) alpha = 0.0f; if (alpha > 100.0f) alpha = 100.0f;
    g_app.barAlpha = alpha / 100.0f;
}

static void SaveSettings(HWND hwnd) {
    std::wstring ini = GetSettingsPath();
    const wchar_t* section = L"Settings";
    wchar_t buf[64];
    // write ints
    RECT wr = {};
    if (hwnd) GetWindowRect(hwnd, &wr);
    int left = wr.left; int top = wr.top; int width = (wr.right - wr.left); int height = (wr.bottom - wr.top);
    if (left == 0 && top == 0 && width == 0 && height == 0) {
        // fallback: do not overwrite if invalid
    }
    else {
        swprintf_s(buf, L"%d", left); WritePrivateProfileStringW(section, L"Left", buf, ini.c_str());
        swprintf_s(buf, L"%d", top); WritePrivateProfileStringW(section, L"Top", buf, ini.c_str());
        swprintf_s(buf, L"%d", width); WritePrivateProfileStringW(section, L"Width", buf, ini.c_str());
        swprintf_s(buf, L"%d", height); WritePrivateProfileStringW(section, L"Height", buf, ini.c_str());
    }
    swprintf_s(buf, L"%d", g_app.barCount); WritePrivateProfileStringW(section, L"BarCount", buf, ini.c_str());
    swprintf_s(buf, L"%d", g_app.showDbScale ? 1 : 0); WritePrivateProfileStringW(section, L"ShowDbScale", buf, ini.c_str());
    swprintf_s(buf, L"%d", (int)(g_app.barAlpha * 100.0f)); WritePrivateProfileStringW(section, L"BarAlpha", buf, ini.c_str());
}

// ==================== 音频捕获实现 ====================

class AudioCapture {
public:
    AudioCapture() = default;
    ~AudioCapture() { Stop(); ReleaseCom(); }

    bool Initialize() {
        // 注意: 不在此处初始化 COM，捕获线程内会自行调用 CoInitializeEx
        HRESULT hr = S_OK;
        // 获取默认音频设备
        IMMDeviceEnumerator* enumerator = nullptr;
        hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr, CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            (void**)&enumerator
        );
        if (FAILED(hr)) return false;

        hr = enumerator->GetDefaultAudioEndpoint(
            eRender, eConsole, &device_
        );
        enumerator->Release();

        if (FAILED(hr)) return false;

        // 激活音频客户端
        hr = device_->Activate(
            __uuidof(IAudioClient), CLSCTX_ALL,
            nullptr, (void**)&audioClient_
        );
        if (FAILED(hr)) return false;

        // 获取混音格式并记录通道数/样本格式（用于捕获线程的转换）
        WAVEFORMATEX* format = nullptr;
        hr = audioClient_->GetMixFormat(&format);
        if (FAILED(hr)) return false;

        channels_ = format->nChannels;
        // 初始化每通道电平容器
        currentLevels_.assign(channels_, 0.0f);
        // 处理 WAVE_FORMAT_EXTENSIBLE：检查 SubFormat 来判断是否为 float，并记录位深
        bitsPerSample_ = format->wBitsPerSample;
        if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            WAVEFORMATEXTENSIBLE* wfxt = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(format);
            // SubFormat GUID 匹配 IEEE float?
            if (IsEqualGUID(wfxt->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
                isFloat_ = true;
            }
            else {
                isFloat_ = false;
            }
        }
        else {
            isFloat_ = (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
        }


        // 初始化共享模式 (循环捕获)。使用事件回调以便等待而不是轮询
        DWORD streamFlags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        hr = audioClient_->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            streamFlags,
            0, 0, format, nullptr
        );
        if (FAILED(hr)) {
            CoTaskMemFree(format);
            return false;
        }




        // 获取捕获客户端
        hr = audioClient_->GetService(
            __uuidof(IAudioCaptureClient),
            (void**)&captureClient_
        );
        CoTaskMemFree(format);

        if (FAILED(hr)) return false;

        // 创建事件用于等待音频数据
        eventHandle_ = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (eventHandle_) {
            audioClient_->SetEventHandle(eventHandle_);
        }

        return true;
    }

    void Start() {
        if (running_) return;
        running_ = true;
        // 启动捕获线程；线程内会执行 CoInitializeEx
        captureThread_ = std::thread(&AudioCapture::CaptureLoop, this);
        // 在启动线程后开始音频客户端
        if (audioClient_) audioClient_->Start();
    }

    void Stop() {
        running_ = false;
        if (captureThread_.joinable()) {
            captureThread_.join();
        }
        if (audioClient_) {
            audioClient_->Stop();
        }
        // 释放 COM 资源
        ReleaseCom();
    }

    std::vector<float> GetLevels() {
        std::lock_guard<std::mutex> lock(levelsMutex_);
        return currentLevels_;
    }

private:
    void CaptureLoop() {
        UINT32 packetLength = 0;
        BYTE* data = nullptr;
        UINT32 framesAvailable = 0;
        DWORD flags = 0;

        // 每通道历史平滑值
        std::vector<float> history;

        // 初始化 COM 在捕获线程中
        HRESULT hrCoInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hrCoInit)) {
            // 初始化失败，直接退出线程
            return;
        }

        // 确保 history 大小与通道数一致
        history.assign(channels_, 0.0f);

        while (running_) {
            // 等待事件（如果可用）以避免忙等
            if (eventHandle_) {
                DWORD wait = WaitForSingleObject(eventHandle_, 500);
                if (wait != WAIT_OBJECT_0) continue;
            }
            else {
                Sleep(10);
            }

            // 读取所有可用的数据包
            HRESULT hr = S_OK;
            hr = captureClient_->GetNextPacketSize(&packetLength);
            while (SUCCEEDED(hr) && packetLength > 0 && running_) {
                hr = captureClient_->GetBuffer(&data, &framesAvailable, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;

                if (framesAvailable > 0) {
                    // 计算每通道峰值（peak）以及 min/max/mean 并写入 currentLevels_
                    std::vector<float> peak(channels_, 0.0f);
                    std::vector<float> minv(channels_, 1e9f);
                    std::vector<float> maxv(channels_, -1e9f);
                    std::vector<double> sumv(channels_, 0.0);
                    std::vector<double> sumsq(channels_, 0.0);

                    bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;

                    if (!silent) {
                        if (isFloat_ && bitsPerSample_ == 32) {
                            // 32-bit float samples
                            float* samples = reinterpret_cast<float*>(data);
                            for (UINT32 f = 0; f < framesAvailable; ++f) {
                                for (int c = 0; c < channels_; ++c) {
                                    float v = samples[f * channels_ + c];
                                    float av = fabsf(v);
                                    if (av > peak[c]) peak[c] = av;
                                    if (v < minv[c]) minv[c] = v;
                                    if (v > maxv[c]) maxv[c] = v;
                                    sumv[c] += v;
                                    sumsq[c] += (double)v * (double)v;
                                }
                            }
                        }
                        else if (!isFloat_ && bitsPerSample_ == 32) {
                            // 32-bit signed PCM
                            int32_t* samples = reinterpret_cast<int32_t*>(data);
                            const double denom = 2147483648.0; // -2^31..2^31-1
                            for (UINT32 f = 0; f < framesAvailable; ++f) {
                                for (int c = 0; c < channels_; ++c) {
                                    float v = (float)(samples[f * channels_ + c] / denom);
                                    float av = fabsf(v);
                                    if (av > peak[c]) peak[c] = av;
                                    if (v < minv[c]) minv[c] = v;
                                    if (v > maxv[c]) maxv[c] = v;
                                    sumv[c] += v;
                                    sumsq[c] += (double)v * (double)v;
                                }
                            }
                        }
                        else {
                            // support 24-bit and 16-bit PCM
                            if (!isFloat_ && bitsPerSample_ == 24) {
                                uint8_t* bytes = reinterpret_cast<uint8_t*>(data);
                                // 3 bytes per sample
                                for (UINT32 f = 0; f < framesAvailable; ++f) {
                                    for (int c = 0; c < channels_; ++c) {
                                        size_t idx = (size_t)(f * channels_ + c) * 3;
                                        int32_t s = bytes[idx] | (bytes[idx + 1] << 8) | (bytes[idx + 2] << 16);
                                        // sign-extend 24-bit
                                        if (s & 0x800000) s |= 0xFF000000;
                                        float v = (float)(s / 8388608.0); // 2^23
                                        float av = fabsf(v);
                                        if (av > peak[c]) peak[c] = av;
                                        if (v < minv[c]) minv[c] = v;
                                        if (v > maxv[c]) maxv[c] = v;
                                        sumv[c] += v;
                                        sumsq[c] += (double)v * (double)v;
                                    }
                                }
                            }
                            else {
                                // assume 16-bit PCM
                                short* samples = reinterpret_cast<short*>(data);
                                for (UINT32 f = 0; f < framesAvailable; ++f) {
                                    for (int c = 0; c < channels_; ++c) {
                                        float v = samples[f * channels_ + c] / 32768.0f;
                                        float av = fabsf(v);
                                        if (av > peak[c]) peak[c] = av;
                                        if (v < minv[c]) minv[c] = v;
                                        if (v > maxv[c]) maxv[c] = v;
                                        sumv[c] += v;
                                        sumsq[c] += (double)v * (double)v;
                                    }
                                }
                            }
                        }
                    }

                    std::vector<float> meanv(channels_, 0.0f);
                    std::vector<float> rmsv(channels_, 0.0f);
                    for (int c = 0; c < channels_; ++c) {
                        if (!silent && framesAvailable > 0) {
                            meanv[c] = (float)(sumv[c] / (double)framesAvailable);
                            double esq = sumsq[c] / (double)framesAvailable; // E[x^2]
                            double var = esq - (double)meanv[c] * (double)meanv[c];
                            if (var < 0.0) var = 0.0;
                            rmsv[c] = (float)sqrt(var);
                        }
                        else { minv[c] = 0.0f; maxv[c] = 0.0f; meanv[c] = 0.0f; peak[c] = 0.0f; rmsv[c] = 0.0f; }
                    }

                    // 限幅并使用分离的上升/释放策略写入 currentLevels_
                    {
                        std::lock_guard<std::mutex> lock(levelsMutex_);
                        if ((int)currentLevels_.size() != channels_) currentLevels_.assign(channels_, 0.0f);
                        // 攻击（上升）和释放（衰减）系数
                        const float attackMix = 0.6f; // 新值更快影响历史
                        const float releaseMul = 0.88f; // 衰减乘法因子
                        for (int c = 0; c < channels_; ++c) {
                            // 使用 RMS（去除 DC 偏移后的有效值）作为显示电平
                            float val = rmsv[c];
                            if (val < 0.0f) val = 0.0f;
                            if (val > 1.0f) val = 1.0f;
                            if (val > history[c]) {
                                // 快速上升（线性插值）
                                history[c] = history[c] * attackMix + val * (1.0f - attackMix);
                            }
                            else {
                                // 释放时按乘法衰减，避免被瞬时噪声拉高
                                history[c] = history[c] * releaseMul;
                                // 如果新值略高于乘法结果，轻微校正
                                if (val > history[c]) history[c] = history[c] * 0.7f + val * 0.3f;
                            }
                            currentLevels_[c] = history[c];
                        }
                    }
                }

                captureClient_->ReleaseBuffer(framesAvailable);
                hr = captureClient_->GetNextPacketSize(&packetLength);
            }
        }

        CoUninitialize();
    }

    IMMDevice* device_ = nullptr;
    IAudioClient* audioClient_ = nullptr;
    IAudioCaptureClient* captureClient_ = nullptr;
    HANDLE eventHandle_ = nullptr;
    int fftSize_ = 1024;
    std::vector<float> sampleBuffer_;
    std::vector<std::complex<float>> fftBuffer_;
    std::thread captureThread_;
    std::atomic<bool> running_{ false };
    std::vector<float> currentLevels_;
    std::mutex levelsMutex_;
    // 捕获格式信息
    bool isFloat_ = false;
    int bitsPerSample_ = 16;
    int channels_ = 2;

    // 简单的原地 FFT (迭代 radix-2)
    void ComputeFFT(std::vector<std::complex<float>>& data) {
        const int n = (int)data.size();
        int j = 0;
        for (int i = 1; i < n; ++i) {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(data[i], data[j]);
        }

        for (int len = 2; len <= n; len <<= 1) {
            float angle = -2.0f * 3.14159265358979323846f / len;
            std::complex<float> wlen(cos(angle), sin(angle));
            for (int i = 0; i < n; i += len) {
                std::complex<float> w(1.0f, 0.0f);
                for (int k = 0; k < (len >> 1); ++k) {
                    std::complex<float> u = data[i + k];
                    std::complex<float> v = data[i + k + (len >> 1)] * w;
                    data[i + k] = u + v;
                    data[i + k + (len >> 1)] = u - v;
                    w *= wlen;
                }
            }
        }
    }

    void ReleaseCom() {
        if (captureClient_) { captureClient_->Release(); captureClient_ = nullptr; }
        if (audioClient_) { audioClient_->Release(); audioClient_ = nullptr; }
        if (device_) { device_->Release(); device_ = nullptr; }
        if (eventHandle_) { CloseHandle(eventHandle_); eventHandle_ = nullptr; }
    }
};

static AudioCapture g_audio;

// ==================== 渲染实现 ====================

void InitializeDirect2D() {
    D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        &g_app.d2dFactory
    );

    DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&g_app.writeFactory)
    );

    g_app.writeFactory->CreateTextFormat(
        L"Segoe UI",
        nullptr,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        12.0f,
        L"zh-CN",
        &g_app.textFormat
    );
}

void CreateRenderTarget() {
    if (!g_app.hwnd || !g_app.d2dFactory) return;
    RECT rc;
    GetClientRect(g_app.hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    // 释放旧的 Direct2D / GDI 资源
    if (g_app.renderTarget) { g_app.renderTarget->Release(); g_app.renderTarget = nullptr; }
    if (g_app.barBrush) { g_app.barBrush->Release(); g_app.barBrush = nullptr; }
    if (g_app.fadeBrush) { g_app.fadeBrush->Release(); g_app.fadeBrush = nullptr; }
    if (g_app.hMemDC) {
        if (g_app.hOldBitmap) SelectObject(g_app.hMemDC, g_app.hOldBitmap);
        DeleteDC(g_app.hMemDC);
        g_app.hMemDC = nullptr;
        g_app.hOldBitmap = nullptr;
    }
    if (g_app.hLayerBitmap) {
        DeleteObject(g_app.hLayerBitmap);
        g_app.hLayerBitmap = nullptr;
    }

    // 创建 32bpp ARGB DIB section (top-down)
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* pvBits = nullptr;
    HBITMAP hBmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0);
    if (!hBmp) return;

    HDC hdcMem = CreateCompatibleDC(NULL);
    if (!hdcMem) { DeleteObject(hBmp); return; }
    HGDIOBJ oldBmp = SelectObject(hdcMem, hBmp);

    g_app.hLayerBitmap = hBmp;
    g_app.hMemDC = hdcMem;
    g_app.hOldBitmap = oldBmp;
    g_app.layerSize.cx = w;
    g_app.layerSize.cy = h;

    // 创建一个 DCRenderTarget，它将把绘制提交到上面的 HDC
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
    );
    ID2D1DCRenderTarget* dcRt = nullptr;
    HRESULT hr = g_app.d2dFactory->CreateDCRenderTarget(&props, &dcRt);
    if (FAILED(hr) || !dcRt) {
        // cleanup on failure
        SelectObject(hdcMem, oldBmp);
        DeleteDC(hdcMem);
        DeleteObject(hBmp);
        g_app.hMemDC = nullptr;
        g_app.hLayerBitmap = nullptr;
        return;
    }
    g_app.renderTarget = dcRt;

    // 初始为白色，具体颜色在绘制时设置
    g_app.renderTarget->CreateSolidColorBrush(D2D1::ColorF(1.0f,1.0f,1.0f,1.0f), &g_app.barBrush);
}

void DrawRoundedRect(ID2D1RenderTarget* rt, float x, float y, float w, float h,
    float r, ID2D1Brush* brush) {
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
        D2D1::RectF(x, y, x + w, y + h), r, r
    );
    rt->FillRoundedRectangle(&rr, brush);
}

void Render() {
    if (!g_app.renderTarget) return;

    // Ensure we have an HDC target
    if (!g_app.hMemDC || g_app.layerSize.cx == 0 || g_app.layerSize.cy == 0) {
        CreateRenderTarget();
        if (!g_app.renderTarget) return;
    }

    auto rt = g_app.renderTarget;
    RECT rcClient; GetClientRect(g_app.hwnd, &rcClient);
    // Bind the D2D DC render target to our memory DC
    ID2D1DCRenderTarget* dcRt = (ID2D1DCRenderTarget*)rt;
    dcRt->BindDC(g_app.hMemDC, &rcClient);
    rt->BeginDraw();
    // Clear to fully transparent so UpdateLayeredWindow composes per-pixel alpha
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    float width = (float)g_app.layerSize.cx;
    float height = (float)g_app.layerSize.cy;

    // 应用旋转变换
    if (g_app.rotationAngle != 0.0f) {
        D2D1_MATRIX_3X2_F transform = D2D1::Matrix3x2F::Rotation(
            g_app.rotationAngle,
            D2D1::Point2F(width / 2, height / 2)
        );
        rt->SetTransform(transform);
    }

    // 获取音频数据并使用 displayLevels 做额外平滑以实现更平滑的动画
    std::vector<float> levels;
    {
        std::lock_guard<std::mutex> lock(g_app.audioMutex);
        levels = g_app.audioLevels;
    }
    if (levels.empty()) levels = g_audio.GetLevels();

    // 确保 displayLevels 与 barCount/levels 对齐
    if ((int)g_app.displayLevels.size() != g_app.barCount) {
        g_app.displayLevels.assign(g_app.barCount, 0.0f);
    }

    // 逐帧插值到目标 level，插值系数决定平滑度（0.1 较平滑，0.3 较灵敏）
    const float displayLerp = 0.3f;
    // RMS -> dB 映射参数
    const float minDb = -80.0f; // 显示下限（dB）

    // 绘制电平条
    if (!levels.empty()) {
        float barWidth = (width - (g_app.barCount + 1) * g_app.barGap) / g_app.barCount;
        float maxBarHeight = height; // 去掉标题栏，使用整个高度

        for (int i = 0; i < g_app.barCount; i++) {
            float target = 0.0f;
            if (i < (int)levels.size()) {
                // levels[] 存储的是线性 RMS (0..1)，将其转换为 dB 并归一化到 0..1 用于显示
                float rms = levels[i];
                float db;
                if (rms <= 1e-8f) db = minDb;
                else db = 20.0f * log10f(rms);
                if (db < minDb) db = minDb;
                if (db > 0.0f) db = 0.0f;
                target = (db - minDb) / (-minDb); // 0..1
            }
            // 将 displayLevels 插值向 target（displayLevels 存储 dB 归一化值）
            g_app.displayLevels[i] = g_app.displayLevels[i] + (target - g_app.displayLevels[i]) * displayLerp;
            float level = g_app.displayLevels[i]; // 归一化 dB 0..1
            float barH = level * maxBarHeight;
            float x = g_app.barGap + i * (barWidth + g_app.barGap);
            float y = height - 0 - barH;

            // 根据电平选择颜色
            D2D1_COLOR_F color;
            if (level < 0.6f) {
                color = g_app.colorLow;
            }
            else if (level < 0.85f) {
                color = g_app.colorMid;
            }
            else {
                color = g_app.colorHigh;
            }

            // 通过线性插值根据电平生成颜色（避免阈值造成全部为绿色）
            auto Lerp = [](float a, float b, float t) {
                return a + (b - a) * t;
            };
            auto LerpColor = [&](const D2D1_COLOR_F& c1, const D2D1_COLOR_F& c2, float t) {
                D2D1_COLOR_F r;
                r.r = Lerp(c1.r, c2.r, t);
                r.g = Lerp(c1.g, c2.g, t);
                r.b = Lerp(c1.b, c2.b, t);
                r.a = Lerp(c1.a, c2.a, t);
                return r;
            };

            D2D1_COLOR_F finalColor;
            // map level 0..1 -> gradient low(0) -> mid(0.5) -> high(1)
            if (level <= 0.5f) {
                float t = level / 0.5f;
                finalColor = LerpColor(g_app.colorLow, g_app.colorMid, t);
            }
            else {
                float t = (level - 0.5f) / 0.5f;
                finalColor = LerpColor(g_app.colorMid, g_app.colorHigh, t);
            }

            // 应用全局条透明度
            finalColor.a *= g_app.barAlpha;
            // 使用垂直渐变刷：顶部为 finalColor，底部为更暗的同色
            ID2D1GradientStopCollection* gsc = nullptr;
            ID2D1LinearGradientBrush* lgBrush = nullptr;
            D2D1_GRADIENT_STOP stops[2];
            // 顶部（位置 0.0）为 finalColor
            stops[0].position = 0.0f;
            stops[0].color = finalColor;
            // 底部（位置 1.0）为 finalColor 的暗色版本
            D2D1_COLOR_F bottomColor = finalColor;
            bottomColor.r = finalColor.r * 0.18f;
            bottomColor.g = finalColor.g * 0.18f;
            bottomColor.b = finalColor.b * 0.18f;
            bottomColor.a = finalColor.a;
            stops[1].position = 1.0f;
            stops[1].color = bottomColor;

            if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &gsc))) {
                D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES lgp = D2D1::LinearGradientBrushProperties(
                    D2D1::Point2F(x + barWidth * 0.5f, y), // start at top-center
                    D2D1::Point2F(x + barWidth * 0.5f, y + barH) // end at bottom-center
                );
                D2D1_BRUSH_PROPERTIES bp = D2D1::BrushProperties(1.0f);
                if (SUCCEEDED(rt->CreateLinearGradientBrush(lgp, bp, gsc, &lgBrush))) {
                    DrawRoundedRect(rt, x, y, barWidth, barH, 2.0f, lgBrush);
                    lgBrush->Release();
                    lgBrush = nullptr;
                }
                gsc->Release();
                gsc = nullptr;
            }
        }
        // 若启用 dB 刻度，绘制全局水平刻度线与标签
        if (g_app.showDbScale) {
            ID2D1SolidColorBrush* tickBrush = nullptr;
            ID2D1SolidColorBrush* labelBrush = nullptr;
            rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f), &tickBrush);
            rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.9f), &labelBrush);
            // ticks every 10 dB
            float y = 0.0f;
            for (int dbTick = 0; dbTick >= (int)minDb; dbTick -= 10) {
                float tickNormalized = (dbTick - minDb) / (-minDb); // 0..1
                float tickDraw = log10f(1.0f + 9.0f * tickNormalized);
                y = height - tickDraw * maxBarHeight;
                if (tickBrush) {
                    rt->DrawLine(D2D1::Point2F(0.0f, y), D2D1::Point2F(width, y), tickBrush, 1.0f);
                }
                // label on left; show bottom (minDb) as negative infinity
                wchar_t lbuf[32];
                if (dbTick == (int)minDb) {
                    // use infinity symbol if available
                    swprintf_s(lbuf, L"-\u221E dB");
                }
                else {
                    swprintf_s(lbuf, L"%+ddB", dbTick);
                }
                if (labelBrush) {
                    rt->DrawText(lbuf, (UINT32)wcslen(lbuf), g_app.textFormat,
                        D2D1::RectF(6, y - 10, 80, y + 6), labelBrush);
                }
            }
            if (tickBrush) {
                rt->DrawLine(D2D1::Point2F(0.0f, y), D2D1::Point2F(width, y), tickBrush, 1.0f);
            }
            if (labelBrush) labelBrush->Release();
        }
    }


    // 重置变换
    rt->SetTransform(D2D1::Matrix3x2F::Identity());

    HRESULT hr = rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        // 设备丢失，重新创建
        rt->Release();
        g_app.renderTarget = nullptr;
        CreateRenderTarget();
        return;
    }

    // 更新分层窗口，使用内存 DC 的像素（32bpp premultiplied alpha）进行每像素复合
    POINT ptSrc = { 0, 0 };
    SIZE sz = { g_app.layerSize.cx, g_app.layerSize.cy };
    RECT wr; GetWindowRect(g_app.hwnd, &wr);
    POINT ptDst = { wr.left, wr.top };
    BLENDFUNCTION bf = {};
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(g_app.hwnd, NULL, &ptDst, &sz, g_app.hMemDC, &ptSrc, 0, &bf, ULW_ALPHA);
}

// ==================== 窗口消息处理 ====================

// 自定义消息
#define WM_TRAYICON (WM_USER + 1)
#define ID_TRAY_ICON 1001
#define ID_TRAY_EXIT 1002
#define ID_TRAY_TOGGLE_TOP 1003
#define ID_TRAY_SETTINGS 1004

void SetWindowAlwaysOnTop(HWND hwnd, bool onTop) {
    SetWindowPos(hwnd, onTop ? HWND_TOPMOST : HWND_NOTOPMOST,
        0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    g_app.alwaysOnTop = onTop;
}

void ShowContextMenu(HWND hwnd, POINT pt) {
    HMENU hMenu = CreatePopupMenu();
    AppendMenu(hMenu, MF_STRING | (g_app.alwaysOnTop ? MF_CHECKED : 0),
        ID_TRAY_TOGGLE_TOP, L"始终在最顶层");
    AppendMenu(hMenu, MF_STRING, ID_TRAY_SETTINGS, L"设置");
    AppendMenu(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenu(hMenu, MF_STRING, ID_TRAY_EXIT, L"退出");

    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(hMenu);
}

// Settings window class name
static const wchar_t SETTINGS_CLASS_NAME[] = L"AudioSettingsWindow";

// settings window proc forward
LRESULT CALLBACK SettingsWndProc(HWND h, UINT m, WPARAM w, LPARAM l);

void ShowSettingsWindow(HWND parent) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEX wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProc;
        wc.hInstance = GetModuleHandle(nullptr);
        wc.lpszClassName = SETTINGS_CLASS_NAME;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassEx(&wc);

    // 初始化公共控件（用于 trackbar）
    INITCOMMONCONTROLSEX icex = {};
    icex.dwSize = sizeof(icex);
    icex.dwICC = ICC_BAR_CLASSES;
    InitCommonControlsEx(&icex);
        registered = true;
    }

    HWND h = CreateWindowEx(0, SETTINGS_CLASS_NAME, L"设置", WS_OVERLAPPED | WS_SYSMENU | WS_CAPTION,
        CW_USEDEFAULT, CW_USEDEFAULT, 400, 400, parent, NULL, GetModuleHandle(nullptr), NULL);
    if (h) ShowWindow(h, SW_SHOW);
}

LRESULT CALLBACK SettingsWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        int left = 10, top = 10;
        CreateWindowW(L"STATIC", L"宽度:", WS_CHILD | WS_VISIBLE, left, top, 60, 20, h, NULL, NULL, NULL);
        CreateWindowW(L"EDIT", NULL, WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, left + 70, top, 120, 22, h, (HMENU)1001, NULL, NULL);
        CreateWindowW(L"STATIC", L"高度:", WS_CHILD | WS_VISIBLE, left, top + 30, 60, 20, h, NULL, NULL, NULL);
        CreateWindowW(L"EDIT", NULL, WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, left + 70, top + 30, 120, 22, h, (HMENU)1002, NULL, NULL);
        CreateWindowW(L"STATIC", L"条数:", WS_CHILD | WS_VISIBLE, left, top + 60, 60, 20, h, NULL, NULL, NULL);
        CreateWindowW(L"EDIT", NULL, WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, left + 70, top + 60, 120, 22, h, (HMENU)1003, NULL, NULL);
        // 对数刻度与 dB 刻度开关
        CreateWindowW(L"STATIC", L"条透明度:", WS_CHILD | WS_VISIBLE, left, top + 90, 60, 20, h, NULL, NULL, NULL);
        HWND hTrack = CreateWindowEx(0, TRACKBAR_CLASS, NULL,
            WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_ENABLESELRANGE,
            left + 70, top + 90, 150, 28, h, (HMENU)1005, NULL, NULL);
        if (hTrack) {
            SendMessage(hTrack, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
            SendMessage(hTrack, TBM_SETTICFREQ, 10, 0);
            SendMessage(hTrack, TBM_SETPOS, TRUE, (LPARAM)(int)(g_app.barAlpha * 100.0f));
        }
        // 显示滑块当前百分比文本
        CreateWindowW(L"STATIC", NULL, WS_CHILD | WS_VISIBLE | SS_CENTER, left + 230, top + 90, 40, 20, h, (HMENU)1006, NULL, NULL);
        wchar_t percBuf[16];
        wsprintfW(percBuf, L"%d%%", (int)(g_app.barAlpha * 100.0f));
        SetDlgItemText(h, 1006, percBuf);
        CreateWindowW(L"BUTTON", L"对数显示并显示 dB 刻度", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, left, top + 125, 220, 22, h, (HMENU)1004, NULL, NULL);
        CreateWindowW(L"BUTTON", L"应用", WS_CHILD | WS_VISIBLE, left + 20, top + 155, 80, 24, h, (HMENU)2001, NULL, NULL);
        CreateWindowW(L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE, left + 120, top + 155, 80, 24, h, (HMENU)2002, NULL, NULL);

        RECT wr; GetWindowRect(g_app.hwnd, &wr);
        wchar_t buf[64];
        wsprintfW(buf, L"%d", wr.right - wr.left);
        SetDlgItemText(h, 1001, buf);
        wsprintfW(buf, L"%d", wr.bottom - wr.top);
        SetDlgItemText(h, 1002, buf);
        wsprintfW(buf, L"%d", g_app.barCount);
        SetDlgItemText(h, 1003, buf);
        // 初始化滑动条位置已在创建时设置
        // 初始化复选框状态
        SendDlgItemMessage(h, 1004, BM_SETCHECK, g_app.showDbScale ? BST_CHECKED : BST_UNCHECKED, 0);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == 2001) {
            wchar_t buf[64];
            GetDlgItemText(h, 1001, buf, 64);
            int wv = _wtoi(buf);
            GetDlgItemText(h, 1002, buf, 64);
            int hv = _wtoi(buf);
            GetDlgItemText(h, 1003, buf, 64);
            int bv = _wtoi(buf);
            if (wv > 50 && hv > 20) {
                SetWindowPos(g_app.hwnd, NULL, 0, 0, wv, hv, SWP_NOMOVE | SWP_NOZORDER);
            }
            if (bv >= 1 && bv <= 128) {
                g_app.barCount = bv;
                g_app.displayLevels.assign(g_app.barCount, 0.0f);
            }
            // 读取透明度滑块位置（百分比）
            HWND hTrack = GetDlgItem(h, 1005);
            int alphaPct = 100;
            if (hTrack) alphaPct = (int)SendMessage(hTrack, TBM_GETPOS, 0, 0);
            if (alphaPct < 0) alphaPct = 0;
            if (alphaPct > 100) alphaPct = 100;
            g_app.barAlpha = (float)alphaPct / 100.0f;
            // 读取复选框状态
            LRESULT chk = SendDlgItemMessage(h, 1004, BM_GETCHECK, 0, 0);
            g_app.showDbScale = (chk == BST_CHECKED);
            // persist settings
            SaveSettings(g_app.hwnd);
            DestroyWindow(h);
        }
        else if (id == 2002) {
            DestroyWindow(h);
        }
        return 0;
    }
    case WM_HSCROLL: {
        // Trackbar moved: update preview in real time
        HWND hTrack = (HWND)l;
        if (!hTrack) hTrack = GetDlgItem(h, 1005);
        if (hTrack) {
            int pos = (int)SendMessage(hTrack, TBM_GETPOS, 0, 0);
            if (pos < 0) pos = 0; if (pos > 100) pos = 100;
            g_app.barAlpha = (float)pos / 100.0f;
            // trigger immediate redraw of main window to preview
            if (g_app.hwnd) InvalidateRect(g_app.hwnd, nullptr, FALSE);
            // update percentage text
            wchar_t buf[16];
            wsprintfW(buf, L"%d%%", pos);
            SetDlgItemText(h, 1006, buf);
        }
        return 0;
    }
    case WM_DESTROY:
        return 0;
    }
    return DefWindowProc(h, m, w, l);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        // 启用分层窗口以实现透明效果
        SetWindowLong(hwnd, GWL_EXSTYLE,
            GetWindowLong(hwnd, GWL_EXSTYLE) | WS_EX_LAYERED);
        // Using per-pixel alpha via UpdateLayeredWindow; no SetLayeredWindowAttributes here.

        // 创建系统托盘图标
        NOTIFYICONDATA nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = ID_TRAY_ICON;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = LoadIcon(g_hInst, MAKEINTRESOURCE(IDI_AUDIOLINE));
        wcscpy_s(nid.szTip, L"Audio Level Meter");
        Shell_NotifyIcon(NIM_ADD, &nid);

        // 启动音频捕获
        if (g_audio.Initialize()) {
            g_audio.Start();
        }

        // 启动渲染定时器
        SetTimer(hwnd, 1, 1000 / g_app.refreshRate, nullptr);
        return 0;
    }

    case WM_TIMER:
        if (wParam == 1) {
            // 更新音频数据
            auto levels = g_audio.GetLevels();
            {
                std::lock_guard<std::mutex> lock(g_app.audioMutex);
                g_app.audioLevels = levels;
            }
            // (debug logging removed)
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        Render();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SIZE:
        if (g_app.renderTarget) {
            g_app.renderTarget->Release();
            g_app.renderTarget = nullptr;
        }
        CreateRenderTarget();
        return 0;

        // ========== 鼠标交互 ==========
    case WM_LBUTTONDOWN: {
        // 使用屏幕坐标记录拖动起点，避免客户端坐标与窗口屏幕坐标混用
        POINT ptScreen;
        GetCursorPos(&ptScreen);
        g_app.isDragging = true;
        g_app.dragStart = ptScreen; // 存储屏幕坐标
        GetWindowRect(hwnd, &g_app.windowStart);
        SetCapture(hwnd);
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (g_app.isDragging) {
            // 使用屏幕坐标计算位移，避免客户端坐标系与屏幕坐标系混用导致抖动/偏差
            POINT ptScreen;
            GetCursorPos(&ptScreen);
            int dx = ptScreen.x - g_app.dragStart.x;
            int dy = ptScreen.y - g_app.dragStart.y;

            SetWindowPos(hwnd, nullptr,
                g_app.windowStart.left + dx,
                g_app.windowStart.top + dy,
                0, 0, SWP_NOSIZE | SWP_NOZORDER);
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g_app.isDragging) {
            g_app.isDragging = false;
            ReleaseCapture();
        }
        return 0;

        // ========== 右键菜单 ==========
    case WM_RBUTTONUP: {
        // 右键在窗体上打开设置窗口用于调整尺寸和条数
        ShowSettingsWindow(hwnd);
        return 0;
    }

    case WM_TRAYICON:
        if (lParam == WM_RBUTTONUP) {
            POINT pt;
            GetCursorPos(&pt);
            ShowContextMenu(hwnd, pt);
        }
        else if (lParam == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd, SW_SHOW);
        }
        return 0;

        // ========== 键盘快捷键 ==========
    case WM_KEYDOWN:
        switch (wParam) {
        case VK_UP://上方向键
            g_app.rotationAngle += 5.0f;//旋转
            break;
        case VK_DOWN://下方向键
            g_app.rotationAngle -= 5.0f;//旋转
            break;
        case VK_ADD://加号键
        case VK_OEM_PLUS://加
            g_app.barCount = (std::min)(g_app.barCount + 2, 64);//增加两条，最高24
            break;
        case VK_SUBTRACT://减号键
        case VK_OEM_MINUS://减
            g_app.barCount = (std::max)(g_app.barCount - 2, 2);//减少两条，最低2
            break;
        case 'T':
            SetWindowAlwaysOnTop(hwnd, !g_app.alwaysOnTop);//置顶窗口
            break;
        case VK_ESCAPE://ESC键
            ShowWindow(hwnd, SW_HIDE); // 最小化到托盘
            break;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_TRAY_EXIT:
            DestroyWindow(hwnd);
            break;
        case ID_TRAY_TOGGLE_TOP:
            SetWindowAlwaysOnTop(hwnd, !g_app.alwaysOnTop);
            break;
        case ID_TRAY_SETTINGS:
            ShowSettingsWindow(hwnd);
            break;
        }
        return 0;

    case WM_DESTROY: {
        // 清理托盘图标
        NOTIFYICONDATA nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = ID_TRAY_ICON;
        Shell_NotifyIcon(NIM_DELETE, &nid);

        // 保存设置
        SaveSettings(hwnd);

        // 释放渲染与 GDI 资源
        if (g_app.renderTarget) { g_app.renderTarget->Release(); g_app.renderTarget = nullptr; }
        if (g_app.barBrush) { g_app.barBrush->Release(); g_app.barBrush = nullptr; }
        if (g_app.fadeBrush) { g_app.fadeBrush->Release(); g_app.fadeBrush = nullptr; }
        if (g_app.hMemDC) {
            if (g_app.hOldBitmap) SelectObject(g_app.hMemDC, g_app.hOldBitmap);
            DeleteDC(g_app.hMemDC);
            g_app.hMemDC = nullptr;
            g_app.hOldBitmap = nullptr;
        }
        if (g_app.hLayerBitmap) {
            DeleteObject(g_app.hLayerBitmap);
            g_app.hLayerBitmap = nullptr;
        }

        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }

    default:
        return DefWindowProc(hwnd, msg, wParam, lParam);
    }
}

// ==================== 程序入口 ====================

int WINAPI wWinMain(
    _In_ HINSTANCE hInstance,
    _In_opt_ HINSTANCE hPrevInstance,
    _In_ LPWSTR lpCmdLine,
    _In_ int nCmdShow
) {
    g_hInst = hInstance;
    // 初始化COM
    HRESULT hrCoInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hrCoInit)) {
        MessageBox(nullptr, L"COM 初始化失败", L"错误", MB_OK);
        return 1;
    }

    // 注册窗口类
    const wchar_t CLASS_NAME[] = L"AudioLevelMeterWindow";

    WNDCLASSEX wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(NULL_BRUSH); // 透明背景

    RegisterClassEx(&wc);

    // Load persisted settings (window size/position + UI settings)
    int initX = CW_USEDEFAULT, initY = CW_USEDEFAULT, initW = 100, initH = 400;
    LoadSettings(initX, initY, initW, initH);

    // 创建窗口
    g_app.hwnd = CreateWindowEx(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW, // 扩展样式（不启用点击穿透）
        CLASS_NAME,
        L"Audio Level Meter",
        WS_POPUP, // 无边框窗口
        initX, initY,
        initW, initH,
        nullptr, nullptr, hInstance, nullptr
    );

    if (!g_app.hwnd) {
        MessageBox(nullptr, L"创建窗口失败", L"错误", MB_OK);
        return 1;
    }

    // 初始化Direct2D
    InitializeDirect2D();
    CreateRenderTarget();

    // 显示窗口
    ShowWindow(g_app.hwnd, nCmdShow);
    UpdateWindow(g_app.hwnd);

    // 消息循环
    MSG msg = {};
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    // 清理
    g_audio.Stop();

    if (g_app.renderTarget) g_app.renderTarget->Release();
    if (g_app.d2dFactory) g_app.d2dFactory->Release();
    if (g_app.textFormat) g_app.textFormat->Release();
    if (g_app.writeFactory) g_app.writeFactory->Release();
    if (g_app.barBrush) { g_app.barBrush->Release(); g_app.barBrush = nullptr; }
    if (g_app.fadeBrush) { g_app.fadeBrush->Release(); g_app.fadeBrush = nullptr; }
    if (g_app.hMemDC) {
        if (g_app.hOldBitmap) SelectObject(g_app.hMemDC, g_app.hOldBitmap);
        DeleteDC(g_app.hMemDC);
        g_app.hMemDC = nullptr;
        g_app.hOldBitmap = nullptr;
    }
    if (g_app.hLayerBitmap) {
        DeleteObject(g_app.hLayerBitmap);
        g_app.hLayerBitmap = nullptr;
    }

    CoUninitialize();
    return 0;
}