#include "BlenderExporter.hpp"

#include "CookerCommon.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gck::cooker {
namespace {

std::mutex g_blenderConfigMutex;
std::filesystem::path g_configuredBlenderExe;
std::filesystem::path g_cachedBlenderExe;
std::mutex g_blenderExecMutex;
std::atomic<std::uint64_t> g_exportTempSeq{0};

std::string ReadEnvVarUtf8(const wchar_t* name) {
    wchar_t* raw = nullptr;
    std::size_t len = 0;
    if (_wdupenv_s(&raw, &len, name) != 0 || !raw) {
        return {};
    }
    std::wstring val(raw);
    std::free(raw);
    return WideToUtf8(val);
}

std::filesystem::path ReadEnvPath(const wchar_t* name) {
    const std::string utf8 = ReadEnvVarUtf8(name);
    if (utf8.empty()) {
        return {};
    }
    return std::filesystem::path(Utf8ToWide(utf8));
}

std::filesystem::path AcceptExecutableOrDir(const std::filesystem::path& candidate) {
    if (candidate.empty()) {
        return {};
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
        return candidate;
    }
    if (std::filesystem::is_directory(candidate, ec)) {
        const std::filesystem::path exe = candidate / L"blender.exe";
        if (std::filesystem::is_regular_file(exe, ec)) {
            return exe;
        }
    }
    return {};
}

std::vector<int> ExtractVersionNumbers(const std::filesystem::path& p) {
    std::vector<int> nums;
    const std::string s = WideToUtf8(p.wstring());
    std::size_t i = 0;
    while (i < s.size()) {
        if (std::isdigit(static_cast<unsigned char>(s[i]))) {
            int val = 0;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
                val = val * 10 + (s[i] - '0');
                ++i;
            }
            nums.push_back(val);
        } else {
            ++i;
        }
    }
    return nums;
}

std::filesystem::path FindLatestBlenderInStandardLocations() {
    std::vector<std::filesystem::path> roots;
    if (const std::filesystem::path p = ReadEnvPath(L"ProgramFiles"); !p.empty()) {
        roots.push_back(p / L"Blender Foundation");
    } else {
        roots.emplace_back(L"C:\\Program Files\\Blender Foundation");
    }
    if (const std::filesystem::path p = ReadEnvPath(L"LOCALAPPDATA"); !p.empty()) {
        roots.push_back(p / L"Programs" / L"Blender Foundation");
    }
    if (const std::filesystem::path p = ReadEnvPath(L"ProgramFiles(x86)"); !p.empty()) {
        roots.push_back(p / L"Steam" / L"steamapps" / L"common" / L"Blender");
    } else {
        roots.emplace_back(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Blender");
    }
    roots.emplace_back(L"D:\\SteamLibrary\\steamapps\\common\\Blender");
    roots.emplace_back(L"F:\\SteamLibrary\\steamapps\\common\\Blender");
    if (const std::filesystem::path home = ReadEnvPath(L"USERPROFILE"); !home.empty()) {
        roots.push_back(home / L"scoop" / L"apps" / L"blender" / L"current");
    }

    std::vector<std::filesystem::path> found;
    std::error_code ec;
    for (const std::filesystem::path& root : roots) {
        if (!std::filesystem::exists(root, ec)) {
            continue;
        }
        const std::filesystem::path direct = root / L"blender.exe";
        if (std::filesystem::is_regular_file(direct, ec)) {
            found.push_back(direct);
        }
        if (std::filesystem::is_directory(root, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
                if (!entry.is_directory(ec)) {
                    continue;
                }
                const std::filesystem::path sub = entry.path() / L"blender.exe";
                if (std::filesystem::is_regular_file(sub, ec)) {
                    found.push_back(sub);
                }
            }
        }
    }

    if (found.empty()) {
        return {};
    }
    std::sort(found.begin(), found.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) {
        return ExtractVersionNumbers(a) > ExtractVersionNumbers(b);
    });
    return found.front();
}

std::wstring QuoteWin32Arg(std::wstring_view arg) {
    if (arg.empty()) {
        return L"\"\"";
    }
    const bool needsQuotes = arg.find_first_of(L" \t\n\v\"") != std::wstring_view::npos;
    if (!needsQuotes) {
        return std::wstring(arg);
    }
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(ch);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

struct ScopedHandle {
    HANDLE handle = nullptr;
    ~ScopedHandle() {
        if (handle && handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }
};

struct TempFileCleanup {
    std::filesystem::path pyPath;
    std::filesystem::path depsPath;
    ~TempFileCleanup() {
        std::error_code ec;
        if (!pyPath.empty()) {
            std::filesystem::remove(pyPath, ec);
        }
        if (!depsPath.empty()) {
            std::filesystem::remove(depsPath, ec);
        }
    }
};

constexpr const char* kBlenderExportPy = R"PY(
import sys
from pathlib import Path
import bpy

argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
if len(argv) < 2:
    raise RuntimeError("Expected <out_glb> <out_deps>")

out_glb = Path(argv[0]).resolve()
out_deps = Path(argv[1]).resolve()
out_glb.parent.mkdir(parents=True, exist_ok=True)
out_deps.parent.mkdir(parents=True, exist_ok=True)

# Ensure OBJECT mode so modifier updates and glTF export succeed cleanly.
try:
    if bpy.context.active_object is not None and bpy.context.active_object.mode != "OBJECT":
        bpy.ops.object.mode_set(mode="OBJECT")
except Exception:
    pass

# Record external unpacked image file dependencies for CookCache invalidation.
ext_deps = []
for img in bpy.data.images:
    if img.packed_file is None and img.filepath:
        try:
            abs_p = Path(bpy.path.abspath(img.filepath)).resolve()
            if abs_p.is_file():
                ext_deps.append(str(abs_p))
        except Exception:
            pass
out_deps.write_text("\n".join(sorted(set(ext_deps))), encoding="utf-8")

# Temporarily triangulate visible non-triangle meshes preserving custom split normals.
temp_mods = []
for obj in bpy.data.objects:
    if obj.type != "MESH" or not obj.visible_get() or obj.data is None:
        continue
    if any(len(poly.vertices) > 3 for poly in obj.data.polygons):
        mod = obj.modifiers.new(name="_GCK_CookTriangulate", type="TRIANGULATE")
        mod.keep_custom_normals = True
        temp_mods.append((obj, mod.name))

op_props = set(bpy.ops.export_scene.gltf.get_rna_type().properties.keys())
desired = {
    "filepath": str(out_glb),
    "export_format": "GLB",
    "use_selection": False,
    "use_visible": True,
    "export_yup": True,
    "export_apply": True,
    "export_texcoords": True,
    "export_normals": True,
    "export_tangents": True,
    "export_materials": "EXPORT",
    "export_image_format": "AUTO",
    "export_skins": True,
    "export_def_bones": True,
    "export_all_influences": False,
    "export_animations": True,
    "export_animation_mode": "ACTIONS",
    "export_nla_strips": True,
    "export_bake_animation": True,
    "export_force_sampling": True,
    "export_anim_slide_to_zero": True,
    "export_lights": False,
    "export_cameras": False,
}
filtered = {k: v for k, v in desired.items() if k in op_props}

try:
    bpy.ops.export_scene.gltf(**filtered)
finally:
    for obj, mod_name in temp_mods:
        mod = obj.modifiers.get(mod_name)
        if mod is not None:
            obj.modifiers.remove(mod)
)PY";

std::string TailLines(std::string_view text, std::size_t maxLines = 18) {
    if (text.empty()) {
        return {};
    }
    std::vector<std::string_view> lines;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view line = (nl == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, nl - pos);
        if (!line.empty()) {
            lines.push_back(line);
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    const std::size_t start = (lines.size() > maxLines) ? (lines.size() - maxLines) : 0;
    std::string out;
    for (std::size_t i = start; i < lines.size(); ++i) {
        if (!out.empty()) {
            out.push_back('\n');
        }
        out.append(lines[i]);
    }
    return out;
}

} // namespace

void SetConfiguredBlenderExecutable(std::filesystem::path blenderExe) {
    std::lock_guard<std::mutex> lock(g_blenderConfigMutex);
    g_configuredBlenderExe = std::move(blenderExe);
    g_cachedBlenderExe.clear();
}

std::filesystem::path ResolveBlenderExecutable() {
    std::lock_guard<std::mutex> lock(g_blenderConfigMutex);
    if (!g_cachedBlenderExe.empty()) {
        return g_cachedBlenderExe;
    }

    if (const std::filesystem::path p = AcceptExecutableOrDir(g_configuredBlenderExe); !p.empty()) {
        g_cachedBlenderExe = p;
        return g_cachedBlenderExe;
    }

    for (const wchar_t* envName : {L"BLENDER_EXE", L"BLENDER_PATH"}) {
        if (const std::filesystem::path p = AcceptExecutableOrDir(ReadEnvPath(envName)); !p.empty()) {
            g_cachedBlenderExe = p;
            return g_cachedBlenderExe;
        }
    }

    wchar_t pathBuf[MAX_PATH]{};
    const DWORD foundLen = SearchPathW(nullptr, L"blender.exe", nullptr, MAX_PATH, pathBuf, nullptr);
    if (foundLen > 0 && foundLen < MAX_PATH) {
        if (const std::filesystem::path p = AcceptExecutableOrDir(pathBuf); !p.empty()) {
            g_cachedBlenderExe = p;
            return g_cachedBlenderExe;
        }
    }

    if (const std::filesystem::path p = FindLatestBlenderInStandardLocations(); !p.empty()) {
        g_cachedBlenderExe = p;
        return g_cachedBlenderExe;
    }

    throw std::runtime_error(
        "Blender executable not found for cooking .blend asset. "
        "Install Blender or specify --blender <path> / blender=<path> in cooker.cfg / BLENDER_PATH.");
}

void ExportBlendFileToGlb(
    const std::filesystem::path& blendPath,
    const std::filesystem::path& outGlbPath,
    std::vector<std::filesystem::path>& outExternalImageDeps) {
    outExternalImageDeps.clear();

    const std::filesystem::path blenderExe = ResolveBlenderExecutable();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(blendPath, ec)) {
        throw std::runtime_error("Blend source file does not exist: " + WideToUtf8(blendPath.wstring()));
    }

    const std::uint64_t seq = g_exportTempSeq.fetch_add(1, std::memory_order_relaxed);
    const DWORD pid = GetCurrentProcessId();
    const std::filesystem::path tempRoot = outGlbPath.has_parent_path()
        ? outGlbPath.parent_path()
        : std::filesystem::temp_directory_path();
    std::filesystem::create_directories(tempRoot, ec);

    TempFileCleanup cleanup;
    cleanup.pyPath = tempRoot / (L"_gck_export_" + std::to_wstring(pid) + L"_" + std::to_wstring(seq) + L".py");
    cleanup.depsPath = tempRoot / (L"_gck_deps_" + std::to_wstring(pid) + L"_" + std::to_wstring(seq) + L".txt");

    {
        std::ofstream pyOut(cleanup.pyPath, std::ios::binary | std::ios::trunc);
        if (!pyOut.is_open()) {
            throw std::runtime_error("Failed to create temporary Blender export script: " +
                WideToUtf8(cleanup.pyPath.wstring()));
        }
        pyOut << kBlenderExportPy;
    }

    std::lock_guard<std::mutex> execLock(g_blenderExecMutex);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    ScopedHandle readPipe;
    ScopedHandle writePipe;
    if (!CreatePipe(&readPipe.handle, &writePipe.handle, &sa, 0)) {
        throw std::runtime_error("CreatePipe failed while launching Blender");
    }
    SetHandleInformation(readPipe.handle, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe.handle;
    si.hStdError = writePipe.handle;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    std::wstring cmdLine = QuoteWin32Arg(blenderExe.wstring()) +
        L" --background --factory-startup " + QuoteWin32Arg(blendPath.wstring()) +
        L" --python " + QuoteWin32Arg(cleanup.pyPath.wstring()) +
        L" -- " + QuoteWin32Arg(outGlbPath.wstring()) +
        L" " + QuoteWin32Arg(cleanup.depsPath.wstring());

    PROCESS_INFORMATION pi{};
    const BOOL launched = CreateProcessW(
        blenderExe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);
    CloseHandle(writePipe.handle);
    writePipe.handle = nullptr;

    if (!launched) {
        throw std::runtime_error("Failed to launch Blender executable: " + WideToUtf8(blenderExe.wstring()));
    }

    ScopedHandle procHandle{pi.hProcess};
    ScopedHandle threadHandle{pi.hThread};

    std::string blenderOutput;
    char buf[4096];
    DWORD bytesRead = 0;
    while (ReadFile(readPipe.handle, buf, sizeof(buf), &bytesRead, nullptr) && bytesRead > 0) {
        blenderOutput.append(buf, bytesRead);
    }

    WaitForSingleObject(procHandle.handle, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(procHandle.handle, &exitCode);

    if (exitCode != 0 || !std::filesystem::is_regular_file(outGlbPath, ec) ||
        std::filesystem::file_size(outGlbPath, ec) == 0) {
        std::ostringstream oss;
        oss << "Blender export failed (exit=" << exitCode << ") for "
            << WideToUtf8(blendPath.wstring());
        const std::string tail = TailLines(blenderOutput);
        if (!tail.empty()) {
            oss << "\n" << tail;
        }
        throw std::runtime_error(oss.str());
    }

    std::string depsText;
    if (ReadFileToString(cleanup.depsPath, depsText)) {
        std::size_t pos = 0;
        while (pos <= depsText.size()) {
            const std::size_t nl = depsText.find('\n', pos);
            std::string_view line = (nl == std::string_view::npos)
                ? std::string_view(depsText).substr(pos)
                : std::string_view(depsText).substr(pos, nl - pos);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                line.remove_suffix(1);
            }
            if (!line.empty()) {
                outExternalImageDeps.emplace_back(Utf8ToWide(line));
            }
            if (nl == std::string_view::npos) {
                break;
            }
            pos = nl + 1;
        }
    }
}

} // namespace gck::cooker
