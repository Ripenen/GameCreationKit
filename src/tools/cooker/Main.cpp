#include "CookCache.hpp"
#include "BlenderExporter.hpp"
#include "CookerCommon.hpp"
#include "ModelCooker.hpp"
#include "ModelImporters.hpp"
#include "TextureCooker.hpp"
#include "core/AssetFormat.hpp"
#include "core/AssetPack.hpp"
#include "core/ConfigCodec.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace gck::cooker {
namespace {

struct CliOptions {
    std::filesystem::path srcDir;
    std::filesystem::path outDir;
    std::vector<std::filesystem::path> packPaths;
    std::filesystem::path cachePath;
    std::filesystem::path blenderExe;
    std::uint32_t jobs = 0;
    bool force = false;
    bool interactiveZeroArg = false;
};

void PrintUsage() {
    std::cerr
        << "Usage: GckCooker [--config <cooker.cfg>]\n"
        << "                 [--src <source_assets_dir> --out <cooked_out_dir>]\n"
        << "                 [--pack <out.gpack> ...] [--cache <cache_file>] [--blender <blender.exe>] [--jobs <N>] [--force]\n"
        << "       (With no arguments, automatically loads cooker.cfg next to GckCooker.exe.)\n";
}

std::filesystem::path GetExecutableDirectory() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size()) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

bool IsStandaloneConsoleWindow() noexcept {
    DWORD pids[2]{};
    return GetConsoleProcessList(pids, 2) == 1;
}

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool LoadConfigFile(const std::filesystem::path& cfgPath, CliOptions& opts) {
    std::string text;
    if (!ReadFileToString(cfgPath, text)) {
        return false;
    }
    const std::filesystem::path cfgDir = cfgPath.parent_path();
    auto resolvePath = [&](std::string_view rawVal) -> std::filesystem::path {
        std::filesystem::path p(Utf8ToWide(rawVal));
        if (p.is_relative() && !cfgDir.empty()) {
            p = cfgDir / p;
        }
        return p;
    };

    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view rawLine = (nl == std::string::npos)
            ? std::string_view(text).substr(pos)
            : std::string_view(text).substr(pos, nl - pos);
        pos = (nl == std::string::npos) ? (text.size() + 1) : (nl + 1);

        const std::string_view line = TrimAscii(rawLine);
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string key = ToLowerAscii(TrimAscii(line.substr(0, eq)));
        const std::string_view val = TrimAscii(line.substr(eq + 1));
        if (val.empty()) {
            continue;
        }

        if (key == "src" && opts.srcDir.empty()) {
            opts.srcDir = resolvePath(val);
        } else if (key == "out" && opts.outDir.empty()) {
            opts.outDir = resolvePath(val);
        } else if (key == "cache" && opts.cachePath.empty()) {
            opts.cachePath = resolvePath(val);
        } else if (key == "pack") {
            opts.packPaths.push_back(resolvePath(val));
        } else if (key == "blender" && opts.blenderExe.empty()) {
            opts.blenderExe = resolvePath(val);
        } else if (key == "jobs" && opts.jobs == 0) {
            const long n = std::strtol(std::string(val).c_str(), nullptr, 10);
            if (n > 0 && n <= 256) {
                opts.jobs = static_cast<std::uint32_t>(n);
            }
        } else if (key == "force") {
            const std::string low = ToLowerAscii(val);
            if (low == "1" || low == "true" || low == "yes") {
                opts.force = true;
            }
        }
    }
    return true;
}

bool ParseCli(int argc, char** argv, CliOptions& opts) {
    std::filesystem::path configPath;
    std::vector<std::filesystem::path> cliPacks;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto nextValue = [&](std::string_view flag) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << flag << "\n";
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "--config" || arg == "-c") {
            const char* v = nextValue(arg);
            if (!v) return false;
            configPath = std::filesystem::path(Utf8ToWide(v));
        } else if (arg == "--src") {
            const char* v = nextValue(arg);
            if (!v) return false;
            opts.srcDir = std::filesystem::path(Utf8ToWide(v));
        } else if (arg == "--out") {
            const char* v = nextValue(arg);
            if (!v) return false;
            opts.outDir = std::filesystem::path(Utf8ToWide(v));
        } else if (arg == "--pack") {
            const char* v = nextValue(arg);
            if (!v) return false;
            cliPacks.emplace_back(Utf8ToWide(v));
        } else if (arg == "--cache") {
            const char* v = nextValue(arg);
            if (!v) return false;
            opts.cachePath = std::filesystem::path(Utf8ToWide(v));
        } else if (arg == "--blender") {
            const char* v = nextValue(arg);
            if (!v) return false;
            opts.blenderExe = std::filesystem::path(Utf8ToWide(v));
        } else if (arg == "--jobs" || arg == "-j") {
            const char* v = nextValue(arg);
            if (!v) return false;
            char* endPtr = nullptr;
            const long n = std::strtol(v, &endPtr, 10);
            if (!endPtr || endPtr == v || *endPtr != '\0' || n <= 0 || n > 256) {
                std::cerr << "Invalid --jobs value: " << v << "\n";
                return false;
            }
            opts.jobs = static_cast<std::uint32_t>(n);
        } else if (arg == "--force" || arg == "-f") {
            opts.force = true;
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            std::exit(0);
        } else {
            std::cerr << "Unknown argument: " << arg << "\n";
            return false;
        }
    }

    if (argc == 1) {
        opts.interactiveZeroArg = true;
        configPath = GetExecutableDirectory() / L"cooker.cfg";
    }

    if (!configPath.empty()) {
        if (!LoadConfigFile(configPath, opts)) {
            std::cerr << "[GckCooker] Failed to load config: " << WideToUtf8(configPath.wstring()) << "\n";
            return false;
        }
    }

    if (!cliPacks.empty()) {
        opts.packPaths = std::move(cliPacks);
    }

    if (opts.srcDir.empty() || opts.outDir.empty()) {
        std::cerr << "Both --src and --out are required (or provide cooker.cfg).\n";
        return false;
    }
    if (opts.jobs == 0) {
        const unsigned int hw = std::thread::hardware_concurrency();
        opts.jobs = hw > 0 ? hw : 4u;
    }
    return true;
}

enum class AssetKind : std::uint8_t {
    Texture,
    Model,
    StandaloneAnimation,
    Config,
    Passthrough,
};

struct AssetTask {
    AssetKind kind = AssetKind::Passthrough;
    std::filesystem::path sourcePath;
    std::string logicalPath;
    ImportConfig importCfg;
};

bool IsTextureExt(const std::filesystem::path& p) {
    return HasExtensionCI(p, ".png") || HasExtensionCI(p, ".jpg") || HasExtensionCI(p, ".jpeg") ||
           HasExtensionCI(p, ".tga") || HasExtensionCI(p, ".bmp");
}

bool IsModelExt(const std::filesystem::path& p) {
    return HasExtensionCI(p, ".glb") || HasExtensionCI(p, ".gltf") ||
           HasExtensionCI(p, ".fbx") || HasExtensionCI(p, ".obj") ||
           HasExtensionCI(p, ".blend");
}

bool IsConfigExt(const std::filesystem::path& p) {
    if (!HasExtensionCI(p, ".json")) {
        return false;
    }
    const std::string nameLower = ToLowerAscii(WideToUtf8(p.filename().wstring()));
    return !(nameLower.size() >= 8 && nameLower.ends_with(".ik.json"));
}

bool IsIgnoredAuxiliaryFile(const std::filesystem::path& p, const std::unordered_set<std::string>& gltfDirsLower) {
    if (HasExtensionCI(p, ".import") || HasExtensionCI(p, ".mtl") ||
        HasExtensionCI(p, ".blend1") || HasExtensionCI(p, ".blend2")) {
        return true;
    }
    if (HasExtensionCI(p, ".bin")) {
        const std::string dirLower = ToLowerAscii(WideToUtf8(p.parent_path().lexically_normal().wstring()));
        if (gltfDirsLower.find(dirLower) != gltfDirsLower.end()) {
            return true;
        }
    }
    return false;
}

template <typename Fn>
void RunParallel(std::size_t itemCount, std::uint32_t threadCount, Fn&& fn) {
    if (itemCount == 0) {
        return;
    }
    const std::size_t workerCount = std::min<std::size_t>(itemCount, std::max<std::uint32_t>(1u, threadCount));
    if (workerCount == 1) {
        for (std::size_t i = 0; i < itemCount; ++i) {
            fn(i);
        }
        return;
    }

    std::atomic<std::size_t> nextIndex{0};
    std::vector<std::thread> workers;
    workers.reserve(workerCount);
    for (std::size_t w = 0; w < workerCount; ++w) {
        workers.emplace_back([&]() {
            for (;;) {
                const std::size_t idx = nextIndex.fetch_add(1, std::memory_order_relaxed);
                if (idx >= itemCount) {
                    break;
                }
                fn(idx);
            }
        });
    }
    for (std::thread& t : workers) {
        t.join();
    }
}

struct CookStats {
    std::atomic<std::uint32_t> texturesCooked{0};
    std::atomic<std::uint32_t> modelsCooked{0};
    std::atomic<std::uint32_t> animsCooked{0};
    std::atomic<std::uint32_t> configsCooked{0};
    std::atomic<std::uint32_t> passthroughCopied{0};
    std::atomic<std::uint32_t> cachedSkipped{0};
    std::atomic<std::uint32_t> errors{0};
};

} // namespace
} // namespace gck::cooker

int main(int argc, char** argv) {
    using namespace gck;
    using namespace gck::cooker;

    const auto startTime = std::chrono::steady_clock::now();

    CliOptions opts;
    if (!ParseCli(argc, argv, opts)) {
        PrintUsage();
        return 1;
    }

    std::error_code ec;
    opts.srcDir = std::filesystem::weakly_canonical(opts.srcDir, ec);
    if (ec || !std::filesystem::is_directory(opts.srcDir)) {
        std::cerr << "[GckCooker] Source directory does not exist: " << WideToUtf8(opts.srcDir.wstring()) << "\n";
        return 1;
    }
    std::filesystem::create_directories(opts.outDir, ec);
    if (ec) {
        std::cerr << "[GckCooker] Failed to create output directory: " << WideToUtf8(opts.outDir.wstring()) << "\n";
        return 1;
    }
    opts.outDir = std::filesystem::weakly_canonical(opts.outDir, ec);
    SetConfiguredBlenderExecutable(opts.blenderExe);

    // Initialize BC7 / BC1-BC5 lookup tables ONCE before spawning worker threads.
    InitTextureEncoders();

    CookCache cache;
    if (!opts.cachePath.empty() && !opts.force) {
        cache.Load(opts.cachePath);
    }

    // 1. Discover all source files under --src
    std::vector<std::filesystem::path> allFiles;
    std::unordered_set<std::string> gltfDirsLower;
    std::unordered_set<std::string> blendCookedOutputsLower;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(opts.srcDir)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::filesystem::path p = entry.path().lexically_normal();
        if (HasExtensionCI(p, ".gltf")) {
            gltfDirsLower.insert(ToLowerAscii(WideToUtf8(p.parent_path().lexically_normal().wstring())));
        } else if (HasExtensionCI(p, ".blend")) {
            const std::filesystem::path rel = p.lexically_relative(opts.srcDir);
            const std::string logical = CleanAssetPath(WideToUtf8(rel.wstring()));
            if (!logical.empty()) {
                blendCookedOutputsLower.insert(NormalizeAssetPath(MapSourceToCookedPath(logical)));
            }
        }
        allFiles.push_back(p);
    }
    std::sort(allFiles.begin(), allFiles.end());

    std::vector<AssetTask> phase1Tasks;
    std::vector<AssetTask> phase2AnimTasks;
    phase1Tasks.reserve(allFiles.size());

    for (const std::filesystem::path& filePath : allFiles) {
        if (IsIgnoredAuxiliaryFile(filePath, gltfDirsLower)) {
            continue;
        }

        const std::filesystem::path rel = filePath.lexically_relative(opts.srcDir);
        const std::string logical = CleanAssetPath(WideToUtf8(rel.wstring()));
        if (logical.empty()) {
            continue;
        }

        AssetTask task;
        task.sourcePath = filePath;
        task.logicalPath = logical;

        if (IsTextureExt(filePath)) {
            task.kind = AssetKind::Texture;
            task.importCfg = LoadImportConfigForAsset(filePath);
            phase1Tasks.push_back(std::move(task));
        } else if (IsModelExt(filePath)) {
            task.importCfg = LoadImportConfigForAsset(filePath);
            if (HasExtensionCI(filePath, ".fbx") &&
                (task.importCfg.GetString("targetskeleton").has_value() || IsFbxAnimationOnlyFile(filePath))) {
                task.kind = AssetKind::StandaloneAnimation;
                phase2AnimTasks.push_back(std::move(task));
            } else if (!HasExtensionCI(filePath, ".blend") &&
                       blendCookedOutputsLower.find(NormalizeAssetPath(MapSourceToCookedPath(logical))) !=
                           blendCookedOutputsLower.end()) {
                // .blend takes priority over sibling .glb/.gltf/.fbx/.obj with the same cooked .gmdl path.
                continue;
            } else {
                task.kind = AssetKind::Model;
                phase1Tasks.push_back(std::move(task));
            }
        } else if (IsConfigExt(filePath)) {
            task.kind = AssetKind::Config;
            phase1Tasks.push_back(std::move(task));
        } else {
            task.kind = AssetKind::Passthrough;
            phase1Tasks.push_back(std::move(task));
        }
    }

    CookStats stats;
    std::mutex outputListMutex;
    std::mutex logMutex;
    std::vector<std::string> allOutputLogicalPaths;
    allOutputLogicalPaths.reserve(allFiles.size() * 2);

    const auto recordOutputs = [&](const std::vector<std::string>& outputs) {
        std::lock_guard<std::mutex> lock(outputListMutex);
        allOutputLogicalPaths.insert(allOutputLogicalPaths.end(), outputs.begin(), outputs.end());
    };

    const auto logError = [&](std::string_view logical, std::string_view msg) {
        stats.errors.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(logMutex);
        std::cerr << "[GckCooker] ERROR (" << logical << "): " << msg << "\n";
    };

    const auto processTask = [&](const AssetTask& task) {
        try {
            if (task.kind == AssetKind::Texture) {
                std::vector<std::string> cachedOutputs;
                if (!opts.force && cache.TryReuseCached(
                        task.logicalPath, kGtexFormatVersion, task.sourcePath, opts.srcDir, opts.outDir, cachedOutputs)) {
                    stats.cachedSkipped.fetch_add(1, std::memory_order_relaxed);
                    recordOutputs(cachedOutputs);
                    return;
                }

                const std::string outLogical = MapSourceToCookedPath(task.logicalPath);
                const std::filesystem::path outPath = opts.outDir / std::filesystem::path(Utf8ToWide(outLogical));
                CookTextureFileToGtex(task.sourcePath, task.logicalPath, task.importCfg, outPath);

                std::uint64_t inputHash = 0;
                CookCache::ComputeInputHash(kGtexFormatVersion, task.sourcePath, opts.srcDir, {}, inputHash);
                std::vector<std::string> outs{outLogical};
                cache.Record(task.logicalPath, inputHash, {}, outs);
                recordOutputs(outs);
                stats.texturesCooked.fetch_add(1, std::memory_order_relaxed);
            } else if (task.kind == AssetKind::Model) {
                const std::uint32_t combinedModelVer =
                    (kGmdlFormatVersion) | (kGskelFormatVersion << 8) | (kGanimFormatVersion << 16) | (kGtexFormatVersion << 24);
                std::vector<std::string> cachedOutputs;
                if (!opts.force && cache.TryReuseCached(
                        task.logicalPath, combinedModelVer, task.sourcePath, opts.srcDir, opts.outDir, cachedOutputs)) {
                    stats.cachedSkipped.fetch_add(1, std::memory_order_relaxed);
                    recordOutputs(cachedOutputs);
                    return;
                }

                ModelCookResult res = CookModelAsset(
                    task.sourcePath, task.logicalPath, opts.srcDir, opts.outDir, task.importCfg);
                std::uint64_t inputHash = 0;
                CookCache::ComputeInputHash(
                    combinedModelVer, task.sourcePath, opts.srcDir, res.dependencyLogicalPaths, inputHash);
                cache.Record(task.logicalPath, inputHash, std::move(res.dependencyLogicalPaths), res.outputLogicalPaths);
                recordOutputs(res.outputLogicalPaths);
                stats.modelsCooked.fetch_add(1, std::memory_order_relaxed);
            } else if (task.kind == AssetKind::StandaloneAnimation) {
                const std::uint32_t animVer = (kGanimFormatVersion) | (kGskelFormatVersion << 8);
                std::vector<std::string> cachedOutputs;
                if (!opts.force && cache.TryReuseCached(
                        task.logicalPath, animVer, task.sourcePath, opts.srcDir, opts.outDir, cachedOutputs)) {
                    stats.cachedSkipped.fetch_add(1, std::memory_order_relaxed);
                    recordOutputs(cachedOutputs);
                    return;
                }

                ModelCookResult res = CookStandaloneFbxAnimationAsset(
                    task.sourcePath, task.logicalPath, opts.srcDir, opts.outDir, task.importCfg);
                std::uint64_t inputHash = 0;
                CookCache::ComputeInputHash(
                    animVer, task.sourcePath, opts.srcDir, res.dependencyLogicalPaths, inputHash);
                cache.Record(task.logicalPath, inputHash, std::move(res.dependencyLogicalPaths), res.outputLogicalPaths);
                recordOutputs(res.outputLogicalPaths);
                stats.animsCooked.fetch_add(1, std::memory_order_relaxed);
            } else if (task.kind == AssetKind::Config) {
                std::vector<std::string> cachedOutputs;
                if (!opts.force && cache.TryReuseCached(
                        task.logicalPath, kGcfgFormatVersion, task.sourcePath, opts.srcDir, opts.outDir, cachedOutputs)) {
                    stats.cachedSkipped.fetch_add(1, std::memory_order_relaxed);
                    recordOutputs(cachedOutputs);
                    return;
                }

                std::string jsonText;
                if (!ReadFileToString(task.sourcePath, jsonText)) {
                    throw std::runtime_error("Could not read config JSON asset");
                }
                std::vector<std::uint8_t> gcfgBytes;
                std::string compileErr;
                if (!CompileJsonToGcfg(jsonText, gcfgBytes, &compileErr)) {
                    throw std::runtime_error("Config JSON compile error: " + compileErr);
                }

                const std::string outLogical = MapSourceToCookedPath(task.logicalPath);
                const std::filesystem::path outPath = opts.outDir / std::filesystem::path(Utf8ToWide(outLogical));
                WriteFileBytesAtomic(outPath, gcfgBytes);

                std::uint64_t inputHash = 0;
                CookCache::ComputeInputHash(kGcfgFormatVersion, task.sourcePath, opts.srcDir, {}, inputHash);
                std::vector<std::string> outs{outLogical};
                cache.Record(task.logicalPath, inputHash, {}, outs);
                recordOutputs(outs);
                stats.configsCooked.fetch_add(1, std::memory_order_relaxed);
            } else {
                // Passthrough asset (.wav, .ttf, .ini, etc.)
                constexpr std::uint32_t kPassthroughVer = 1;
                std::vector<std::string> cachedOutputs;
                if (!opts.force && cache.TryReuseCached(
                        task.logicalPath, kPassthroughVer, task.sourcePath, opts.srcDir, opts.outDir, cachedOutputs)) {
                    stats.cachedSkipped.fetch_add(1, std::memory_order_relaxed);
                    recordOutputs(cachedOutputs);
                    return;
                }

                std::vector<std::uint8_t> bytes;
                if (!ReadFileBytes(task.sourcePath, bytes)) {
                    throw std::runtime_error("Could not read passthrough asset");
                }
                const std::filesystem::path outPath = opts.outDir / std::filesystem::path(Utf8ToWide(task.logicalPath));
                WriteFileBytesAtomic(outPath, bytes);

                std::uint64_t inputHash = 0;
                CookCache::ComputeInputHash(kPassthroughVer, task.sourcePath, opts.srcDir, {}, inputHash);
                std::vector<std::string> outs{task.logicalPath};
                cache.Record(task.logicalPath, inputHash, {}, outs);
                recordOutputs(outs);
                stats.passthroughCopied.fetch_add(1, std::memory_order_relaxed);
            }
        } catch (const std::exception& ex) {
            logError(task.logicalPath, ex.what());
        } catch (...) {
            logError(task.logicalPath, "unknown exception");
        }
    };

    // 2. Execute Phase 1 (textures, models, passthrough) in parallel
    RunParallel(phase1Tasks.size(), opts.jobs, [&](std::size_t i) {
        processTask(phase1Tasks[i]);
    });

    // 3. Execute Phase 2 (standalone FBX animations referencing cooked .gskel) in parallel
    RunParallel(phase2AnimTasks.size(), opts.jobs, [&](std::size_t i) {
        processTask(phase2AnimTasks[i]);
    });

    if (stats.errors.load() > 0) {
        if (!opts.cachePath.empty()) {
            try {
                cache.Save(opts.cachePath);
            } catch (const std::exception& ex) {
                std::cerr << "[GckCooker] WARNING: failed to save cache: " << ex.what() << "\n";
            }
        }
        std::cerr << "[GckCooker] Failed with " << stats.errors.load() << " error(s).\n";
        return 1;
    }

    // 4. Deduplicate and sort active cooked output paths
    std::vector<std::string> uniqueOutputs;
    uniqueOutputs.reserve(allOutputLogicalPaths.size());
    {
        std::unordered_set<std::string> seenLower;
        for (const std::string& p : allOutputLogicalPaths) {
            const std::string lower = NormalizeAssetPath(p);
            if (!lower.empty() && seenLower.insert(lower).second) {
                uniqueOutputs.push_back(p);
            }
        }
    }
    std::sort(uniqueOutputs.begin(), uniqueOutputs.end());

    // 5. Optionally build .gpack archive(s) (supports writing to multiple targets such as Release + Debug)
    std::size_t packEntryCount = 0;
    std::size_t packsWritten = 0;
    if (!opts.packPaths.empty()) {
        const std::uint32_t totalChanged =
            stats.texturesCooked.load() + stats.modelsCooked.load() +
            stats.animsCooked.load() + stats.configsCooked.load() +
            stats.passthroughCopied.load();

        // Compute deterministic manifest hash so adding/removing/renaming files always rebuilds .gpack.
        std::uint64_t manifestHash = kFnv1aOffsetBasis;
        for (const std::string& p : uniqueOutputs) {
            manifestHash = HashStringFnv1a64(NormalizeAssetPath(p), manifestHash);
            const std::uint8_t sep = 0u;
            manifestHash = HashBytesFnv1a64({&sep, 1}, manifestHash);
        }

        constexpr std::string_view kPackManifestKey = "__gpack_manifest__";
        const bool contentChanged = opts.force || totalChanged > 0 ||
            cache.GetStoredHash(kPackManifestKey) != manifestHash;

        const auto isPackHeaderValid = [&](const std::filesystem::path& packPath) -> bool {
            if (!std::filesystem::is_regular_file(packPath, ec) || ec) {
                return false;
            }
            std::FILE* rawPack = nullptr;
            GpackHeader hdr{};
            bool validHdr = false;
            if (_wfopen_s(&rawPack, packPath.c_str(), L"rb") == 0 && rawPack) {
                validHdr = (std::fread(&hdr, 1, sizeof(hdr), rawPack) == sizeof(hdr)) &&
                    ValidateAssetHeader(hdr.common, kGpackMagic, kGpackFormatVersion, sizeof(GpackHeader)) &&
                    hdr.entryCount == uniqueOutputs.size();
                std::fclose(rawPack);
            }
            return validHdr;
        };

        std::vector<std::filesystem::path> targetsToUpdate;
        targetsToUpdate.reserve(opts.packPaths.size());
        for (const std::filesystem::path& packPath : opts.packPaths) {
            if (contentChanged || !isPackHeaderValid(packPath)) {
                targetsToUpdate.push_back(packPath);
            }
        }

        packEntryCount = uniqueOutputs.size();
        if (!targetsToUpdate.empty()) {
            const std::filesystem::path stagedPack = opts.outDir / L"_staging.gpack.tmp";
            try {
                std::vector<AssetPackFileEntry> entries;
                entries.reserve(uniqueOutputs.size());
                for (const std::string& logical : uniqueOutputs) {
                    entries.push_back({
                        .logicalPath = logical,
                        .filePath = opts.outDir / std::filesystem::path(Utf8ToWide(logical)),
                        .flags = 0u,
                    });
                }
                WriteAssetPackFromFiles(stagedPack, entries, kGpackDefaultAlignment);

                for (std::size_t idx = 0; idx < targetsToUpdate.size(); ++idx) {
                    const std::filesystem::path& dest = targetsToUpdate[idx];
                    if (dest.has_parent_path()) {
                        std::filesystem::create_directories(dest.parent_path(), ec);
                    }
                    const std::filesystem::path destTmp = dest.wstring() + L".tmp";
                    if (idx + 1 == targetsToUpdate.size()) {
                        std::error_code mvEc;
                        std::filesystem::rename(stagedPack, destTmp, mvEc);
                        if (mvEc) {
                            std::filesystem::copy_file(stagedPack, destTmp, std::filesystem::copy_options::overwrite_existing);
                            std::error_code rmEc;
                            std::filesystem::remove(stagedPack, rmEc);
                        }
                    } else {
                        std::filesystem::copy_file(stagedPack, destTmp, std::filesystem::copy_options::overwrite_existing);
                    }
                    std::filesystem::rename(destTmp, dest);
                    ++packsWritten;
                }
                cache.Record(kPackManifestKey, manifestHash, {}, {});
            } catch (const std::exception& ex) {
                std::error_code rmEc;
                std::filesystem::remove(stagedPack, rmEc);
                std::cerr << "[GckCooker] ERROR writing .gpack: " << ex.what() << "\n";
                return 1;
            }
        }
    }

    // 6. Save incremental cook cache
    if (!opts.cachePath.empty()) {
        try {
            if (opts.cachePath.has_parent_path()) {
                std::filesystem::create_directories(opts.cachePath.parent_path(), ec);
            }
            cache.Save(opts.cachePath);
        } catch (const std::exception& ex) {
            std::cerr << "[GckCooker] WARNING: failed to save cache: " << ex.what() << "\n";
        }
    }

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startTime).count();

    std::cout << "[GckCooker] Done in " << elapsedMs << " ms | "
              << "textures=" << stats.texturesCooked.load()
              << " models=" << stats.modelsCooked.load()
              << " anims=" << stats.animsCooked.load()
              << " configs=" << stats.configsCooked.load()
              << " passthrough=" << stats.passthroughCopied.load()
              << " cached=" << stats.cachedSkipped.load();
    if (!opts.packPaths.empty()) {
        std::cout << " | gpack=" << (packsWritten > 0 ? "rebuilt" : "up-to-date")
                  << " (" << packEntryCount << " entries, " << opts.packPaths.size() << " target(s))";
    }
    std::cout << "\n";

    if (opts.interactiveZeroArg && IsStandaloneConsoleWindow()) {
        std::cout << "\nPress Enter to close...";
        std::cin.get();
    }
    return 0;
}
