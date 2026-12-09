#include <audio2face/audio2face.h>
#include <audio2x/cuda_utils.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace
{
constexpr std::array<std::string_view, 52> Channels{
#define AILIPSYNC_CHANNEL(Name) Name,
#include "AILipSyncARKitChannels.inl"
#undef AILIPSYNC_CHANNEL
};
constexpr int Fps = 60;
constexpr int SampleRate = 16000;
constexpr std::size_t MaxFrames = 36000;
constexpr std::size_t MaxSamples = SampleRate * (MaxFrames / Fps);

void Check(std::error_code error, std::string_view operation)
{
    if (error)
        throw std::runtime_error(std::string(operation) + ": " + error.message());
}

struct Destroyer
{
    template<class T> void operator()(T* object) const { object->Destroy(); }
};

using GeometryInfo = nva2f::IRegressionModel::IGeometryModelInfo;
using Skin = nva2f::AnimatorSkinParams;
struct SkinParameter
{
    std::string_view name;
    float Skin::*member;
    float maximum;
};
constexpr std::array SkinParameters{
    SkinParameter{"upper-face-strength", &Skin::upperFaceStrength, 2.0f},
    SkinParameter{"lower-face-strength", &Skin::lowerFaceStrength, 2.0f},
    SkinParameter{"upper-face-smoothing", &Skin::upperFaceSmoothing, 0.1f},
    SkinParameter{"lower-face-smoothing", &Skin::lowerFaceSmoothing, 0.1f},
};
struct Overrides
{
    std::map<std::string, float, std::less<>> emotions;
    std::array<std::optional<float>, SkinParameters.size()> skin;
};

std::string PathUtf8(const std::filesystem::path& path)
{
    const auto u8 = std::filesystem::absolute(path).u8string();
    return std::string(u8.begin(), u8.end());
}

std::vector<float> BuildEmotion(const nva2f::IRegressionModel::INetworkInfo& info, const Overrides& options)
{
    const auto defaults = info.GetDefaultEmotion();
    if (defaults.Size() != info.GetEmotionsCount())
        throw std::runtime_error("Model configuration has inconsistent emotion defaults");
    // The old CLI explicitly sent zeros. Preserve that contract when no emotion was supplied.
    std::vector<float> values(info.GetEmotionsCount(), 0.0f);
    if (options.emotions.empty())
        return values;
    std::copy_n(defaults.Data(), defaults.Size(), values.begin());
    std::size_t applied = 0;
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        const char* name = info.GetEmotionName(i);
        if (name)
            if (const auto it = options.emotions.find(name); it != options.emotions.end())
            {
                values[i] = it->second;
                ++applied;
            }
    }
    if (applied != options.emotions.size())
        throw std::runtime_error("Unknown emotion for this model; see --describe-model");
    return values;
}

void WriteJsonString(std::ostream& out, std::string_view value)
{
    constexpr std::string_view hex = "0123456789abcdef";
    out << '"';
    for (const unsigned char byte : value)
    {
        if (byte == '"' || byte == '\\')
            out << '\\' << static_cast<char>(byte);
        else if (byte < 32)
            out << "\\u00" << hex[byte >> 4] << hex[byte & 15];
        else
            out << static_cast<char>(byte);
    }
    out << '"';
}

void DescribeModel(const std::filesystem::path& model, const std::filesystem::path& output)
{
    const std::unique_ptr<GeometryInfo, Destroyer> modelInfo(nva2f::ReadRegressionModelInfo(PathUtf8(model).c_str()));
    if (!modelInfo)
        throw std::runtime_error("Cannot read regression model configuration; verify the model card and its files");
    const auto& info = modelInfo->GetNetworkInfo();
    const auto defaults = info.GetDefaultEmotion();
    if (defaults.Size() != info.GetEmotionsCount())
        throw std::runtime_error("Model configuration has inconsistent emotion defaults");
    std::ofstream file;
    if (!output.empty())
    {
        if (std::filesystem::exists(output))
            throw std::runtime_error("Output JSON already exists; choose a new path");
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(output, std::ios::binary);
    }
    std::ostream& out = output.empty() ? std::cout : file;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    out << "{\"schema\":\"ailipsync.claire.parameters.v1\",\"model\":";
    WriteJsonString(out, info.GetIdentityName());
    out << ",\"emotions\":[";
    for (std::size_t i = 0; i < defaults.Size(); ++i)
    {
        out << (i == 0 ? "" : ",") << "{\"name\":";
        WriteJsonString(out, info.GetEmotionName(i));
        out << ",\"default\":" << defaults.Data()[i] << '}';
    }
    out << "],\"skin\":{";
    const auto& skin = modelInfo->GetAnimatorParams().skin;
    for (std::size_t i = 0; i < SkinParameters.size(); ++i)
    {
        if (i != 0)
            out << ',';
        WriteJsonString(out, SkinParameters[i].name);
        out << ':' << skin.*SkinParameters[i].member;
    }
    out << "}}\n";
    if (file.is_open())
        file.close();
}

std::string Ascii(std::wstring_view value)
{
    std::string bytes;
    for (const wchar_t c : value)
    {
        if (c > 127)
            throw std::runtime_error("Parameter name and value must use ASCII");
        bytes.push_back(static_cast<char>(c));
    }
    return bytes;
}

float ParseValue(std::string_view value, float maximum)
{
    float parsed = 0;
    if (value.empty())
        throw std::runtime_error("Parameter value is required");
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
        !std::isfinite(parsed) || parsed < 0 || parsed > maximum)
        throw std::runtime_error("Parameter out of range; expected a finite value between 0 and " + std::to_string(maximum));
    return parsed;
}

struct Wave
{
    std::vector<float> samples;
};

Wave ReadWave(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot open input WAV");
    const auto fourcc = [&]()
    {
        std::array<char, 4> result{};
        if (!in.read(result.data(), result.size()))
            throw std::runtime_error("Truncated WAV header");
        return std::string(result.data(), result.size());
    };
    const auto u32 = [&]()
    {
        const auto bytes = fourcc();
        std::uint32_t result = 0;
        for (int i = 0; i < 4; ++i)
            result |= std::uint32_t(static_cast<unsigned char>(bytes[i])) << (8 * i);
        return result;
    };
    const auto u16 = [&]()
    {
        std::array<unsigned char, 2> bytes{};
        if (!in.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
            throw std::runtime_error("Truncated WAV data");
        return static_cast<unsigned int>(bytes[0]) | (static_cast<unsigned int>(bytes[1]) << 8);
    };

    if (fourcc() != "RIFF")
        throw std::runtime_error("Expected RIFF/WAVE input");
    const std::uintmax_t riffEnd = std::uintmax_t(u32()) + 8;
    if (fourcc() != "WAVE" || riffEnd < 12 || riffEnd > std::filesystem::file_size(path))
        throw std::runtime_error("Invalid or truncated RIFF/WAVE input");

    bool formatValid = false;
    std::uintmax_t position = 12;
    while (position + 8 <= riffEnd)
    {
        const auto chunk = fourcc();
        const auto size = u32();
        const auto dataStart = position + 8;
        position = dataStart + size + (size & 1u);
        if (position > riffEnd)
            throw std::runtime_error("Truncated WAV chunk");
        if (chunk == "fmt " && size >= 16)
        {
            const auto encoding = u16();
            const auto channels = u16();
            const auto rate = u32();
            const auto byteRate = u32();
            const auto alignment = u16();
            const auto bits = u16();
            formatValid = encoding == 1 && channels == 1 && rate == SampleRate &&
                byteRate == SampleRate * 2 && alignment == 2 && bits == 16;
        }
        else if (chunk == "data")
        {
            if (!formatValid)
                throw std::runtime_error("Expected mono, 16 kHz, signed 16-bit PCM WAV; convert the source audio first");
            if (size % 2 || size / 2 < 2 * SampleRate / Fps || size / 2 > MaxSamples)
                throw std::runtime_error("WAV must be between 34 ms and 10 minutes with even-sized PCM data");
            Wave wave;
            wave.samples.reserve(size / 2);
            for (std::uint32_t i = 0; i < size / 2; ++i)
            {
                const auto value = u16();
                const auto signedValue = value < 32768 ? int(value) : int(value) - 65536;
                wave.samples.push_back(static_cast<float>(signedValue) / 32768.0f);
            }
            return wave;
        }
        in.seekg(static_cast<std::streamoff>(position));
    }
    throw std::runtime_error("WAV has no usable data chunk");
}

bool EqualAsciiCase(std::string_view lhs, std::string_view rhs)
{
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
        [=](char a, char b) { return lower(a) == lower(b); });
}

struct Frame
{
    nva2x::IExecutor::timestamp_t tick = 0;
    std::array<float, Channels.size()> weights{};
};

struct Capture
{
    std::array<int, Channels.size()> mapping{};
    std::vector<Frame> frames;
    std::mutex mutex;
    bool invalid = false;
};

std::vector<Frame> Run(const Wave& wave, const std::filesystem::path& modelPath, const Overrides& options)
{
    const auto path = PathUtf8(modelPath);
    // Keep capture and audio alive until after the async executor is destroyed, including on errors.
    Capture capture;
    capture.mapping.fill(-1);
    Check(nva2x::SetCudaDeviceIfNeeded(0), "Select CUDA device");
    GeometryInfo* infoRaw = nullptr;
    const std::unique_ptr<nva2f::IBlendshapeExecutorBundle, Destroyer> bundle(
        nva2f::ReadRegressionBlendshapeSolveExecutorBundle(1, path.c_str(),
            nva2f::IGeometryExecutor::ExecutionOption::SkinTongue, false, Fps, 1, &infoRaw, nullptr));
    const std::unique_ptr<GeometryInfo, Destroyer> info(infoRaw);
    if (!bundle || !info)
        throw std::runtime_error("Cannot load Audio2Face regression model/solver; check the model card and TensorRT engine/GPU compatibility");

    auto& executor = bundle->GetExecutor();
    if (std::any_of(options.skin.begin(), options.skin.end(), [](const auto& value) { return value.has_value(); }))
    {
        Skin parameters{};
        Check(nva2f::GetExecutorSkinParameters(executor, 0, parameters), "Read SDK face parameters");
        for (std::size_t i = 0; i < SkinParameters.size(); ++i)
            if (options.skin[i])
                parameters.*SkinParameters[i].member = *options.skin[i];
        Check(nva2f::SetExecutorSkinParameters(executor, 0, parameters), "Apply SDK face parameters");
    }
    nva2f::IBlendshapeSolver* skin = nullptr;
    nva2f::IBlendshapeSolver* tongue = nullptr;
    Check(nva2f::GetExecutorSkinSolver(executor, 0, &skin), "Get skin solver");
    Check(nva2f::GetExecutorTongueSolver(executor, 0, &tongue), "Get tongue solver");
    if (!skin || !tongue)
        throw std::runtime_error("Model card must provide skin and tongue blendshape solvers");
    std::size_t column = 0;
    for (auto* solver : {skin, tongue})
    {
        for (int pose = 0; pose < solver->NumBlendshapePoses(); ++pose, ++column)
        {
            const char* name = solver->GetPoseName(static_cast<std::size_t>(pose));
            if (!name)
                continue;
            const auto match = std::find_if(Channels.begin(), Channels.end(),
                [&](auto channel) { return EqualAsciiCase(channel, name); });
            if (match != Channels.end())
            {
                int& index = capture.mapping[static_cast<std::size_t>(match - Channels.begin())];
                // Prefer a directly named tongueOut on the tongue solver; never equate unrelated tongue shapes.
                if (index < 0 || (solver == tongue && *match == "tongueOut"))
                    index = static_cast<int>(column);
            }
        }
    }
    if (executor.GetWeightCount() != column)
        throw std::runtime_error("SDK blendshape count does not match the solver names");
    for (std::size_t i = 0; i < Channels.size(); ++i)
    {
        if (capture.mapping[i] == -1)
        {
            if (Channels[i] == "jawOpen" || Channels[i] == "mouthClose" ||
                Channels[i] == "mouthFunnel" || Channels[i] == "mouthPucker")
                throw std::runtime_error("Model does not expose required ARKit channel: " + std::string(Channels[i]));
            std::cerr << "Model has no " << Channels[i] << "; output channel will be zero.\n";
        }
    }

    Check(executor.SetResultsCallback([](void* context, const nva2f::IBlendshapeExecutor::HostResults& result,
        std::error_code error)
    {
        auto& out = *static_cast<Capture*>(context);
        std::scoped_lock lock(out.mutex);
        if (error || result.trackIndex != 0 || out.frames.size() >= MaxFrames)
        {
            out.invalid = true;
            return;
        }
        Frame frame;
        frame.tick = result.timeStampCurrentFrame;
        for (std::size_t i = 0; i < Channels.size(); ++i)
        {
            const int source = out.mapping[i];
            if (source < 0)
                continue;
            if (static_cast<std::size_t>(source) >= result.weights.Size() ||
                !std::isfinite(result.weights.Data()[source]))
            {
                out.invalid = true;
                return;
            }
            frame.weights[i] = std::clamp(result.weights.Data()[source], 0.0f, 1.0f);
        }
        out.frames.push_back(frame);
    }, &capture), "Set SDK results callback");

    auto stream = bundle->GetCudaStream().Data();
    auto& emotion = bundle->GetEmotionAccumulator(0);
    const auto values = BuildEmotion(info->GetNetworkInfo(), options);
    if (values.size() != emotion.GetEmotionSize())
        throw std::runtime_error("Model emotion description does not match the executor");
    Check(emotion.Accumulate(0, nva2x::HostTensorFloatConstView{values.data(), values.size()}, stream), "Accumulate emotion");
    Check(emotion.Close(), "Close emotion input");
    auto& audio = bundle->GetAudioAccumulator(0);
    Check(audio.Accumulate(nva2x::HostTensorFloatConstView{wave.samples.data(), wave.samples.size()}, stream), "Accumulate audio");
    Check(audio.Close(), "Close audio input");
    while (nva2x::GetNbReadyTracks(executor) > 0)
        Check(executor.Execute(nullptr), "Run offline inference");
    Check(executor.Wait(0), "Wait for blendshape weights");
    if (capture.invalid || capture.frames.size() < 2 || capture.frames.size() != executor.GetTotalNbFrames(0))
        throw std::runtime_error("SDK did not return a complete, finite clip");
    std::sort(capture.frames.begin(), capture.frames.end(), [](const Frame& a, const Frame& b) { return a.tick < b.tick; });
    for (std::size_t i = 0; i < capture.frames.size(); ++i)
        if (capture.frames[i].tick != executor.GetFrameTimestamp(i))
            throw std::runtime_error("SDK did not return contiguous frame timestamps");
    return std::move(capture.frames);
}

void WriteClip(const std::filesystem::path& output, const std::vector<Frame>& frames)
{
    // C++23 noreplace isn't available in UE 5.5's supported toolchain; do not overwrite existing files.
    if (std::filesystem::exists(output))
        throw std::runtime_error("Output JSON already exists; choose a new path");
    std::ofstream out(output, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.imbue(std::locale::classic());
    // Fixed decimals avoid exponents and bound the 52-channel JSON size.
    out << std::fixed << std::setprecision(6)
        << "{\"schema\":\"ailipsync.arkit52.v1\",\"fps\":" << Fps << ",\"channels\":[";
    for (std::size_t i = 0; i < Channels.size(); ++i)
        out << (i == 0 ? "\"" : ",\"") << Channels[i] << '"';
    out << "],\"frames\":[\n";
    for (std::size_t f = 0; f < frames.size(); ++f)
    {
        out << (f == 0 ? "[" : ",\n[");
        for (std::size_t i = 0; i < Channels.size(); ++i)
            out << (i == 0 ? "" : ",") << frames[f].weights[i];
        out << ']';
    }
    out << "\n]}\n";
    out.close();
}
}

int wmain(int argc, wchar_t* argv[])
{
    try
    {
        if (argc == 2 && std::wstring_view(argv[1]) == L"--help")
        {
            std::cout << "Usage: AILipSyncAudio2Face --input voice.wav --output clip.json --model model.json\n"
                "  [--emotion name=value]... [--upper-face-strength value] [--lower-face-strength value]\n"
                "  [--upper-face-smoothing value] [--lower-face-smoothing value]\n"
                "  AILipSyncAudio2Face --describe-model --model model.json [--output description.json]\n";
            return EXIT_SUCCESS;
        }
        std::filesystem::path input, output, model;
        Overrides options;
        const bool describe = argc > 1 && std::wstring_view(argv[1]) == L"--describe-model";
        for (int i = describe ? 2 : 1; i < argc; i += 2)
        {
            const std::wstring_view arg(argv[i]);
            if (i + 1 >= argc || std::wstring_view(argv[i + 1]).empty())
                throw std::runtime_error("Missing CLI argument value (use --help)");
            auto* destination = arg == L"--input" ? &input : arg == L"--output" ? &output : arg == L"--model" ? &model : nullptr;
            if (destination && destination->empty() && (!describe || destination != &input))
            {
                *destination = argv[i + 1];
                continue;
            }
            if (!describe && arg == L"--emotion")
            {
                const auto pair = Ascii(argv[i + 1]);
                const auto equals = pair.find('=');
                if (equals == 0 || equals == std::string::npos)
                    throw std::runtime_error("Expected --emotion name=value");
                if (!options.emotions.try_emplace(pair.substr(0, equals),
                        ParseValue(std::string_view(pair).substr(equals + 1), 1.0f)).second)
                    throw std::runtime_error("Repeated emotion name");
                continue;
            }
            if (!describe && arg.starts_with(L"--"))
            {
                const auto name = Ascii(arg.substr(2));
                const auto found = std::find_if(SkinParameters.begin(), SkinParameters.end(),
                    [&](const auto& item) { return item.name == name; });
                if (found != SkinParameters.end())
                {
                    auto& value = options.skin[found - SkinParameters.begin()];
                    if (value)
                        throw std::runtime_error("Repeated face parameter");
                    value = ParseValue(Ascii(argv[i + 1]), found->maximum);
                    continue;
                }
            }
            throw std::runtime_error("Unexpected or repeated CLI argument (use --help)");
        }
        if (!std::filesystem::is_regular_file(model))
            throw std::runtime_error("Model configuration file does not exist; specify --model model.json");
        if (describe)
        {
            DescribeModel(model, output);
            return EXIT_SUCCESS;
        }
        if (input.empty() || output.empty())
            throw std::runtime_error("Required: --input voice.wav --output clip.json --model model.json");
        const auto frames = Run(ReadWave(input), model, options);
        WriteClip(output, frames);
        std::cout << "Wrote " << frames.size() << " ARKit 52 frames at " << Fps << " fps.\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Audio2Face: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
