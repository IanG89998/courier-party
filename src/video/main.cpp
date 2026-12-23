// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

// Records the picture of one game's window, without sound, in 10 s pieces for the marks. The mod starts it when its player
// turned that on; it closes when the mod says so and by itself when the game is gone. It is a program of its own so that
// nothing of it is in the game's short address space. Windows.Graphics.Capture hands over the window's frames on the graphics
// card, which scales and encodes them there (H.264); no picture passes through the processor.
//
//   NVCoopVideo.exe <game's process ID> <window> <folder for the pieces> [least free GB]

#include "coop/video.h"

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

namespace
{
    using winrt::check_hresult;
    using winrt::com_ptr;
    namespace capture = winrt::Windows::Graphics::Capture;
    namespace directx = winrt::Windows::Graphics::DirectX;
    using coop::VideoState;
    using coop::VideoStop;

    constexpr UINT kTextures = 12;       // the encoder reads them later, so a picture gets one that isn't waiting
    constexpr int kWaiting = 4;          // window pictures that wait for this program while it is busy
    constexpr double kReadyMs = 5000;    // a piece is made ready this long before it is needed: on a busy PC that takes seconds
    constexpr DWORD kCloseWithinMs = 15000;

    struct Failure { VideoStop why; HRESULT error; };

    coop::VideoShared* g_shared = nullptr;
    HANDLE g_game = nullptr;
    std::string g_folder;
    uint64_t g_leastFree = coop::kVideoLeastFree;

    double NowMs()
    {
        static const double kPerMs = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart / 1000.0; }();
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        return n.QuadPart / kPerMs;
    }

    uint64_t WallMs()
    {
        FILETIME f;
        GetSystemTimeAsFileTime(&f);
        return ((static_cast<uint64_t>(f.dwHighDateTime) << 32 | f.dwLowDateTime) - 116444736000000000ull) / 10000;
    }

    VideoStop WhyStop()
    {
        if (g_shared->crashed)
            return VideoStop::Crashed;
        if (g_shared->stop)
            return VideoStop::Asked;
        return WaitForSingleObject(g_game, 0) == WAIT_TIMEOUT ? VideoStop::None : VideoStop::GameGone;
    }

    // Whatever hangs (a graphics driver, a piece that won't close): this program is gone soon after the game.
    void CloseInTheEnd()
    {
        while (WhyStop() == VideoStop::None)
            Sleep(250);
        Sleep(kCloseWithinMs);
        TerminateProcess(GetCurrentProcess(), 4);
    }

    // One piece: a file that is written under another name until it is whole, with an encoder and textures of its own, so that
    // the next one can be made ready and the last one finished while pictures go on.
    class Piece
    {
    public:
        Piece(ID3D11Device* device, IMFDXGIDeviceManager* manager, coop::VideoSize size)
        {
            static std::atomic<uint32_t> number;
            for (auto& t : m_textures)
            {
                D3D11_TEXTURE2D_DESC d{size.width, size.height, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT,
                    D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER, 0, 0};
                if (FAILED(device->CreateTexture2D(&d, nullptr, t.put())))
                {
                    d.BindFlags = D3D11_BIND_RENDER_TARGET;
                    check_hresult(device->CreateTexture2D(&d, nullptr, t.put()));
                }
            }
            m_part = g_folder + "\\" + std::to_string(WallMs()) + "-" + std::to_string(++number) + ".part";
            try { Open(manager, size); }
            catch (...) { Drop(); throw; }
        }

        ~Piece() { Drop(); }
        Piece(const Piece&) = delete;
        Piece& operator=(const Piece&) = delete;

        // Its first picture comes now.
        void Begin()
        {
            m_start = WallMs();
            m_startMs = NowMs();
        }

        void End() { m_length = Age(); }

        double Age() const { return NowMs() - m_startMs; }

        // Pictures given to the encoder that it still has to read.
        UINT Waiting() const
        {
            MF_SINK_WRITER_STATISTICS s{sizeof(s)};
            if (!m_writer || FAILED(m_writer->GetStatistics(m_stream, &s)))
                return 0;
            return static_cast<UINT>(s.qwNumSamplesReceived - std::min(s.qwNumSamplesEncoded, s.qwNumSamplesReceived));
        }

        // The texture for the next picture, or null while the encoder has as good as all of them.
        ID3D11Texture2D* Free() const { return Waiting() < kTextures - 2 ? m_textures[m_frames % kTextures].get() : nullptr; }

        void Add(ID3D11Texture2D* picture)
        {
            com_ptr<IMFMediaBuffer> buffer;
            check_hresult(MFCreateDXGISurfaceBuffer(winrt::guid_of<ID3D11Texture2D>(), picture, 0, FALSE, buffer.put()));
            DWORD length = 0;
            buffer.as<IMF2DBuffer>()->GetContiguousLength(&length);
            buffer->SetCurrentLength(length);
            com_ptr<IMFSample> sample;
            check_hresult(MFCreateSample(sample.put()));
            sample->AddBuffer(buffer.get());
            sample->SetSampleTime(static_cast<LONGLONG>(Age() * 10000));
            sample->SetSampleDuration(10'000'000 / coop::kVideoFps);
            check_hresult(m_writer->WriteSample(m_stream, sample.get()));
            ++m_frames;
        }

        void Close()
        {
            if (!m_writer)
                return;
            coop::VideoPiece made{m_start, static_cast<uint32_t>(std::min(m_length, 9'999'999.0))};
            HRESULT closed = m_writer->Finalize();
            m_writer = nullptr;
            if (SUCCEEDED(closed) && m_frames &&
                MoveFileA(m_part.c_str(), (g_folder + "\\" + coop::VideoPieceName(made)).c_str()))
                InterlockedIncrement(&g_shared->pieces);
            else
                DeleteFileA(m_part.c_str());
        }

    private:
        void Drop()
        {
            if (!m_writer)
                return;
            m_writer = nullptr;
            DeleteFileA(m_part.c_str());
        }

        void Open(IMFDXGIDeviceManager* manager, coop::VideoSize size)
        {
            com_ptr<IMFAttributes> how;
            check_hresult(MFCreateAttributes(how.put(), 4));
            how->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            how->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, manager);
            how->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
            how->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
            check_hresult(MFCreateSinkWriterFromURL(winrt::to_hstring(m_part).c_str(), nullptr, how.get(), m_writer.put()));
            com_ptr<IMFMediaType> out = Type(MFVideoFormat_H264, size), in = Type(MFVideoFormat_NV12, size);
            out->SetUINT32(MF_MT_AVG_BITRATE, coop::kVideoBits);
            check_hresult(m_writer->AddStream(out.get(), &m_stream));
            check_hresult(m_writer->SetInputMediaType(m_stream, in.get(), nullptr));
            check_hresult(m_writer->BeginWriting());
        }

        static com_ptr<IMFMediaType> Type(const GUID& format, coop::VideoSize size)
        {
            com_ptr<IMFMediaType> t;
            check_hresult(MFCreateMediaType(t.put()));
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            t->SetGUID(MF_MT_SUBTYPE, format);
            t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            MFSetAttributeSize(t.get(), MF_MT_FRAME_SIZE, size.width, size.height);
            MFSetAttributeRatio(t.get(), MF_MT_FRAME_RATE, coop::kVideoFps, 1);
            MFSetAttributeRatio(t.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            return t;
        }

        com_ptr<IMFSinkWriter> m_writer;
        DWORD m_stream = 0;
        uint64_t m_start = 0;
        double m_startMs = 0, m_length = 0;
        uint32_t m_frames = 0;
        com_ptr<ID3D11Texture2D> m_textures[kTextures];
        std::string m_part;
    };

    // Scales the window's picture into the video's, keeping its shape when the window changes size.
    class Scaler
    {
    public:
        void Make(ID3D11Device* device, ID3D11DeviceContext* context, UINT width, UINT height, coop::VideoSize video)
        {
            m_device = com_ptr<ID3D11Device>();
            m_device.copy_from(device);
            m_views = m_device.as<ID3D11VideoDevice>();
            com_ptr<ID3D11DeviceContext> c;
            c.copy_from(context);
            m_context = c.as<ID3D11VideoContext>();
            D3D11_VIDEO_PROCESSOR_CONTENT_DESC d{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {coop::kVideoFps, 1}, width, height,
                {coop::kVideoFps, 1}, video.width, video.height, D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
            m_modes = nullptr;
            m_processor = nullptr;
            check_hresult(m_views->CreateVideoProcessorEnumerator(&d, m_modes.put()));
            check_hresult(m_views->CreateVideoProcessor(m_modes.get(), 0, m_processor.put()));
            coop::VideoSize fit = coop::FitVideo(width, height, video.width, video.height);
            LONG left = static_cast<LONG>(video.width - fit.width) / 2, top = static_cast<LONG>(video.height - fit.height) / 2;
            RECT to{left, top, left + static_cast<LONG>(fit.width), top + static_cast<LONG>(fit.height)};
            m_context->VideoProcessorSetStreamDestRect(m_processor.get(), 0, TRUE, &to);
        }

        void Scale(ID3D11Texture2D* from, ID3D11Texture2D* to)
        {
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{0, D3D11_VPIV_DIMENSION_TEXTURE2D, {0, 0}};
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{D3D11_VPOV_DIMENSION_TEXTURE2D};
            com_ptr<ID3D11VideoProcessorInputView> in;
            com_ptr<ID3D11VideoProcessorOutputView> out;
            check_hresult(m_views->CreateVideoProcessorInputView(from, m_modes.get(), &id, in.put()));
            check_hresult(m_views->CreateVideoProcessorOutputView(to, m_modes.get(), &od, out.put()));
            D3D11_VIDEO_PROCESSOR_STREAM s{TRUE};
            s.pInputSurface = in.get();
            check_hresult(m_context->VideoProcessorBlt(m_processor.get(), out.get(), 0, 1, &s));
        }

    private:
        com_ptr<ID3D11Device> m_device;
        com_ptr<ID3D11VideoDevice> m_views;
        com_ptr<ID3D11VideoContext> m_context;
        com_ptr<ID3D11VideoProcessorEnumerator> m_modes;
        com_ptr<ID3D11VideoProcessor> m_processor;
    };

    void NeedEncoder()
    {
        MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_NV12}, out{MFMediaType_Video, MFVideoFormat_H264};
        IMFActivate** found = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out,
            &found, &count);
        for (UINT32 i = 0; i < count; ++i)
            found[i]->Release();
        CoTaskMemFree(found);
        if (FAILED(hr) || !count)
            throw Failure{VideoStop::NoEncoder, hr};
    }

    bool LowDisk()
    {
        ULARGE_INTEGER free{};
        return GetDiskFreeSpaceExA(g_folder.c_str(), &free, nullptr, nullptr) && free.QuadPart < g_leastFree;
    }

    // Records until there is a reason to stop. Throws hresult_error when the graphics card or the encoder gave up.
    VideoStop Record(HWND window)
    {
        using winrt::Windows::Foundation::Metadata::ApiInformation;
        constexpr wchar_t kSession[] = L"Windows.Graphics.Capture.GraphicsCaptureSession";

        com_ptr<ID3D11Device> device;
        com_ptr<ID3D11DeviceContext> context;
        check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(),
            nullptr, context.put()));
        device.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
        auto dxgi = device.as<IDXGIDevice>();
        dxgi->SetGPUThreadPriority(-2);   // the game's pictures first
        UINT token = 0;
        com_ptr<IMFDXGIDeviceManager> manager;
        check_hresult(MFCreateDXGIDeviceManager(&token, manager.put()));
        check_hresult(manager->ResetDevice(device.get(), token));

        capture::GraphicsCaptureItem item{nullptr};
        directx::Direct3D11::IDirect3DDevice captureDevice{nullptr};
        try
        {
            com_ptr<::IInspectable> inspectable;
            check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
            captureDevice = inspectable.as<directx::Direct3D11::IDirect3DDevice>();
            auto make = winrt::get_activation_factory<capture::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            check_hresult(make->CreateForWindow(window, winrt::guid_of<capture::GraphicsCaptureItem>(), winrt::put_abi(item)));
        }
        catch (const winrt::hresult_error& e)
        {
            throw Failure{IsWindow(window) ? VideoStop::NoCapture : VideoStop::WindowGone, e.code()};
        }
        auto size = item.Size();
        coop::VideoSize video = coop::FitVideo(size.Width, size.Height);
        if (video.width < 64 || video.height < 64)
            throw winrt::hresult_error(E_BOUNDS);
        InterlockedExchange(&g_shared->width, video.width);
        InterlockedExchange(&g_shared->height, video.height);
        constexpr auto kFormat = directx::DirectXPixelFormat::B8G8R8A8UIntNormalized;
        auto pool = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(captureDevice, kFormat, kWaiting, size);
        auto session = pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        // Windows 11 lets a program leave out the yellow edge; Windows 10 always draws it
        if (ApiInformation::IsPropertyPresent(kSession, L"IsBorderRequired"))
        {
            try
            {
                capture::GraphicsCaptureAccess::RequestAccessAsync(capture::GraphicsCaptureAccessKind::Borderless).get();
                session.IsBorderRequired(false);
            }
            catch (const winrt::hresult_error&) {}
        }
        if (ApiInformation::IsPropertyPresent(kSession, L"MinUpdateInterval"))
        {
            try { session.MinUpdateInterval(std::chrono::milliseconds(1000 / coop::kVideoFps - 2)); }
            catch (const winrt::hresult_error&) {}
        }

        Scaler scaler;
        scaler.Make(device.get(), context.get(), size.Width, size.Height, video);
        winrt::handle arrived{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        winrt::handle closed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        pool.FrameArrived([&](auto&&, auto&&) { SetEvent(arrived.get()); });
        item.Closed([&](auto&&, auto&&) { SetEvent(closed.get()); });
        auto ready = [&] { return std::make_unique<Piece>(device.get(), manager.get(), video); };
        std::unique_ptr<Piece> piece = ready();
        std::future<std::unique_ptr<Piece>> following;
        std::future<void> finishing;
        struct AtEnd
        {
            capture::GraphicsCaptureSession& session;
            capture::Direct3D11CaptureFramePool& pool;
            ~AtEnd()
            {
                try { session.Close(); pool.Close(); } catch (...) {}
            }
        } atEnd{session, pool};
        session.StartCapture();
        InterlockedExchange(&g_shared->state, static_cast<long>(VideoState::Recording));

        double next = NowMs();
        bool begun = false;
        uint32_t taken = 0, skipped = 0, slowPieces = 0;
        auto done = [](auto& work) { return work.valid() && work.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
        const double each = 1000.0 / coop::kVideoFps;
        for (;;)
        {
            HANDLE wait[] = {arrived.get(), g_game, closed.get()};
            WaitForMultipleObjects(3, wait, FALSE, 250);
            VideoStop why = WhyStop();
            if (why == VideoStop::None && WaitForSingleObject(closed.get(), 0) == WAIT_OBJECT_0)
                why = WaitForSingleObject(g_game, 5000) == WAIT_OBJECT_0 ? VideoStop::GameGone : VideoStop::WindowGone;
            if (why == VideoStop::None && begun && !following.valid() && piece->Age() >= coop::kVideoPieceMs - kReadyMs)
                following = std::async(std::launch::async, ready);
            // the piece goes on until the next one is ready and the one before it is finished, so no picture is missed between
            if (why == VideoStop::None && begun && piece->Age() >= coop::kVideoPieceMs && done(following) &&
                (!finishing.valid() || done(finishing)))
            {
                auto after = following.get();
                piece->End();
                after->Begin();
                finishing = std::async(std::launch::async, [last = std::shared_ptr<Piece>(std::move(piece))] { last->Close(); });
                piece = std::move(after);
                coop::PruneVideoPieces(g_folder, WallMs() - coop::kVideoKeepMs);
                // two pieces in a row that missed more than half of their pictures
                slowPieces = skipped > taken ? slowPieces + 1 : 0;
                taken = skipped = 0;
                if (slowPieces >= 2)
                    why = VideoStop::Behind;
                else if (LowDisk())
                    why = VideoStop::LowDisk;
            }
            if (why != VideoStop::None)
            {
                piece->End();
                piece->Close();
                if (finishing.valid())
                    finishing.wait();
                return why;
            }

            capture::Direct3D11CaptureFrame frame{nullptr};
            while (auto f = pool.TryGetNextFrame())
                frame = f;
            double now = NowMs();
            if (!frame || now < next - 4)
                continue;
            next = std::max(next + each, now - each);
            auto is = frame.ContentSize();
            if (is.Width != size.Width || is.Height != size.Height)
            {
                if (is.Width < 1 || is.Height < 1)
                    continue;
                size = is;
                frame.Close();
                pool.Recreate(captureDevice, kFormat, kWaiting, size);
                scaler.Make(device.get(), context.get(), size.Width, size.Height, video);
                continue;
            }
            if (!begun)
                piece->Begin();
            begun = true;
            ID3D11Texture2D* to = piece->Free();
            if (!to)
            {
                ++skipped;
                InterlockedIncrement(&g_shared->skipped);
                continue;
            }
            com_ptr<ID3D11Texture2D> picture;
            auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            check_hresult(access->GetInterface(winrt::guid_of<ID3D11Texture2D>(), picture.put_void()));
            scaler.Scale(picture.get(), to);
            frame.Close();
            piece->Add(to);
            ++taken;
            InterlockedIncrement(&g_shared->frames);
        }
    }

    void DropParts()
    {
        WIN32_FIND_DATAA found;
        HANDLE h = FindFirstFileA((g_folder + "\\*.part").c_str(), &found);
        if (h == INVALID_HANDLE_VALUE)
            return;
        do
            DeleteFileA((g_folder + "\\" + found.cFileName).c_str());
        while (FindNextFileA(h, &found));
        FindClose(h);
    }

    int Stopped(VideoStop why, HRESULT error)
    {
        InterlockedExchange(&g_shared->error, error);
        InterlockedExchange(&g_shared->why, static_cast<long>(why));
        InterlockedExchange(&g_shared->state, static_cast<long>(VideoState::Stopped));
        return why == VideoStop::Asked || why == VideoStop::GameGone || why == VideoStop::Crashed ? 0 : 2;
    }
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    if (__argc < 4)
        return 1;
    DWORD id = std::strtoul(__argv[1], nullptr, 10);
    HWND window = reinterpret_cast<HWND>(static_cast<uintptr_t>(std::strtoull(__argv[2], nullptr, 10)));
    g_folder = __argv[3];
    if (__argc > 4)
        g_leastFree = std::strtoull(__argv[4], nullptr, 10) << 30;
    std::string name = coop::VideoName(id);
    HANDLE one = CreateMutexA(nullptr, TRUE, (name + "-one").c_str());
    if (!one || GetLastError() == ERROR_ALREADY_EXISTS)
        return 3;   // this game has its recorder
    g_game = OpenProcess(SYNCHRONIZE, FALSE, id);
    HANDLE memory = OpenFileMappingA(FILE_MAP_WRITE, FALSE, name.c_str());
    if (!g_game || !memory)
        return 1;
    g_shared = static_cast<coop::VideoShared*>(MapViewOfFile(memory, FILE_MAP_WRITE, 0, 0, sizeof(coop::VideoShared)));
    if (!g_shared || g_shared->size != sizeof(coop::VideoShared))
        return 1;
    // not lower than the game: it needs a twentieth of one processor core, and with a busy processor it got no turn for seconds
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    std::thread(CloseInTheEnd).detach();
    CreateDirectoryA(g_folder.c_str(), nullptr);
    DropParts();

    HRESULT last = S_OK;
    try
    {
        winrt::init_apartment();
        check_hresult(MFStartup(MF_VERSION));
        NeedEncoder();
        if (!capture::GraphicsCaptureSession::IsSupported())
            throw Failure{VideoStop::NoCapture, E_NOTIMPL};
        if (LowDisk())
            throw Failure{VideoStop::LowDisk, S_OK};
        // the graphics card can be taken away (a driver that restarts, a screen mode that changes): begin again a few times
        double began = 0;
        for (int tries = 0; tries < 4; ++tries)
        {
            try
            {
                began = NowMs();
                return Stopped(Record(window), S_OK);
            }
            catch (const winrt::hresult_error& e)
            {
                last = e.code();
                if (NowMs() - began > 60000)
                    tries = 0;
            }
            if (VideoStop why = WhyStop(); why != VideoStop::None)
                return Stopped(why, last);
            Sleep(2000);
        }
    }
    catch (const Failure& f)
    {
        return Stopped(f.why, f.error);
    }
    catch (const winrt::hresult_error& e)
    {
        last = e.code();
    }
    return Stopped(VideoStop::Failed, last);
}
